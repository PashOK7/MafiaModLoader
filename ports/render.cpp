// Same device and frame-camera contract as the ASI. Only the producer of
// the outer scene, post-world and presentation notifications is different.
#include "host.h"
#include "d3dmirror.h"
#include "scene.h"
#include "city.h"
#include "mml/engine_surface.h"
#include "services.h"
#include "json.hpp"
#include <d3d9.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace host {
#include "render_device.inc"
static bool WireframeSupported() { return EngineSupportsEvent(MML_EVENT_RENDER_WORLD); }
#include "wireframe.inc"
bool EngineWorldScene(void *scene);
void EngineScreenshotPresent(void *device);
void EngineGfxBeforeReset();
void EngineGfxAfterReset(bool success);
void EngineGfxDetach();
void EngineGfxFogBegin();
void EngineGfxFogEnd();
uint64_t EngineGfxFogCalls();
namespace {
void *device8, *outer, *lastScene;
unsigned depth, surfaceFlags;
bool inUi, uiTaken, drewUi;
uint64_t uiPasses, softwareFog;
void endUi(bool finish) {
    if (!inUi) return;
    if (finish && !drewUi && EngineDrawReady()) EngineDrawPass();
    if (uiTaken) GfxUiEnd();
    inUi = uiTaken = drewUi = false;
}
bool world, stageSeen, lastWorld, resetting, lost;
uint64_t renders, worlds, stages, presents, resets, dropped;

void releaseState() {
    if (g_block) g_block->Release();
    g_block = nullptr;
    g_blockFor = nullptr;
    g_targetCount = 0;
}
void forgetScene() {
#ifdef _WIN64
    if (TexturePrefetchWanted()) TexturePrefetchReset();
    SkinBeforeReset();
#endif
    EngineVisibilityEnd();
    EngineGroupEnd();
    GeomFrameDrawing(false);
    endUi(false);
    EngineGfxFogEnd();
    WireframeEnd();
    FrameCameraEnd();
    g_haveFrameCamera = false;
    lastScene = outer = nullptr;
    stageSeen = world = lastWorld = false;
    depth = 0;
}
void bind(void *d8, void *d9) {
    if (device8) {
        WireframeDetach();
        endUi(false);
        EngineGfxDetach();
        ScreenshotBeforeReset();
    }
    releaseState();
    forgetScene();
    device8 = d8;
    g_dev9For = d9 ? d8 : nullptr;
    g_dev9 = static_cast<IDirect3DDevice9 *>(d9);
    resetting = lost = false;
}

// Direct3D 8 has no state block COM interface. Its token is a DWORD on
// both platforms. As with 9, a block alone does not save the render targets.
struct State8 {
    DWORD token{};
    IUnknown *target{}, *ds{};
    D3DVIEWPORT9 viewport{};
};
void restore8(void *state) {
    auto &s = *static_cast<State8 *>(state);
    using Set = HRESULT (__stdcall *)(void *, IUnknown *, IUnknown *);
    using Block = HRESULT (__stdcall *)(void *, DWORD);
    using VP = HRESULT (__stdcall *)(void *, const D3DVIEWPORT9 *);
    Slot<Set>(device8, 31)(device8, s.target, s.ds);
    Slot<Block>(device8, 54)(device8, s.token);
    Slot<VP>(device8, 40)(device8, &s.viewport);
}
void draw8(const MmlEvent *ev) {
    State8 s;
    using Get = HRESULT (__stdcall *)(void *, IUnknown **);
    using Create = HRESULT (__stdcall *)(void *, D3DSTATEBLOCKTYPE, DWORD *);
    using Delete = HRESULT (__stdcall *)(void *, DWORD);
    using VP = HRESULT (__stdcall *)(void *, D3DVIEWPORT9 *);
    if (FAILED(Slot<Create>(device8, 57)(device8, D3DSBT_ALL, &s.token))) { ++dropped; return; }
    HRESULT hr = Slot<Get>(device8, 33)(device8, &s.ds);
    if ((hr == D3DERR_NOTFOUND || SUCCEEDED(hr)) &&
        SUCCEEDED(Slot<Get>(device8, 32)(device8, &s.target)) && s.target &&
        SUCCEEDED(Slot<VP>(device8, 41)(device8, &s.viewport))) {
        if (ev) Dispatch(*ev, restore8, &s);
        else { DrawWorldNow(nullptr); restore8(&s); }
    }
    else ++dropped;
    Slot<Delete>(device8, 56)(device8, s.token);
    if (s.target) s.target->Release();
    if (s.ds) s.ds->Release();
}

void emit(MmlEventType type, bool drawing = false, int value = 0, int view = 0) {
    if (!Subscribed(type)) return;
    MmlEvent ev{};
    ev.size = sizeof ev;
    ev.type = type;
    ev.scene = outer;
    ev.world = world;
    ev.device = device8;
    ev.value = value;
    ev.view = view;
    if (!drawing) { Dispatch(ev); return; }
    auto d = Device9(device8);
    if (!d) return draw8(&ev);
    Kept k = Keep(d);
    if (k.block && k.targets[0] && k.haveViewport) Dispatch(ev, RestoreDrawing, &k);
    else ++dropped;
    ReleaseDrawing(k);
}
} // namespace

void RenderViewWorld(int handle) {
    GfxQuiet(true);
    emit(MML_EVENT_VIEW_WORLD, true, 0, handle);
    GfxQuiet(false);
}

namespace {
MmlEngineGroups groups;
bool observing, observingMotion;
}
bool EngineBindGroups(const MmlEngineGroups *layout) {
    constexpr size_t original = offsetof(MmlEngineGroups, vertexPos);
    if (!layout || layout->size < original || groups.size) return false;
    constexpr size_t motionLayout = offsetof(MmlEngineGroups, materialTexture);
    const unsigned vertexPos = layout->size >= motionLayout ? layout->vertexPos : 0;
    if (vertexPos > 4096 || vertexPos % sizeof(void *)) return false;
    const unsigned fields[] = {layout->entrySort, layout->entryGroup, layout->entrySector,
        layout->entryTexture, layout->entryEnv, layout->visualData, layout->visualLods,
        layout->shadowOwner, layout->lodFirst, layout->lodDef, layout->lodCache,
        layout->lodCacheFirst, layout->defRigid};
    for (unsigned field : fields) if (!field || field > 4096 || field % 4) return false;
    if (layout->size >= sizeof groups) {
        const unsigned names[] = {layout->materialTexture, layout->textureName};
        for (auto off : names) if (!off || off > 4096 || off % sizeof(void *)) return false;
        if (!layout->billboardAxis || layout->billboardAxis > 4092 || layout->billboardAxis % 4 ||
            layout->billboardMode != layout->billboardAxis + 4) return false;
        groups = *layout;
    } else std::memcpy(&groups, layout, original);
    groups.vertexPos = vertexPos;
    return true;
}
bool EngineGroupsReady() { return groups.size && engine::world.geometry; }
bool EngineGeometryReady() { return groups.materialTexture && EngineGroupsReady() && EngineViewsReady(); }
const MmlEngineGroups &EngineGroups() { return groups; }
int EngineGroupBegin(int kind, void *visual, void *entry) {
    if (!groups.size || !visual || !entry || observing || depth != 1 || !world || (stageSeen && !ShadowViewNow()) ||
        kind < MML_GROUP_OBJECT || kind > MML_GROUP_SHADOW) return 0;
    if (kind == MML_GROUP_SHADOW && ShadowViewNow()) return MML_GROUP_SKIP;
    const bool motion = MotionFrameActive() && !ViewDrawingNow() && !ShadowViewNow();
    if (groups.materialTexture && kind != MML_GROUP_SHADOW) {
        const int action = EngineGeometryBegin(kind, visual, static_cast<unsigned char *>(entry));
        if (action == MML_GROUP_SKIP) return action;
        observing = action == MML_GROUP_OBSERVE;
    }
    if (!motion) return observing ? MML_GROUP_OBSERVE : 0;
    const auto *e = static_cast<unsigned char *>(entry);
    const void *key = kind == MML_GROUP_SHADOW
        ? reinterpret_cast<const void *>(static_cast<uintptr_t>(*reinterpret_cast<const unsigned *>(e + groups.entrySort)))
        : *reinterpret_cast<const void *const *>(e + groups.entryGroup);
    MotionGroupBegin(kind, visual, key, true);
    observing = observingMotion = true;
    return MML_GROUP_OBSERVE;
}
void EngineGroupEnd() {
    if (observingMotion) MotionGroupEnd();
    if (observing) EngineGeometryEnd();
    observing = observingMotion = false;
}
bool EngineSurfaceBind(unsigned flags) {
    if (surfaceFlags || !flags || flags & ~(MML_SURFACE_UI | MML_SURFACE_VERTEX_FOG)) return false;
    surfaceFlags = flags;
    return true;
}
bool EngineUiReady() { return (surfaceFlags & MML_SURFACE_UI) != 0; }
bool EngineFogReady() { return (surfaceFlags & MML_SURFACE_VERTEX_FOG) != 0; }
bool EngineDrawQueued() {
    if (!EngineDrawReady() || (inUi && drewUi)) return false;
    if (inUi) drewUi = true;
    EngineDrawPass();
    return true;
}
bool EngineVertexFog(unsigned char *dst, unsigned stride, unsigned count, int mode) {
    if (!world || !depth || ((stageSeen || !AtmosphereReady()) && !SceneCollecting()) ||
        !dst || !stride || (mode != 0 && mode != 1))
        return false;
    ++softwareFog;
    for (unsigned i = 0; i < count; ++i) dst[static_cast<size_t>(i) * stride] = mode ? 0 : 255;
    return true;
}

void *RenderDevice(int version) {
    if (GetCurrentThreadId() != MainThread()) return nullptr;
    return version == 8 ? device8 : version == 9 ? Device9(device8) : nullptr;
}
int RenderCamera(MmlRenderCamera *out) {
    if (!out || out->size < sizeof *out || GetCurrentThreadId() != MainThread() || resetting || lost) return 0;
    bool ok = false;
    SafeCamera(device8, out, &ok);
    return ok;
}
void EngineRenderInstall(MmlHost &api) {
    if (EngineSupportsEvent(MML_EVENT_PRESENT)) {
        api.render_device = RenderDevice;
        api.render_camera = RenderCamera;
    }
    if (EngineSupportsEvent(MML_EVENT_RENDER_WORLD)) {
        EngineCameraInstall(api);
        api.camera_project = [](MmlMod *m, const float *p, float *s) -> int {
            return ModAlive(m) && MainThread() == GetCurrentThreadId() && p && s && RenderProject(p, s);
        };
        api.camera_ray = [](MmlMod *m, float x, float y, float *o, float *d) -> int {
            return ModAlive(m) && MainThread() == GetCurrentThreadId() && o && d && RenderRay(x, y, o, d);
        };
    }
}

void EngineRenderForget(bool stop) {
    if (depth && world) {
        ScaleAfterRender();
        GfxAfterWorld();
    }
    AtmosphereSceneClosed();
    if (stop) { bind(nullptr, nullptr); surfaceFlags = 0; groups = {}; }
    else forgetScene();
}

bool EngineDevice(unsigned op, void *d8, void *d9, int succeeded) {
    if (!d8 || !EngineSupportsEvent(MML_EVENT_PRESENT)) return false;
    if (op == MML_DEVICE_ATTACH) {
        if (depth || (device8 && device8 != d8)) return false;
        bind(d8, d9);
        if (d9 && EngineGeometryReady()) VbRenameInstall(d9);
        return true;
    }
    if (d8 != device8) return false;
    switch (op) {
    case MML_DEVICE_DETACH: bind(nullptr, nullptr); return true;
    case MML_DEVICE_SHOW:
        if (resetting || lost || depth) return false;
        ++presents;
        emit(MML_EVENT_PRESENT, true);
        EngineScreenshotPresent(d8);
        return true;
    case MML_DEVICE_RESETTING:
        if (resetting || depth) return false;
        resetting = true;
        ScreenshotBeforeReset();
        forgetScene();
        releaseState();
        ++resets;
        emit(MML_EVENT_DEVICE_RESET_BEGIN);
        EngineGfxBeforeReset();
        return true;
    case MML_DEVICE_RESTORED:
        if (!resetting) return false;
        resetting = false;
        lost = !succeeded;
        EngineGfxAfterReset(!lost);
        emit(MML_EVENT_DEVICE_RESET_END, false, succeeded ? 1 : 0);
        return true;
    default: return false;
    }
}

bool EngineRender(unsigned stage, void *scene, void *d8, int isWorld) {
    if (!scene || !d8 || resetting || lost || !EngineSupportsEvent(MML_EVENT_RENDER_WORLD)) return false;
    if (stage == MML_RENDER_BEGIN) {
        if (!device8) bind(d8, nullptr);
        if (d8 != device8) return false;
        if (++depth != 1) return true;
        outer = scene;
        world = isWorld < 0 ? EngineWorldScene(scene) : isWorld != 0;
        stageSeen = false;
        ++renders;
        if (world) ++worlds;
        GfxFrameBegin();
        if (world) engine::beforePoses();
        emit(MML_EVENT_RENDER_BEGIN);
        if (world) {
            engine::flushPoses();
            ScaleBeforeRender();
            GameCameraFrame();
            FrameCameraBegin(scene);
#ifdef _WIN64
            SkinFrameBegin();
            EngineCityPrepare(scene);
            if (TexturePrefetchWanted()) TexturePrefetchFrame(scene);
#endif
            GeomFrameBegin();
            GfxViewsNewFrame();
            MirrorFrame();
            GfxMarkTiming(GfxTimingMark::ShadowBegin);
            EngineShadowsDraw(scene);
            GfxMarkTiming(GfxTimingMark::ShadowEnd);
            { ProfScope ps(nullptr, "scene views"); EngineViewsDraw(scene); }
            MirrorFrame();
            GfxBeforeWorld();
            if (EngineFogReady()) EngineGfxFogBegin();
            GfxMarkTiming(GfxTimingMark::WorldBegin);
            WireframeBegin(d8);
            EngineVisibilityBegin();
            GeomFrameDrawing(true);
        }
        return true;
    }
    if (!depth || d8 != device8) return false;
    if (stage == MML_RENDER_UI_BEGIN || stage == MML_RENDER_UI_END) {
        if (depth != 1 || outer != scene || !EngineUiReady()) return false;
        if (stage == MML_RENDER_UI_END) {
            if (!inUi) return false;
            endUi(true);
        } else {
            if (inUi) return false;
            inUi = true;
            drewUi = false;
            ++uiPasses;
            uiTaken = world && stageSeen && GfxUiBegin();
        }
        return true;
    }
    if (stage == MML_RENDER_WORLD) {
        if (depth != 1 || outer != scene || stageSeen) return false;
        WireframeEnd();
        ++stages;
        stageSeen = true;
        if (world) {
            GeomFrameDrawing(false);
            GfxMarkTiming(GfxTimingMark::WorldEnd);
            GfxTakeWorldLight();
            EngineGfxFogEnd();
            bool ok = false;
            SafeCamera(device8, &g_frameCamera, &ok);
            g_haveFrameCamera = ok && g_frameCamera.width > 0 && g_frameCamera.height > 0 &&
                                g_frameCamera.proj[0] != 0 && g_frameCamera.proj[5] != 0;
        }
        GfxQuiet(true);
        SceneCollectStage(world);
        emit(MML_EVENT_RENDER_WORLD, true);
        SceneCollectStage(false);
        if (world && DrawWorldWanted()) {
            if (auto *d = Device9(device8)) {
                Kept k = Keep(d);
                if (k.block && k.targets[0] && k.haveViewport) {
                    DrawWorldNow(d);
                    RestoreDrawing(&k);
                } else ++dropped;
                ReleaseDrawing(k);
            } else draw8(nullptr);
        }
        GfxQuiet(false);
        if (world) {
            { ProfScope ps(nullptr, "graphics bridge"); GfxStage1(); }
            GfxMarkTiming(GfxTimingMark::BridgeEnd);
            GfxViewsShowNow();
        }
        return true;
    }
    if (stage != MML_RENDER_END || (depth == 1 && scene != outer)) return false;
    if (--depth == 0) {
        endUi(false);
        EngineGfxFogEnd();
        WireframeEnd();
        if (world) {
            GeomFrameDrawing(false);
            EngineVisibilityEnd();
            ScaleAfterRender();
            FrameCameraEnd();
            GfxAfterWorld();
            GeomFrameEnd();
        ShadersFrameEnd();
        }
        emit(MML_EVENT_RENDER_END);
        lastScene = outer;
        lastWorld = world;
        outer = nullptr;
        world = false;
    }
    return true;
}

std::string EngineRenderState() {
    using json = nlohmann::json;
    json j{{"hooked", EngineSupportsEvent(MML_EVENT_RENDER_WORLD)}, {"renders", renders}, {"world_renders", worlds},
           {"presents", presents}, {"stage1", stages}, {"resets", resets}, {"resetting", resetting}, {"lost", lost},
           {"ui_passes", uiPasses},
           {"fog", {{"atmosphere_ready", AtmosphereReady()}, {"hardware_calls", EngineGfxFogCalls()},
                    {"vertex_calls", softwareFog}}},
           {"state_capture_failures", dropped}, {"device", device8 != nullptr}, {"d3d9", RenderDevice(9) != nullptr},
           {"wireframe", {{"owners",g_wireframeOwners.size()}, {"ready",g_wireframeReady}, {"draws",g_wireframeDraws}}},
           {"world", lastScene && lastWorld}, {"last_scene_world", lastScene && lastWorld},
           {"direct3d9", RenderDevice(9) != nullptr}, {"camera", nullptr}};
    if (g_haveFrameCamera) {
        const auto &c = g_frameCamera;
        j["camera"] = {{"eye", {c.eye.x, c.eye.y, c.eye.z}}, {"fwd", {c.fwd.x, c.fwd.y, c.fwd.z}},
                       {"width", c.width}, {"height", c.height}, {"near", c.near_z}, {"far", c.far_z},
                       {"viewport", {c.width, c.height}}, {"fov_y_deg", c.fov_y * 57.29578f},
                       {"fov_x", c.fov_x}, {"fov_y", c.fov_y}};
    }
    return j.dump();
}
} // namespace host
