// The mission's scene drawn again from mods' cameras (mml.h scene_view; docs/MODDING.md "The scene from another
// camera"). After mafia-ragdoll's reflection.cpp and scene_camera.cpp, for any number of views of any frustum.
//
// LS3D's I3D_driver::Render is re-entrant and draws from whatever its scene's camera says. Before the frame's own
// Render (render.cpp's hook: the outermost call, the mission's world), for each view:
//   1. its function places it (the camera given filled with the game camera's pose, frustum and range);
//   2. the scene's camera (an I3D_camera) is kept byte for byte (its world matrix, flags, serial, and everything from
//      its field of view to its end: the projections, the view, the frustum's planes, the sector), and turned into the
//      view's: its world matrix written, its field of view and aspect set by its own setters to a symmetric frustum
//      that holds the view's (LS3D culls with that one), its update called (the view, the frustum, the sector: held at
//      the game camera's unless the view asks for its own, I3D_scene::GetSector hooked for that call), then its three
//      projections (the world's, the backdrop's, the near pass') given the view's sides (_11, _22, _31, _32), their
//      depth kept, and the matrices LS3D multiplies from them made again; its serial one the game camera never has;
//   3. the scene's callback replaced by the loader's (stage 1 only: MML_EVENT_VIEW_WORLD, the view's linear depth),
//      its 3D sound listener detached, its rectangle the view's size, its lens flares kept out (QueueVisual hooked:
//      'LENS' visuals not queued while a view draws; their list emptied for the drawing and put back: the frame's
//      flares keep their fades);
//   4. the graphics bridge binds the view's targets (gfx.cpp GfxViewBegin: colour, a readable depth buffer, the clip
//      plane) and LS3D's Render draws the scene;
//   5. everything is put back, and Render is told to work the game camera's lights and sectors out again.
// A fault in any step puts back what was changed; the view says why it was not drawn.
//
// Bridge methods (game thread): view.state (the hooks, every view: its mod, size, times drawn, skipped, the last
// reason, the CPU time, the camera drawn), view.show {handle, rect: [x, y, w, h] in 800x600 units, or none} (an
// agent's eyes: the view copied onto the frame).
#include "host.h"
#include <d3d9.h>
#include "shadow_planes.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include "json.hpp"
#include "mml/game/game_build.h"
#include "mml/game/game.h"

using json = nlohmann::json;

namespace host {
namespace {

// LS3D's scene and camera (the same layout in 1.2 and 1.0: game_build.h "The scene drawn from another camera").
constexpr int kSceneCallback = 0x140, kSceneMask = 0x144, kSceneCamera = 0x17C, kSceneRect = 0x23C, kSceneListener = 0x284,
              kSceneLensCount = 0x290;
constexpr int kCamWorld = 0x10, kCamFlags = 0xAC, kCamSerial = 0x118, kCamParams = 0x140, kCamEnd = 0x4F4;
constexpr int kCamNear = 0x144, kCamFar = 0x148, kCamOrtho = 0x15C;
// the matrices the update and the setters make: the view, the projection, view x projection; the backdrop's (the
// view without its position) and the near pass' (its own field of view and range)
constexpr int kCamView = 0x164, kCamProj = 0x1A4, kCamViewProj = 0x1E4, kCamBackView = 0x264, kCamBackProj = 0x2E4,
              kCamBackViewProj = 0x324, kCamNearProj = 0x364, kCamNearViewProj = 0x3A4;
constexpr uint32_t kWorldValid = 0x20;
constexpr int kVtUpdate = 0x44, kVtSetFov = 0x50, kVtSetNearFov = 0x54, kVtSetRange = 0x58, kVtSetAspect = 0x68;
constexpr int kVisualType = 0x1D4;
constexpr uint32_t kTypeLens = 0x534E454C;   // 'LENS'

using GetSectorFn = void *(__stdcall *)(void *scene, const float *pos, void *hint);
using QueueFn = void(__fastcall *)(void *visual, void *edx);
using UpdateFn = void(__fastcall *)(void *self, void *edx);
using SetFloatFn = int(__stdcall *)(void *cam, float v);
using SetRangeFn = int(__stdcall *)(void *cam, float lo, float hi);

uintptr_t g_ls3d;
bool g_hooksTried, g_hooked;
std::string g_hookWhy;
GetSectorFn oGetSector;
QueueFn oQueue;
const float *g_holdPos;
void *g_holdSector;
bool g_drawing;
bool g_shadowDrawing;   // (the scene drawn from the sun for shadows.cpp: no mod's view, no stage-1 work)
unsigned g_audioMain, g_audioSkipped;
void ViewAudio(MmlMidContext *ctx, void *) {
    if (g_drawing) {
        ctx->eip = static_cast<uint32_t>(g_ls3d + game::Ls3d().renderAudioEnd);
        g_audioSkipped++;
    } else g_audioMain++;
}
bool g_shadowHooks;
using ShadowLodFn = int(__fastcall *)(void *, float *);
ShadowLodFn oShadowLod;
int __fastcall hkShadowLod(void *visual, float *dist2) {
    if (g_shadowDrawing) *dist2 = 0;   // casters do not disappear or fade at the distant light camera's LOD limit
    return oShadowLod(visual, dist2);
}
void ShadowCull(MmlMidContext *ctx, void *) {
    if (!g_shadowDrawing || ctx->ebp == 0x1000 || ctx->ebp == 0x4000) return;
    const auto &l = game::Ls3d();
    auto *cam = *reinterpret_cast<uint8_t **>(g_ls3d + l.currentCamera);
    if (!cam || !cam[kCamOrtho]) return;
    // CullThruPortal builds perspective side planes from stale ncp_x/ncp_y. Build the actual orthographic box from
    // the drawn pose/projection instead; UpdateV's ortho side distances also fail the inside-box test in this game.
    const float *world = reinterpret_cast<const float *>(cam + kCamWorld);
    const float *proj = reinterpret_cast<const float *>(cam + kCamProj);
    if (!(proj[0] > 0 && proj[5] > 0)) return;
    float normals[15], distances[5];
    BuildShadowPlanes(world, proj, normals, distances);
    memcpy(cam + 0x404, normals, sizeof normals);
    memcpy(cam + 0x440, distances, sizeof distances);
    memcpy(reinterpret_cast<void *>(g_ls3d + l.cullNormals), normals, sizeof normals);
    memcpy(reinterpret_cast<void *>(g_ls3d + l.cullDistances), distances, sizeof distances);
}
bool EnsureShadowHooks(std::string *why) {
    if (g_shadowHooks) return true;
    const auto &l = game::Ls3d();
    if (!l.shadowCullDispatch || !l.cullNormals || !l.cullDistances || !l.currentCamera || !l.getObjectLod) {
        *why = "shadow visibility not known for this build"; return false;
    }
    if (!HookMid(nullptr, g_ls3d + l.shadowCullDispatch, ShadowCull, nullptr, why)) return false;
    if (!HookAdd(nullptr, g_ls3d + l.getObjectLod, reinterpret_cast<void *>(&hkShadowLod),
                 reinterpret_cast<void **>(&oShadowLod), why)) return false;
    g_shadowHooks = true;
    return true;
}
unsigned g_serial = 0xB0000000u;   // the views' camera serials: apart from the game camera's (and mafia-ragdoll's)

void *__stdcall hkGetSector(void *scene, const float *pos, void *hint) {
    if (g_holdSector && pos == g_holdPos) return g_holdSector;
    return oGetSector(scene, pos, hint);
}
void __fastcall hkQueue(void *visual, void *edx) {
    if (g_drawing && *reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(visual) + kVisualType) == kTypeLens) return;
    oQueue(visual, edx);
}

bool EnsureHooks() {
    if (g_hooksTried) return g_hooked;
    g_hooksTried = true;
    const game::Ls3dBuild &l = game::Ls3d();
    g_ls3d = ModuleBase("LS3DF.dll");
    if (!l.cameraVtable || !l.sceneGetSector || !l.queueVisual || !l.camRecompute || !l.frameUpdateWMatrix ||
        !l.renderAudioBegin || !l.renderAudioEnd) {
        g_hookWhy = "not known for this LS3DF.dll";
        return false;
    }
    std::string err;
    if (!HookMid(nullptr, g_ls3d + l.renderAudioBegin, ViewAudio, nullptr, &err)) {
        g_hookWhy = "the auxiliary camera's audio not isolated: " + err;
        return false;
    }
    if (!HookAdd(nullptr, g_ls3d + l.sceneGetSector, reinterpret_cast<void *>(&hkGetSector), reinterpret_cast<void **>(&oGetSector), &err)) {
        g_hookWhy = "I3D_scene::GetSector not hooked: " + err;
        return false;
    }
    // Without it the lens flares cannot be kept out (the frame's would start over every frame): no views then.
    if (!HookAdd(nullptr, g_ls3d + l.queueVisual, reinterpret_cast<void *>(&hkQueue), reinterpret_cast<void **>(&oQueue), &err)) {
        HookRemoveLink(nullptr, g_ls3d + l.sceneGetSector, reinterpret_cast<void *>(&hkGetSector));
        g_hookWhy = "QueueVisual not hooked: " + err;
        return false;
    }
    g_hooked = true;
    HLOG("view: I3D_scene::GetSector and QueueVisual hooked (scene views)");
    return true;
}

template <class T> T &At(void *p, int off) { return *reinterpret_cast<T *>(static_cast<uint8_t *>(p) + off); }
template <class F> F Slot(void *obj, int off) { return reinterpret_cast<F>((*reinterpret_cast<void ***>(obj))[off / 4]); }

#include "camera_geometry.inc"

// The scene's camera, its world matrix up to date; null when it is not LS3D's I3D_camera of this build.
uint8_t *CameraOf(void *scene) {
    uint8_t *cam = At<uint8_t *>(scene, kSceneCamera);
    if (!cam || *reinterpret_cast<uintptr_t *>(cam) != g_ls3d + game::Ls3d().cameraVtable) return nullptr;
    if (!(At<uint32_t>(cam, kCamFlags) & kWorldValid))
        reinterpret_cast<UpdateFn>(g_ls3d + game::Ls3d().frameUpdateWMatrix)(cam, nullptr);
    return cam;
}

// The game camera as a view's starting point.
void GameCamera(uint8_t *cam, MmlViewCamera *c) {
    memset(c, 0, sizeof *c);
    c->size = sizeof *c;
    memcpy(c->world, cam + kCamWorld, sizeof c->world);
    const float *p = reinterpret_cast<const float *>(cam + kCamProj);
    c->tan_left = c->tan_right = p[0] != 0 ? 1.0f / p[0] : 1.0f;
    c->tan_down = c->tan_up = p[5] != 0 ? 1.0f / p[5] : 0.75f;
    c->near_z = At<float>(cam, kCamNear);
    c->far_z = At<float>(cam, kCamFar);
}

// What the camera's change touches, kept to be put back: its world matrix, flags, serial and everything from its
// field of view to its end (the projections, the view, the frustum's planes, the sector).
struct CamSaved {
    const void *previousProjection;
    bool projectionActive = false;
    uint8_t world[64];
    uint32_t flags, serial;
    uint8_t params[kCamEnd - kCamParams];
};
const void *g_exactProjection;
void SaveCam(uint8_t *cam, CamSaved *s) {
    memcpy(s->world, cam + kCamWorld, sizeof s->world);
    s->flags = At<uint32_t>(cam, kCamFlags);
    s->serial = At<uint32_t>(cam, kCamSerial);
    memcpy(s->params, cam + kCamParams, sizeof s->params);
    s->previousProjection = g_exactProjection;
    s->projectionActive = true;
    g_exactProjection = cam; // protect native setters too, before the explicit matrices are installed
}
void RestoreCam(uint8_t *cam, CamSaved &s) {
    g_holdSector = nullptr;
    g_exactProjection = s.previousProjection;
    s.projectionActive = false;
    memcpy(cam + kCamWorld, s.world, sizeof s.world);
    At<uint32_t>(cam, kCamFlags) = s.flags;
    At<uint32_t>(cam, kCamSerial) = s.serial;
    memcpy(cam + kCamParams, s.params, sizeof s.params);
    *reinterpret_cast<uint8_t *>(g_ls3d + game::Ls3d().camRecompute) = 1;   // the camera's lights, sectors again
}
void RestorePartialCamera(uint8_t *cam, CamSaved *saved) {
    if (!saved->projectionActive) return;
    __try { RestoreCam(cam, *saved); } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_exactProjection = saved->previousProjection;
        saved->projectionActive = false;
    }
}

// The camera turned into `c` (made orthonormal; the frustum LS3D culls with, the projections' sides, the sector held
// at the camera's or looked up at the new eye). False with why: nothing changed. `saved` gets what was there first.
bool PutCamera(uint8_t *cam, const MmlViewCamera &c, CamSaved *saved, std::string *why) {
    float m[16], fov, aspect;
    if (!CameraBasis(c, m, fov, aspect, why)) return false;
    if (At<uint8_t>(cam, kCamOrtho)) { *why = "the game camera is orthographic"; return false; }
    SaveCam(cam, saved);
    Slot<SetFloatFn>(cam, kVtSetFov)(cam, fov);
    Slot<SetFloatFn>(cam, kVtSetNearFov)(cam, fov);
    Slot<SetFloatFn>(cam, kVtSetAspect)(cam, aspect);
    float nearZ = c.near_z, farZ = c.far_z;
    if ((nearZ != At<float>(cam, kCamNear) || farZ != At<float>(cam, kCamFar)) && nearZ > 0.001f && farZ > nearZ + 0.01f)
        Slot<SetRangeFn>(cam, kVtSetRange)(cam, nearZ, farZ);
    // the pose, its view, frustum and sector
    memcpy(cam + kCamWorld, m, sizeof m);
    At<uint32_t>(cam, kCamFlags) = saved->flags | kWorldValid;
    At<uint32_t>(cam, kCamSerial) = g_serial++;
    if (g_serial < 0xB0000000u || g_serial >= 0xC0000000u) g_serial = 0xB0000000u;
    if (!(c.flags & MML_VIEW_OWN_SECTOR)) {
        g_holdPos = reinterpret_cast<const float *>(cam + kCamWorld + 48);
        g_holdSector = At<void *>(cam, 0x3F8);   // the camera's
    }
    Slot<UpdateFn>(cam, kVtUpdate)(cam, nullptr);
    g_holdSector = nullptr;
    CameraProjectionSides(cam + kCamView, c);
    return true;
}

DWORD SafeCamera(void *scene, uint8_t **cam) {
    __try { *cam = CameraOf(scene); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { *cam = nullptr; return GetExceptionCode(); }
}
bool ViewGameReady() { return game::g_ls3d && game::g_exe; }
unsigned ViewMainAudio() { return g_audioMain; }
unsigned ViewSkippedAudio() { return g_audioSkipped; }
#include "view_runtime.inc"

// ---- the scene from the sun (shadows.cpp): LS3D's own orthographic camera
constexpr int kVtSetOrthoScale = 0x60, kVtSetOrtho = 0x64;   // stdcall(this, float) / (this, bool): the projections again
using SetBoolFn = int(__stdcall *)(void *cam, char on);

// The camera made orthographic at `world` (rows: right, up, forward, the eye), `half` metres each way, its depth from
// nearZ to farZ; its sector held at the game camera's. False with why: nothing changed.
bool PutOrtho(uint8_t *cam, const float world[16], float half, float halfY, float nearZ, float farZ, CamSaved *saved, std::string *why) {
    if (At<uint8_t>(cam, kCamOrtho)) { *why = "the game camera is orthographic"; return false; }
    if (!(half > 0.01f) || !(farZ > nearZ + 0.01f) || !(nearZ > 0.001f)) { *why = "an empty box"; return false; }
    SaveCam(cam, saved);
    Slot<SetBoolFn>(cam, kVtSetOrtho)(cam, 1);
    Slot<SetFloatFn>(cam, kVtSetOrthoScale)(cam, 1.0f / half);
    Slot<SetFloatFn>(cam, kVtSetAspect)(cam, half / halfY);
    Slot<SetRangeFn>(cam, kVtSetRange)(cam, nearZ, farZ);
    memcpy(cam + kCamWorld, world, 64);
    At<uint32_t>(cam, kCamFlags) = saved->flags | kWorldValid;
    At<uint32_t>(cam, kCamSerial) = g_serial++;
    if (g_serial < 0xB0000000u || g_serial >= 0xC0000000u) g_serial = 0xB0000000u;
    g_holdPos = reinterpret_cast<const float *>(cam + kCamWorld + 48);
    g_holdSector = At<void *>(cam, 0x3F8);   // the camera's: the eye is above the city, in no room
    Slot<UpdateFn>(cam, kVtUpdate)(cam, nullptr);
    g_holdSector = nullptr;
    return true;
}

#include "view_shadow.inc"

} // namespace

int ViewDrawingNow() { return g_drawing && !g_shadowDrawing ? g_stageHandle : 0; }
bool ViewBackdropNow() {
    if (!g_drawing || g_shadowDrawing || !g_ls3d) return false;
    const auto &l=game::Ls3d();
    const auto *camera=*reinterpret_cast<const uint8_t *const *>(g_ls3d+l.currentCamera);
    // Render selects camera+0x324 for the backdrop and +0x1E4 for world geometry in BOTH builds. Pointer identity
    // remains unambiguous at the world origin, where the numerical view matrices would otherwise be identical.
    return camera && *reinterpret_cast<const void *const *>(g_ls3d+l.viewProj)==camera+kCamBackViewProj;
}
bool ViewProjectionOwned(const void *camera) { return camera == g_exactProjection; }
bool ShadowViewNow() { return g_shadowDrawing; }
bool ViewAllowsLateShadow(void *scene) {
    // Render rebuilds/consumes a separate near-sector queue after stage 1. Its visibility stamps are mutable
    // engine state too: keep the original pre-world path while first-person/near visuals need that queue.
    __try {
        void *nearSector=At<void *>(scene,0x21C);
        return nearSector && At<unsigned>(nearSector,0x124)==0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool ShadowBindings(void **cache, void **viewport, RenderFn &, std::string *why) {
    if (!game::g_ls3d || !game::g_exe) { *why = "no game"; return false; }
    if (!EnsureHooks()) { *why = g_hookWhy; return false; }
    if (!EnsureShadowHooks(why)) return false;
    const auto &l = game::Ls3d();
    const uintptr_t props[] = {l.propCull,l.propCullMode,l.propFog,l.propFogType,l.propFogEnd,l.propFogStart,l.propFogColor,
        l.propClip,l.propAlpha,l.propBlend,l.propColorOp,l.propAlphaOp,l.propColorOp1,l.propColorOp2,
        l.propZBias,l.propZCompare,l.propAddressU,l.propAddressV,l.propVertexFormat};
    for (int i = 0; i < 19; ++i) cache[i] = reinterpret_cast<void *>(g_ls3d + props[i]);
    void *ig=*reinterpret_cast<void **>(game::Exe().igraph);
    using GetViewport=void *(__stdcall *)(void *);
    *viewport = Slot<GetViewport>(ig,20*4)(ig);
    return *viewport != nullptr;
}

#include "shadow_render.inc"

#include "frame_camera.inc"

#include "view_api.inc"

} // namespace host
