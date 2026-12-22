// LS3D camera ownership for the two engine adapters. The game keeps its
// camera and its listeners. Only the outer world render sees our lens.
#include "scene.h"
#include "services.h"
#include "mml/engine_camera.h"
#include "mml/engine_views.h"
#include <algorithm>
#include <d3d9.h>
#include "shadow_planes.h"
#include <cmath>

namespace host {
namespace {
using json = engine::Json;
#include "camera_geometry.inc"

const void *g_holdPos, *g_holdScene, *g_exact, *g_inputScene;
void *g_holdSector;
uint32_t serial = 0xb0000000;
struct CamSaved {
    bool active;
    const void *previousPos, *previousScene, *previousExact;
    void *previousSector;
    uint8_t world[64], params[1024];
    uint32_t flags, serial;
};
bool cameraReady() {
    const auto *b = engine::world.camera;
    return b && b->size >= sizeof *b && b->current && b->lens && b->update && b->invalidate &&
           b->end <= 4096 && b->params < b->end && b->end - b->params >= 0x3b4 &&
           b->end - b->params <= sizeof(CamSaved::params) && b->params >= 64 &&
           b->matrix >= sizeof(void *) && b->matrix <= b->params - 64 &&
           b->flags >= b->matrix + 64 && b->flags <= b->params - 4 &&
           b->serial >= b->flags + 4 && b->serial <= b->params - 4 &&
           b->sector >= b->params + 0x2a4 && b->sector <= b->end - sizeof(void *) &&
           !((b->matrix | b->flags | b->serial | b->params | b->sector) & 3);
}
template<typename T> T &at(uint8_t *base, unsigned off) { return *reinterpret_cast<T *>(base + off); }
uint8_t *CameraOf(void *scene) {
    return static_cast<uint8_t *>(engine::world.camera->current(scene));
}
DWORD SafeCamera(void *scene, uint8_t **cam) {
    __try {
        *cam = CameraOf(scene);
        g_inputScene = scene;
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); }
}
void GameCamera(uint8_t *cam, MmlViewCamera *c) {
    const auto &b = *engine::world.camera;
    *c = {};
    c->size = sizeof *c;
    memcpy(c->world, cam + b.matrix, sizeof c->world);
    auto *p = reinterpret_cast<float *>(cam + b.params + 0x64);
    c->tan_left = c->tan_right = p[0] != 0 ? 1.f / p[0] : 1.f;
    c->tan_down = c->tan_up = p[5] != 0 ? 1.f / p[5] : .75f;
    c->near_z = at<float>(cam, b.params + 4);
    c->far_z = at<float>(cam, b.params + 8);
}
void RestoreCam(uint8_t *cam, CamSaved &s) {
    if (!s.active) return;
    g_holdSector = s.previousSector;
    g_holdScene = s.previousScene;
    g_holdPos = s.previousPos;
    g_exact = s.previousExact;
    s.active = false;
    const auto &b = *engine::world.camera;
    memcpy(cam + b.matrix, s.world, sizeof s.world);
    at<uint32_t>(cam, b.flags) = s.flags;
    at<uint32_t>(cam, b.serial) = s.serial;
    memcpy(cam + b.params, s.params, b.end - b.params);
    b.invalidate();
}
void RestorePartialCamera(uint8_t *cam, CamSaved *s) {
    __try { RestoreCam(cam, *s); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void SaveCam(uint8_t *cam, CamSaved *s) {
    const auto &b = *engine::world.camera;
    memcpy(s->world, cam + b.matrix, sizeof s->world);
    s->flags = at<uint32_t>(cam, b.flags);
    s->serial = at<uint32_t>(cam, b.serial);
    memcpy(s->params, cam + b.params, b.end - b.params);
    s->previousSector = g_holdSector;
    s->previousScene = g_holdScene;
    s->previousPos = g_holdPos;
    s->previousExact = g_exact;
    s->active = true;
    g_holdScene = g_inputScene;
    g_holdPos = g_holdSector = nullptr;
    g_exact = cam;
}
void PlaceCamera(uint8_t *cam, const float *m, const CamSaved *s) {
    const auto &b = *engine::world.camera;
    memcpy(cam + b.matrix, m, sizeof s->world);
    at<uint32_t>(cam, b.flags) = s->flags | 0x20;
    at<uint32_t>(cam, b.serial) = serial++;
    if (serial >= 0xc0000000) serial = 0xb0000000;
    b.update(cam);
}
bool PutCamera(uint8_t *cam, const MmlViewCamera &c, CamSaved *s, std::string *why) {
    const auto &b = *engine::world.camera;
    float m[16], fov, aspect;
    if (!CameraBasis(c, m, fov, aspect, why)) return false;
    if (cam[b.params + 0x1c]) { *why = "the game camera is orthographic"; return false; }
    float n = c.near_z, f = c.far_z;
    if (!std::isfinite(n) || !std::isfinite(f) || !(n > 0.001f && f > n + 0.01f)) {
        n = at<float>(cam, b.params + 4);
        f = at<float>(cam, b.params + 8);
    }
    SaveCam(cam, s);
    if (!(c.flags & MML_VIEW_OWN_SECTOR)) {
        g_holdPos = cam + b.matrix + 48;
        g_holdSector = at<void *>(cam, b.sector);
    }
    b.lens(cam, fov, aspect, n, f);
    PlaceCamera(cam, m, s);
    CameraProjectionSides(cam + b.params + 0x24, c);
    return true;
}
MmlEngineViews viewsBinding{};
bool g_drawing, g_hooked, g_hooksTried;
bool g_shadowDrawing;
MmlEngineShadow shadowBinding{};
std::string g_hookWhy;
unsigned kSceneCallback, kSceneMask, kSceneListener, kSceneLensCount, kSceneRect;
unsigned kCamWorld, kCamView, kCamProj, kCamBackView, kCamViewProj;
template <class T> T &At(void *s, unsigned offset) { return at<T>(static_cast<uint8_t *>(s), offset); }
bool ViewGameReady() { return EngineViewsReady(); }
bool EnsureHooks() { return g_hooked; }
unsigned ViewMainAudio() { return viewsBinding.audio_main ? *viewsBinding.audio_main : 0; }
unsigned ViewSkippedAudio() { return viewsBinding.audio_skipped ? *viewsBinding.audio_skipped : 0; }

#include "view_runtime.inc"

bool PutOrtho(uint8_t *cam, const float world[16], float half, float halfY, float nearZ, float farZ,
              CamSaved *saved, std::string *why) {
    const auto &b = *engine::world.camera;
    if (cam[b.params + 0x1c]) { *why = "the game camera is orthographic"; return false; }
    if (!(half > 0.01f && halfY > 0.01f && farZ > nearZ + 0.01f && nearZ > 0.001f)) {
        *why = "an empty box"; return false;
    }
    SaveCam(cam, saved);
    g_holdPos = cam + b.matrix + 48;
    g_holdSector = at<void *>(cam, b.sector);
    shadowBinding.lens(cam, half, halfY, nearZ, farZ);
    PlaceCamera(cam, world, saved);
    const auto *proj = reinterpret_cast<const float *>(cam + kCamProj);
    if (!cam[b.params + 0x1c] || !(proj[0] > 0 && proj[5] > 0)) {
        RestoreCam(cam, *saved);
        *why = "invalid orthographic camera projection";
        return false;
    }
    auto *planes = reinterpret_cast<float *>(cam + shadowBinding.planes);
    BuildShadowPlanes(world, proj, planes, planes + 15);
    return true;
}
#include "view_shadow.inc"
} // namespace

bool ParseActor(const std::string &text, void **out, std::string *err) {
    *out = engine::resolve({{"actor", text}});
    bool found = false;
    if (engine::ready() && engine::attempt([&] { found = engine::known(*out, false); }) && found) return true;
    *out = nullptr;
    *err = "no such actor in this mission";
    return false;
}

#include "frame_camera.inc"
#include "view_api.inc"

bool EngineViewsBind(const MmlEngineViews *b) {
    constexpr unsigned baseSize = offsetof(MmlEngineViews, shadow);
    if (!b || b->size < baseSize || viewsBinding.size || !b->driver || !b->render ||
        !b->current || !b->view_proj || !b->audio_main || !b->audio_skipped ||
        b->callback < sizeof(void *) || b->callback > 4096 || b->mask > 4096 ||
        b->viewport > 4096 || b->listener > 4096 || b->lens_count > 4096 ||
        ((b->callback | b->listener) % sizeof(void *)) || ((b->viewport | b->lens_count) & 3) ||
        b->callback + sizeof(void *) != b->mask || b->mask + 4 > b->viewport ||
        b->viewport + 16 > b->listener || b->listener + sizeof(void *) > b->lens_count) return false;
    memcpy(&viewsBinding, b, baseSize);
    if (b->size >= sizeof *b && b->shadow && b->shadow->size >= sizeof(MmlEngineShadow)) {
        const auto &s = *b->shadow;
        if (s.viewport && s.lens && s.render && s.near_sector >= b->mask + 4 &&
            s.near_sector <= b->viewport - sizeof(void *) && s.child >= sizeof(void *) &&
            s.child <= 4096 && (s.near_sector | s.child) % sizeof(void *) == 0 &&
            s.planes <= 4096 && !(s.planes & 3) &&
            std::all_of(std::begin(s.props), std::end(s.props), [](void *p) { return p != nullptr; }))
            shadowBinding = s;
    }
    kSceneCallback = b->callback;
    kSceneMask = b->mask;
    kSceneListener = b->listener;
    kSceneLensCount = b->lens_count;
    kSceneRect = b->viewport;
    return true;
}
bool EngineViewsReady() {
    return viewsBinding.size && cameraReady() && EngineSupportsEvent(MML_EVENT_RENDER_WORLD);
}
bool EngineShadowReady() {
    if (!shadowBinding.size || !EngineViewsReady()) return false;
    const auto &b = *engine::world.camera;
    return shadowBinding.planes >= b.sector + sizeof(void *) && shadowBinding.planes + 80 <= b.end;
}
bool ViewAllowsLateShadow(void *scene) {
    if (!EngineShadowReady()) return false;
    __try {
        void *sector = At<void *>(scene, shadowBinding.near_sector);
        return sector && !At<void *>(sector, shadowBinding.child);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static bool ShadowBindings(void **cache, void **viewport, RenderFn &render, std::string *why) {
    if (!EngineShadowReady()) { *why = "no orthographic camera binding"; return false; }
    memcpy(cache, shadowBinding.props, sizeof shadowBinding.props);
    *viewport = shadowBinding.viewport;
    render = shadowBinding.render;
    return true;
}
#include "shadow_render.inc"

void EngineShadowsDraw(void *scene) {
    if (EngineShadowReady() && *viewsBinding.driver)
        ShadowsBeforeWorld(*viewsBinding.driver, scene, shadowBinding.render);
}

int ViewDrawingNow() { return g_drawing && !g_shadowDrawing ? g_stageHandle : 0; }
bool ShadowViewNow() { return g_shadowDrawing; }
bool ViewBackdropNow() {
    if (!viewsBinding.size || !engine::world.camera) return false;
    auto *cam = static_cast<uint8_t *>(*viewsBinding.current);
    return cam && *viewsBinding.view_proj == cam + engine::world.camera->params + 0x1e4;
}
void EngineViewsDraw(void *scene) {
    if (!g_views.empty() && EngineViewsReady() && *viewsBinding.driver)
        ViewsDraw(*viewsBinding.driver, scene, viewsBinding.render);
}

bool ViewProjectionOwned(const void *camera) { return camera && g_exact == camera; }
void EngineCameraInstall(MmlHost &api) {
    if (!cameraReady()) return;
    if (EngineViewsReady()) {
        kCamWorld = engine::world.camera->matrix;
        kCamView = engine::world.camera->params + 0x24;
        kCamProj = kCamView + 0x40;
        kCamViewProj = kCamView + 0x80;
        kCamBackView = kCamView + 0x100;
        g_hooksTried = g_hooked = true;
    }
    if (EngineGameCameraReady()) {
        api.game_camera = [](MmlMod *m, MmlGameCamera *out) -> int {
            return MainThread() == GetCurrentThreadId() && ModAlive(m) && GameCamera(out);
        };
        api.game_camera_mode = [](MmlMod *m, int mode) -> int {
            return MainThread() == GetCurrentThreadId() && ModAlive(m) && GameCameraMode(m, mode);
        };
        api.game_camera_fov = [](MmlMod *m, float fov) -> int {
            return MainThread() == GetCurrentThreadId() && ModAlive(m) && GameCameraFov(m, fov);
        };
    }
    api.camera_provider = [](MmlMod *m, int priority, MmlViewFn fn, void *u) -> int {
        return MainThread() == GetCurrentThreadId() && ModAlive(m) && CameraProvider(m, priority, fn, u);
    };
    api.camera_override = [](MmlMod *m, MmlViewFn fn, void *u) -> int {
        return MainThread() == GetCurrentThreadId() && ModAlive(m) && CameraOverride(m, fn, u);
    };
    api.camera_projection_state = [](MmlMod *m, const void *camera) -> int {
        if (MainThread() != GetCurrentThreadId() || !ModAlive(m)) return 0;
        return GameCameraProjection(camera) | (g_exact && !camera ? MML_CAMERA_PROJECTION_EXACT : 0);
    };
}
void EngineCameraRemove(MmlMod *mod) {
    GameCameraModGone(mod);
    ViewRemove(mod, 0);
}
} // namespace host

int __cdecl mml_engine_bind_views(const MmlEngineViews *b) { return !host::MainThread() && host::EngineViewsBind(b); }
int __cdecl mml_engine_view_active() { return host::MainThread() == GetCurrentThreadId() && (host::ShadowViewNow() || host::ViewDrawingNow()); }
int __cdecl mml_engine_shadow_active() { return host::MainThread() == GetCurrentThreadId() && host::ShadowViewNow(); }

void *__cdecl mml_engine_sector(const void *scene, const void *eye) {
    using namespace host;
    return MainThread() == GetCurrentThreadId() && scene && scene == g_holdScene && eye && eye == g_holdPos
        ? g_holdSector : nullptr;
}
