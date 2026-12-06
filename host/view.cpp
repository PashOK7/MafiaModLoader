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
constexpr int kMaxViews = 8;

using GetSectorFn = void *(__stdcall *)(void *scene, const float *pos, void *hint);
using QueueFn = void(__fastcall *)(void *visual, void *edx);
using UpdateFn = void(__fastcall *)(void *self, void *edx);
using SetFloatFn = int(__stdcall *)(void *cam, float v);
using SetRangeFn = int(__stdcall *)(void *cam, float lo, float hi);

struct View {
    MmlMod *mod;
    int handle;
    int w, h;
    MmlViewFn fn;
    void *user;
    unsigned drawn = 0, skipped = 0, faults = 0;
    double ms = 0;   // smoothed CPU time of a drawing
    std::string last = "not drawn yet";
    float eye[3] = {}, fwd[3] = {};
};
std::vector<View> g_views;
int g_nextHandle = 1;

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
    for (int plane = 0; plane < 5; ++plane) {
        const int axis = plane == 0 ? 8 : plane <= 2 ? 0 : 4;
        const float sign = plane == 2 || plane == 4 ? -1.0f : 1.0f;
        float d = plane == 0 ? 0 : 1 / proj[plane <= 2 ? 0 : 5];
        for (int k = 0; k < 3; ++k) {
            const float n = world[axis + k] * sign;
            normals[plane * 3 + k] = n;
            d -= n * world[12 + k];
        }
        distances[plane] = d;
    }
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
LARGE_INTEGER g_freq;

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

void Mul44(const float *a, const float *b, float *out) {   // out = a * b (row vectors)
    float r[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
    memcpy(out, r, sizeof r);
}
void Cross(const float *a, const float *b, float *o) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}
bool Normalize(float *v) {
    float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(l > 1e-6f)) return false;
    v[0] /= l; v[1] /= l; v[2] /= l;
    return true;
}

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
    if (!std::isfinite(c.world[12]) || !std::isfinite(c.world[13]) || !std::isfinite(c.world[14])) {
        *why = "its eye is not finite";
        return false;
    }
    float m[16];
    memcpy(m, c.world, sizeof m);
    float *r = m, *u = m + 4, *f = m + 8;
    if (!Normalize(f)) { *why = "its forward is zero"; return false; }
    Cross(u, f, r);   // right = up x forward (left-handed)
    if (!Normalize(r)) { *why = "its up is along its forward"; return false; }
    Cross(f, r, u);
    m[3] = m[7] = m[11] = 0;
    m[15] = 1;
    float tl = c.tan_left, tr = c.tan_right, td = c.tan_down, tu = c.tan_up;
    if (!(tl + tr > 1e-4f) || !(td + tu > 1e-4f) || !std::isfinite(tl + tr + td + tu)) { *why = "its frustum is empty"; return false; }
    if (At<uint8_t>(cam, kCamOrtho)) { *why = "the game camera is orthographic"; return false; }
    SaveCam(cam, saved);
    // the symmetric frustum LS3D culls with: it holds the view's
    float tx = std::max(std::max(tl, tr), 1e-3f), ty = std::max(std::max(td, tu), 1e-3f);
    float fov = std::min(2.0f * std::atan(tx), 3.1f), aspect = std::min(std::max(tx / ty, 0.011f), 99.0f);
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
    // the sides in each projection, their depth kept: NDC x = _11 x/z + _31 is -1 at -tl and 1 at tr
    for (int off : {kCamProj, kCamBackProj, kCamNearProj}) {
        float *p = reinterpret_cast<float *>(cam + off);
        p[0] = 2.0f / (tl + tr);
        p[8] = (tl - tr) / (tl + tr);
        p[5] = 2.0f / (td + tu);
        p[9] = (td - tu) / (td + tu);
    }
    auto M = [&](int o) { return reinterpret_cast<float *>(cam + o); };
    Mul44(M(kCamView), M(kCamProj), M(kCamViewProj));
    Mul44(M(kCamBackView), M(kCamBackProj), M(kCamBackViewProj));
    Mul44(M(kCamView), M(kCamNearProj), M(kCamNearViewProj));
    return true;
}

// What a view changes, kept to be put back: the camera's, and the scene's callback, listener, flares and rectangle.
struct Saved {
    CamSaved cam;
    void *callback, *listener;
    uint32_t mask, lensCount;
    int32_t rect[4];
};
Saved g_saved;
bool g_put;
void *g_putScene;

void Restore() {
    g_holdSector = nullptr;
    if (!g_put) return;
    g_put = false;
    void *scene = g_putScene;
    uint8_t *cam = At<uint8_t *>(scene, kSceneCamera);
    RestoreCam(cam, g_saved.cam);
    At<void *>(scene, kSceneCallback) = g_saved.callback;
    At<uint32_t>(scene, kSceneMask) = g_saved.mask;
    At<void *>(scene, kSceneListener) = g_saved.listener;
    At<uint32_t>(scene, kSceneLensCount) = g_saved.lensCount;
    memcpy(static_cast<uint8_t *>(scene) + kSceneRect, g_saved.rect, sizeof g_saved.rect);
}
DWORD SafeRestore() { __try { Restore(); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { g_put = false; return GetExceptionCode(); } }

int __stdcall ViewStage(int stage, int, int);
int g_stageHandle;

// The scene's camera turned into the view's (see the top). False with why: nothing is left changed.
bool Put(void *scene, uint8_t *cam, const MmlViewCamera &c, int w, int h, std::string *why) {
    if (!PutCamera(cam, c, &g_saved.cam, why)) return false;
    g_saved.callback = At<void *>(scene, kSceneCallback);
    g_saved.mask = At<uint32_t>(scene, kSceneMask);
    g_saved.listener = At<void *>(scene, kSceneListener);
    g_saved.lensCount = At<uint32_t>(scene, kSceneLensCount);
    memcpy(g_saved.rect, static_cast<uint8_t *>(scene) + kSceneRect, sizeof g_saved.rect);
    g_put = true;
    g_putScene = scene;
    // the scene: the loader's callback, no listener, no lens flares on its list, the view's rectangle
    At<void *>(scene, kSceneCallback) = reinterpret_cast<void *>(&ViewStage);
    At<uint32_t>(scene, kSceneMask) = 1u << 1;
    At<void *>(scene, kSceneListener) = nullptr;
    At<uint32_t>(scene, kSceneLensCount) = 0;
    int32_t rect[4] = {0, 0, w, h};
    memcpy(static_cast<uint8_t *>(scene) + kSceneRect, rect, sizeof rect);
    return true;
}
DWORD SafePut(void *scene, uint8_t *cam, const MmlViewCamera &c, int w, int h, std::string *why, bool *ok) {
    __try { *ok = Put(scene, cam, c, w, h, why); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) {
        *ok = false;
        DWORD code = GetExceptionCode();
        SafeRestore();
        RestorePartialCamera(cam, &g_saved.cam);
        return code;
    }
}
DWORD SafeRender(RenderFn render, void *driver, void *scene, int view = -1) {
    __try {
        if (view >= 0) RenderWithVisibility(view, render, driver, scene);
        else render(driver, scene);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); }
}
DWORD SafeCamera(void *scene, uint8_t **cam) {
    __try { *cam = CameraOf(scene); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { *cam = nullptr; return GetExceptionCode(); }
}

int __stdcall ViewStage(int stage, int, int) {
    if (stage == 1 && !g_shadowDrawing) {
        if (!GfxViewSkyOnly()) RenderViewWorld(g_stageHandle);
        GfxViewStage1();
    }
    return 0;
}

struct PlaceCall { View *v; MmlViewCamera *c; int r; };
void CallPlace(void *p) {
    auto *pc = static_cast<PlaceCall *>(p);
    pc->r = pc->v->fn(pc->c, pc->v->user);
}

double NowMs() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return 1000.0 * t.QuadPart / g_freq.QuadPart; }

void DrawOne(View &v, void *driver, void *scene, uint8_t *cam, RenderFn render) {
    MmlViewCamera c;
    GameCamera(cam, &c);
    PlaceCall pc{&v, &c, 0};
    if (!ModCall(v.mod, CallPlace, &pc, "its scene view's function")) return;
    if (!pc.r) { v.skipped++; v.last = "skipped: its function said 0"; return; }
    if (c.flags & ~(MML_VIEW_CLIP | MML_VIEW_OWN_SECTOR | MML_VIEW_SKY_ONLY)) {
        v.skipped++; v.last = "skipped: unsupported scene-view flags"; return;
    }
    c.size = sizeof c;
    double t0 = NowMs();
    std::string why;
    const float *clip = (c.flags & MML_VIEW_CLIP) ? c.clip : nullptr;
    unsigned w = static_cast<unsigned>(v.w), h = static_cast<unsigned>(v.h);   // (0, 0: the bridge gives the frame's)
    if (!GfxViewBegin(v.handle, &w, &h, clip, c.flags, &why)) {
        v.skipped++;
        v.last = "skipped: " + why;
        return;
    }
    bool ok = false;
    DWORD code = SafePut(scene, cam, c, static_cast<int>(w), static_cast<int>(h), &why, &ok);
    float view[16] = {}, proj[16] = {}, eye[3] = {};
    bool drawn = false;
    if (ok) {
        memcpy(view, cam + kCamView, sizeof view);
        memcpy(proj, cam + kCamProj, sizeof proj);
        memcpy(eye, cam + kCamWorld + 48, sizeof eye);
        GfxViewBackdrop(reinterpret_cast<const float *>(cam + kCamBackView));
        g_stageHandle = v.handle;
        g_drawing = true;
        DWORD rc = SafeRender(render, driver, scene, v.handle);
        g_drawing = false;
        g_stageHandle = 0;
        DWORD bc = SafeRestore();
        drawn = rc == 0 && bc == 0;
        char hex[16];
        snprintf(hex, sizeof hex, "%08X", static_cast<unsigned>(rc));
        if (rc) { v.faults++; v.last = std::string("a fault inside LS3D's drawing (exception ") + hex + ")"; }
        else if (bc) { v.faults++; v.last = "a fault while the camera was put back"; }
    } else {
        v.skipped++;
        v.last = code ? "skipped: a fault while the camera was set" : "skipped: " + why;
    }
    GfxViewEnd(drawn, view, proj, eye);
    if (!drawn) return;
    v.drawn++;
    v.last = "drawn";
    memcpy(v.eye, eye, sizeof eye);
    v.fwd[0] = view[2]; v.fwd[1] = view[6]; v.fwd[2] = view[10];
    double ms = NowMs() - t0;
    v.ms = v.drawn == 1 ? ms : v.ms * 0.9 + ms * 0.1;
}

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

bool PutShadow(void *scene, uint8_t *cam, const float world[16], float half, float halfY, float nearZ, float farZ, int size, std::string *why) {
    if (!PutOrtho(cam, world, half, halfY, nearZ, farZ, &g_saved.cam, why)) return false;
    g_saved.callback = At<void *>(scene, kSceneCallback);
    g_saved.mask = At<uint32_t>(scene, kSceneMask);
    g_saved.listener = At<void *>(scene, kSceneListener);
    g_saved.lensCount = At<uint32_t>(scene, kSceneLensCount);
    memcpy(g_saved.rect, static_cast<uint8_t *>(scene) + kSceneRect, sizeof g_saved.rect);
    g_put = true;
    g_putScene = scene;
    At<void *>(scene, kSceneCallback) = reinterpret_cast<void *>(&ViewStage);
    At<uint32_t>(scene, kSceneMask) = 0; // depth only: do not alter Render's enclosing callback flag
    At<void *>(scene, kSceneListener) = nullptr;
    At<uint32_t>(scene, kSceneLensCount) = 0;
    int32_t rect[4] = {0, 0, size, size};
    memcpy(static_cast<uint8_t *>(scene) + kSceneRect, rect, sizeof rect);
    return true;
}
DWORD SafePutShadow(void *scene, uint8_t *cam, const float world[16], float half, float halfY, float nearZ, float farZ, int size, std::string *why, bool *ok) {
    __try { *ok = PutShadow(scene, cam, world, half, halfY, nearZ, farZ, size, why); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) {
        *ok = false;
        DWORD code = GetExceptionCode();
        SafeRestore();
        RestorePartialCamera(cam, &g_saved.cam);
        return code;
    }
}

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

bool ViewDrawShadow(void *driver, void *scene, RenderFn render, const float world[16], float half, float halfY, float nearZ, float farZ, int size,
                    float viewProj[16], float backView[16], std::string *why) {
    if (!game::g_ls3d || !game::g_exe || g_drawing) { *why = "no game, or a view is being drawn"; return false; }
    if (!EnsureHooks()) { *why = g_hookWhy; return false; }
    if (!EnsureShadowHooks(why)) return false;
    uint8_t *cam = nullptr;
    if (SafeCamera(scene, &cam) || !cam) { *why = "the scene's camera is not LS3D's I3D_camera"; return false; }
    bool ok = false;
    const auto &l = game::Ls3d();
    const uintptr_t props[] = {l.propCull,l.propCullMode,l.propFog,l.propFogType,l.propFogEnd,l.propFogStart,l.propFogColor,
        l.propClip,l.propAlpha,l.propBlend,l.propColorOp,l.propAlphaOp,l.propColorOp1,l.propColorOp2,
        l.propZBias,l.propZCompare,l.propAddressU,l.propAddressV,l.propVertexFormat};
    DWORD cached[19];
    for(int i=0;i<19;i++) cached[i]=*reinterpret_cast<DWORD *>(g_ls3d+props[i]);
    void *ig=*reinterpret_cast<void **>(game::Exe().igraph);
    using GetViewport=void *(__stdcall *)(void *);
    auto *cachedViewport=Slot<GetViewport>(ig,20*4)(ig);
    DWORD viewport[6];memcpy(viewport,cachedViewport,sizeof viewport);
    auto *device=static_cast<IDirect3DDevice9 *>(RenderDevice(9));
    IDirect3DStateBlock9 *states=nullptr;
    if (!device || FAILED(device->CreateStateBlock(D3DSBT_ALL,&states))) { *why="cannot preserve shadow render state";return false; }
    DWORD code = SafePutShadow(scene, cam, world, half, halfY, nearZ, farZ, size, why, &ok);
    if (!ok) { states->Apply();states->Release();if (code) *why = "a fault while the camera was set"; return false; }
    memcpy(viewProj, cam + kCamViewProj, 64);
    memcpy(backView, cam + kCamBackView, 64);
    ShadersShadowBegin(backView);   // (shaders.cpp: the sky told apart by its view)
    g_stageHandle = 0;
    g_drawing = true;
    g_shadowDrawing = true;
    // The sun is not the player's eye: camera occluders cannot remove its casters. Give the driver's setting back
    // before the frame and reflection views draw. LS3D handles materials, alpha tests and every live actor itself.
    using GetRs = int(__stdcall *)(void *, int);
    using SetRs = int(__stdcall *)(void *, int, int);
    auto getRs = (*reinterpret_cast<GetRs **>(driver))[0x18 / 4];
    auto setRs = (*reinterpret_cast<SetRs **>(driver))[0x14 / 4];
    const int occlusion = getRs(driver, 39);
    setRs(driver, 39, 0);
    DWORD rc = SafeRender(render, driver, scene);
    setRs(driver, 39, occlusion);
    ShadersShadowEnd();
    g_shadowDrawing = false;
    g_drawing = false;
    DWORD bc = SafeRestore();
    states->Apply();states->Release();
    for(int i=0;i<19;i++) *reinterpret_cast<DWORD *>(g_ls3d+props[i])=cached[i];
    memcpy(cachedViewport,viewport,sizeof viewport);
    char hex[16];
    snprintf(hex, sizeof hex, "%08X", static_cast<unsigned>(rc ? rc : bc));
    if (rc) { *why = std::string("a fault inside LS3D's drawing (exception ") + hex + ")"; return false; }
    if (bc) { *why = "a fault while the camera was put back"; return false; }
    return true;
}

// ---- the frame's own camera: bridge hold, prioritized providers, then the legacy slot
namespace {
struct Override { MmlMod *mod; MmlViewFn fn; void *user; } g_ov;
struct Provider {
    Override camera;
    int priority;
    uint64_t revision;
};
std::vector<Provider> g_providers;
uint64_t g_providerRevision;
MmlMod *g_activeProvider;

auto FindProvider(MmlMod *mod) {
    return std::find_if(g_providers.begin(), g_providers.end(), [mod](const Provider &p) { return p.camera.mod == mod; });
}
// follow: an actor whose model frame carries the camera (eye and at offsets in its space, each frame: a train, a
// tram, a person, anything the game's own camera does not follow); level: its yaw alone (a car's roll left out)
struct HeldCam { bool on; float eye[3], fwd[3], up[3], fovY; DWORD until; void *follow; float offEye[3], offAt[3]; bool level; float nearZ, farZ; } g_heldCam;
CamSaved g_frameSaved;
uint8_t *g_frameCam;
bool g_framePut;
unsigned g_ovFrames, g_ovSkipped, g_ovDeclined;
float g_ovEye[3];        // the eye a mod's camera (or camera.set's) was last drawn from
DWORD g_ovEyeAt;         // ... when (GetTickCount)
std::string g_ovLast = "none";

struct OvCall { Override camera; MmlViewCamera *c; int r; };
void CallOv(void *p) {
    auto *oc = static_cast<OvCall *>(p);
    oc->r = oc->camera.fn(oc->c, oc->camera.user);
}
std::string HexOf(uintptr_t v) {
    char b[16];
    snprintf(b, sizeof b, "0x%08X", static_cast<unsigned>(v));
    return b;
}
// A followed actor's place this frame: the eye and the point looked at from its model frame's world matrix (its
// rows its axes, normalized: a frame's own scale left out). False: it has no frame now.
bool FollowPose() {
    bool ok = false;
    auto f = [&] {
        void *frame = game::at<void *>(g_heldCam.follow, game::kActorFrame);
        if (!frame) return;
        const float *w = &game::at<float>(frame, game::kFrameWorld);
        float ax[3][3];
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++) ax[i][j] = w[i * 4 + j];
            Normalize(ax[i]);
        }
        if (g_heldCam.level) {   // (x and z flattened onto the ground, y the world's up)
            ax[2][1] = 0;
            if (!Normalize(ax[2])) { ax[2][0] = 0; ax[2][2] = 1; }
            ax[1][0] = 0; ax[1][1] = 1; ax[1][2] = 0;
            Cross(ax[1], ax[2], ax[0]);
        }
        float eye[3], at[3];
        for (int j = 0; j < 3; j++) {
            eye[j] = w[12 + j] + g_heldCam.offEye[0] * ax[0][j] + g_heldCam.offEye[1] * ax[1][j] + g_heldCam.offEye[2] * ax[2][j];
            at[j] = w[12 + j] + g_heldCam.offAt[0] * ax[0][j] + g_heldCam.offAt[1] * ax[1][j] + g_heldCam.offAt[2] * ax[2][j];
        }
        float fwd[3] = {at[0] - eye[0], at[1] - eye[1], at[2] - eye[2]};
        if (!Normalize(fwd)) return;
        for (int j = 0; j < 3; j++) { g_heldCam.eye[j] = eye[j]; g_heldCam.fwd[j] = fwd[j]; }
        ok = true;
    };
    __try { f(); } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    return ok;
}
// The bridge's held camera into c: its pose; its field of view scaling both sides (the game's aspect kept).
void ApplyHeld(MmlViewCamera *c) {
    float f[3] = {g_heldCam.fwd[0], g_heldCam.fwd[1], g_heldCam.fwd[2]}, u[3] = {g_heldCam.up[0], g_heldCam.up[1], g_heldCam.up[2]}, r[3];
    Normalize(f);
    Cross(u, f, r);
    Normalize(r);
    Cross(f, r, u);
    float *w = c->world;
    for (int i = 0; i < 3; i++) { w[i] = r[i]; w[4 + i] = u[i]; w[8 + i] = f[i]; w[12 + i] = g_heldCam.eye[i]; }
    if (g_heldCam.fovY > 1 && g_heldCam.fovY < 170) {
        float t = std::tan(g_heldCam.fovY * 0.5f * 0.0174533f), k = t / std::max(c->tan_up, 1e-4f);
        c->tan_left *= k; c->tan_right *= k; c->tan_up = c->tan_down = t;
    }
    c->flags |= MML_VIEW_OWN_SECTOR;   // (anywhere in the city: its own room)
    // the range asked (a measure's far scene: the whole city in view); else the game camera's
    if (g_heldCam.nearZ > 0.001f) c->near_z = g_heldCam.nearZ;
    if (g_heldCam.farZ > c->near_z + 0.01f) c->far_z = g_heldCam.farZ;
}
DWORD SafePutFrame(uint8_t *cam, const MmlViewCamera &c, std::string *why, bool *ok) {
    __try { *ok = PutCamera(cam, c, &g_frameSaved, why); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) {
        *ok = false;
        DWORD code = GetExceptionCode();
        g_holdPos = nullptr;
        g_holdSector = nullptr;
        RestorePartialCamera(cam, &g_frameSaved);
        return code;
    }
}
DWORD SafeRestoreFrame() {
    __try { RestoreCam(g_frameCam, g_frameSaved); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); }
}

bool ApplyFrameCamera(uint8_t *cam, MmlViewCamera &c, MmlMod *provider = nullptr) {
    c.size = sizeof c;
    RenderDistanceCamera(&c);
    std::string why;
    bool ok = false;
    DWORD code = SafePutFrame(cam, c, &why, &ok);
    if (!ok) {
        g_ovSkipped++;
        g_ovLast = code ? "a fault while the camera was set" : "skipped: " + why;
        return false;
    }
    g_frameCam = cam;
    g_framePut = true;
    g_activeProvider = provider;
    g_ovFrames++;
    for (int i = 0; i < 3; i++) g_ovEye[i] = c.world[12 + i];
    g_ovEyeAt = GetTickCount();
    CityFollowsCamera();   // (render.cpp: the city's blocks streamed around this eye, not the game camera's)
    g_ovLast = "drawn";
    return true;
}

const char *RequestedCameraName() {
    if (g_heldCam.on) return "the bridge (camera.set)";
    if (g_activeProvider) return ModIdOf(g_activeProvider);
    if (!g_providers.empty()) return ModIdOf(g_providers.front().camera.mod);
    return g_ov.fn ? ModIdOf(g_ov.mod) : "none";
}
} // namespace

void CameraFollowGone(void *actor) {
    if (g_heldCam.follow == actor) g_heldCam.on = false, g_heldCam.follow = nullptr;
}

int CameraOverride(MmlMod *mod, MmlViewFn fn, void *user) {
    if (!fn) { if (g_ov.mod == mod) g_ov = Override{}; return 1; }
    g_ov = Override{mod, fn, user};
    return 1;
}

int CameraProvider(MmlMod *mod, int priority, MmlViewFn fn, void *user) {
    const auto provider = FindProvider(mod);
    if (!fn) {
        if (provider != g_providers.end()) g_providers.erase(provider);
        if (g_activeProvider == mod) g_activeProvider = nullptr;
        CameraCapturesRemove(mod);
        return 1;
    }
    const Provider request{{mod, fn, user}, priority, ++g_providerRevision};
    if (provider == g_providers.end()) g_providers.push_back(request);
    else *provider = request;
    std::sort(g_providers.begin(), g_providers.end(), [](const Provider &a, const Provider &b) {
        return a.priority == b.priority ? a.revision > b.revision : a.priority > b.priority;
    });
    return 1;
}

int CameraActionCapture(MmlMod *mod, int slot, bool on) {
    return FindProvider(mod) != g_providers.end() && ActionCapture(mod, slot, on, true);
}

bool CameraProviderActive(MmlMod *mod) { return mod && g_activeProvider == mod && ModAlive(mod); }

void FrameCameraMissionClosed() {
    g_activeProvider = nullptr;
    CameraActionsClear(nullptr);
}

void FrameCameraBegin(void *scene) {
    if (g_framePut) return;
    g_activeProvider = nullptr;
    if (g_heldCam.on && static_cast<int>(g_heldCam.until - GetTickCount()) <= 0) g_heldCam.on = false;
    if (g_ov.fn && !ModAlive(g_ov.mod)) g_ov = Override{};
    if ((!g_ov.fn && !g_heldCam.on && g_providers.empty()) || !game::g_ls3d || !game::g_exe) return;
    if (!EnsureHooks()) { g_ovLast = "skipped: " + g_hookWhy; return; }
    uint8_t *cam = nullptr;
    if (SafeCamera(scene, &cam) || !cam) { g_ovSkipped++; g_ovLast = "skipped: the scene's camera is not LS3D's I3D_camera"; return; }
    MmlViewCamera native;
    GameCamera(cam, &native);
    if (g_heldCam.on) {
        if (g_heldCam.follow && !FollowPose()) { g_ovSkipped++; g_ovLast = "skipped: the followed actor has no model frame"; return; }
        ApplyHeld(&native);
        ApplyFrameCamera(cam, native);
        return;
    }
    // Callbacks can release or replace registrations. Check the revision before and after invoking a snapshot.
    const auto requests = g_providers;
    for (const Provider &p : requests) {
        MmlMod *mod = p.camera.mod;
        auto current = FindProvider(mod);
        if (current == g_providers.end() || current->revision != p.revision || !ModAlive(mod)) continue;
        MmlViewCamera c = native;
        OvCall call{p.camera, &c, 0};
        if (!ModCall(mod, CallOv, &call, "its camera provider")) {
            g_ovSkipped++;
            g_ovLast = "its function faulted";
            continue;
        }
        if (!call.r) {
            g_ovDeclined++;
            g_ovLast = "the game's (its function returned 0)";
            continue;
        }
        current = FindProvider(mod);
        if (current != g_providers.end() && current->revision == p.revision && ModAlive(mod) &&
            ApplyFrameCamera(cam, c, mod)) return;
    }
    if (!g_ov.fn || !ModAlive(g_ov.mod)) return;
    OvCall call{g_ov, &native, 0};
    if (!ModCall(call.camera.mod, CallOv, &call, "its camera override's function")) {
        g_ovSkipped++;
        g_ovLast = "its function faulted";
    } else if (!call.r) {
        g_ovDeclined++;
        g_ovLast = "the game's (its function returned 0)";
    } else ApplyFrameCamera(cam, native);
}

bool FrameCameraState(void *scene,MmlViewCamera *out) {
    if(!out||!scene||!game::g_ls3d)return false;
    if(!g_ls3d)g_ls3d=ModuleBase("LS3DF.dll");
    __try {
        uint8_t *cam=CameraOf(scene);if(!cam)return false;
        GameCamera(cam,out);return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
}

bool FrameCameraEye(float eye[3]) {
    if (!g_ovEyeAt || GetTickCount() - g_ovEyeAt > 500) return false;   // (no mod's camera drawn lately)
    for (int i = 0; i < 3; i++) eye[i] = g_ovEye[i];
    return true;
}

void FrameCameraEnd() {
    if (!g_framePut) return;
    g_framePut = false;
    if (SafeRestoreFrame()) g_ovLast = "a fault while the game's camera was put back";
}

bool CameraMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (method != "camera.state" && method != "camera.set" && method != "camera.release") return false;
    *ok = true;
    json p = json::parse(paramsJson.empty() ? "null" : paramsJson, nullptr, false);
    if (!p.is_object()) p = json::object();
    auto v3 = [&](const char *k, float *out) {
        if (!p.contains(k) || !p[k].is_array() || p[k].size() != 3) return false;
        for (int i = 0; i < 3; i++) out[i] = p[k][i].get<float>();
        return true;
    };
    if (method == "camera.release") {
        g_heldCam.on = false;
        *reply = json({{"held", false}, {"override", RequestedCameraName()}}).dump(-1, ' ', false, json::error_handler_t::replace);
        return true;
    }
    if (method == "camera.set") {
        HeldCam h{};
        if (p.contains("follow")) {
            std::string err;
            const json &a = p["follow"];
            std::string text = a.is_string() ? a.get<std::string>() : a.is_number() ? HexOf(static_cast<uintptr_t>(a.get<uint64_t>())) : "";
            if (!ParseActor(text, &h.follow, &err)) { *ok = false; *reply = "camera.set: follow: " + err; return true; }
            const float behind[3] = {0, 4, -14}, ahead[3] = {0, 1, 0};
            if (!v3("eye", h.offEye)) memcpy(h.offEye, behind, sizeof behind);
            if (!v3("at", h.offAt)) memcpy(h.offAt, ahead, sizeof ahead);
            h.level = p.value("level", true);
            h.up[0] = 0; h.up[1] = 1; h.up[2] = 0;
            h.fovY = p.value("fov", 0.0f);
            h.until = GetTickCount() + static_cast<DWORD>(std::min(std::max(p.value("ms", 60000), 0), 3600000));
            h.on = true;
            g_heldCam = h;
            if (!FollowPose()) { g_heldCam.on = false; *ok = false; *reply = "camera.set: follow: the actor has no model frame"; return true; }
            *reply = json({{"held", true}, {"follow", HexOf(reinterpret_cast<uintptr_t>(h.follow))}, {"eye", {g_heldCam.eye[0], g_heldCam.eye[1], g_heldCam.eye[2]}},
                           {"ms", static_cast<int>(h.until - GetTickCount())}, {"note", "drawn from the next frame; camera.release gives it back"}})
                         .dump(-1, ' ', false, json::error_handler_t::replace);
            return true;
        }
        if (!v3("eye", h.eye)) { *ok = false; *reply = "camera.set {eye: [x, y, z], at: [x, y, z] | dir: [x, y, z], up, fov (degrees, vertical), ms}; or follow (an actor) with eye and at in its space"; return true; }
        float at[3];
        if (v3("at", at)) { for (int i = 0; i < 3; i++) h.fwd[i] = at[i] - h.eye[i]; }
        else if (!v3("dir", h.fwd)) { *ok = false; *reply = "camera.set: `at` (a point to look at) or `dir`"; return true; }
        if (!v3("up", h.up)) { h.up[0] = 0; h.up[1] = 1; h.up[2] = 0; }
        h.fovY = p.value("fov", 0.0f);
        h.nearZ = p.value("near", 0.0f);
        h.farZ = p.value("far", 0.0f);
        h.until = GetTickCount() + static_cast<DWORD>(std::min(std::max(p.value("ms", 10000), 0), 3600000));
        h.on = true;
        float f[3] = {h.fwd[0], h.fwd[1], h.fwd[2]};
        if (!Normalize(f)) { *ok = false; *reply = "camera.set: the eye and the point are the same"; return true; }
        g_heldCam = h;
        *reply = json({{"held", true}, {"ms", static_cast<int>(h.until - GetTickCount())}, {"note", "drawn from the next frame; camera.release gives it back"}}).dump(-1, ' ', false, json::error_handler_t::replace);
        return true;
    }
    json out = {{"override", RequestedCameraName()}, {"frames_overridden", g_ovFrames},
                {"skipped", g_ovSkipped}, {"declined", g_ovDeclined}, {"last", g_ovLast}};
    out["active_provider"] = g_activeProvider ? ModIdOf(g_activeProvider) : "none";
    out["providers"] = json::array();
    for (const Provider &p : g_providers)
        out["providers"].push_back({{"mod", ModIdOf(p.camera.mod)}, {"priority", p.priority}});
    float o[3], d[3];
    if (RenderRay(400, 300, o, d)) {
        out["frame_camera"] = {{"eye", {o[0], o[1], o[2]}}, {"fwd", {d[0], d[1], d[2]}}};
    }
    *reply = out.dump(-1, ' ', false, json::error_handler_t::replace);
    return true;
}

int ViewAdd(MmlMod *mod, int w, int h, MmlViewFn fn, void *user, std::string *err) {
    if (!fn) { *err = "no function"; return 0; }
    if (w < 0 || h < 0 || w > 8192 || h > 8192 || (!w) != (!h)) { *err = "a size of 1..8192 each, or 0, 0 (the frame's)"; return 0; }
    if (std::count_if(g_views.begin(),g_views.end(),[&](const View &v) { return v.mod==mod; }) >= kMaxViews) {
        *err = "eight views already for this owner"; return 0;
    }
    if (g_views.size()>=64) { *err="64 scene views already";return 0; }
    View v{mod, g_nextHandle++, w, h, fn, user};
    g_views.push_back(v);
    return v.handle;
}

void ViewRemove(MmlMod *mod, int handle) {
    FrameViewRemove(mod, handle);
    if (handle == 0) {
        if (g_ov.mod == mod) g_ov = Override{};
        CameraProvider(mod, 0, nullptr, nullptr);
    }
    for (auto it = g_views.begin(); it != g_views.end();) {
        if (it->mod == mod && (handle == 0 || it->handle == handle)) {
            GfxViewForget(it->handle);
            it = g_views.erase(it);
        } else {
            ++it;
        }
    }
}

bool ViewOwns(MmlMod *mod, int handle) {
    return std::any_of(g_views.begin(), g_views.end(), [&](const View &v) { return v.handle == handle && v.mod == mod; });
}

void ViewsDraw(void *driver, void *scene, RenderFn render) {
    if (g_views.empty() || !game::g_ls3d || !game::g_exe || g_drawing) return;
    if (!g_freq.QuadPart) QueryPerformanceFrequency(&g_freq);
    if (!EnsureHooks()) {
        for (View &v : g_views) { v.skipped++; v.last = "skipped: " + g_hookWhy; }
        return;
    }
    std::vector<int> handles;   // (a view's function may add or take back views)
    for (const View &v : g_views) handles.push_back(v.handle);
    for (int handle : handles) {
        auto it = std::find_if(g_views.begin(), g_views.end(), [&](const View &v) { return v.handle == handle; });
        if (it == g_views.end() || !ModAlive(it->mod)) continue;
        uint8_t *cam = nullptr;
        if (SafeCamera(scene, &cam) || !cam) { it->skipped++; it->last = "skipped: the scene's camera is not LS3D's I3D_camera"; continue; }
        View copy = *it;
        DrawOne(copy, driver, scene, cam, render);
        it = std::find_if(g_views.begin(), g_views.end(), [&](const View &v) { return v.handle == handle; });
        if (it != g_views.end()) *it = copy;
    }
}

bool ViewMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (method != "view.state" && method != "view.show") return false;
    *ok = true;
    json p = json::parse(paramsJson.empty() ? "null" : paramsJson, nullptr, false);
    if (method == "view.show") {
        int handle = p.is_object() ? p.value("handle", 0) : 0;
        auto it = std::find_if(g_views.begin(), g_views.end(), [&](const View &v) { return v.handle == handle; });
        if (it == g_views.end()) { *ok = false; *reply = "no such view (view.state lists them)"; return true; }
        float rect[4] = {};
        if (p.contains("rect") && p["rect"].is_array() && p["rect"].size() == 4)
            for (int i = 0; i < 4; i++) rect[i] = p["rect"][i].get<float>();
        GfxViewShow(handle, rect);
        *reply = json({{"handle", handle}, {"rect", {rect[0], rect[1], rect[2], rect[3]}}, {"shown", rect[2] > 0}}).dump(-1, ' ', false, json::error_handler_t::replace);
        return true;
    }
    json views = json::array();
    auto r3 = [](double v) { return std::round(v * 1000) / 1000; };
    for (const View &v : g_views)
        views.push_back({{"mod", ModIdOf(v.mod)}, {"handle", v.handle}, {"size", {v.w, v.h}}, {"drawn", v.drawn}, {"skipped", v.skipped},
                         {"faults", v.faults}, {"last", v.last}, {"cpu_ms", r3(v.ms)},
                         {"eye", {v.eye[0], v.eye[1], v.eye[2]}}, {"fwd", {v.fwd[0], v.fwd[1], v.fwd[2]}}});
    json out = {{"views", views}, {"hooked", g_hooked},
                {"audio", {{"main_updates", g_audioMain}, {"aux_skipped", g_audioSkipped}}}};
    if (!game::g_ls3d) out["note"] = "no game known: no view is drawn";
    else if (g_hooksTried && !g_hooked) out["note"] = "no view is drawn: " + g_hookWhy;
    *reply = out.dump(-1, ' ', false, json::error_handler_t::replace);
    return true;
}

} // namespace host
