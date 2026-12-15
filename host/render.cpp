// The frame's drawing as events for mods (mml.h MML_EVENT_RENDER_*, MML_EVENT_PRESENT, render_device,
// render_camera; docs/MODDING.md "Drawing in the 3D world").
//
// LS3D draws a frame's scene in I3D_driver::Render (game_build.h `render`, stdcall(driver, scene); both builds),
// the mission's world or a menu's scene, and calls the scene's callback (game_build.h `draw2d`, the game's) with
// stage 1 once the 3D world is drawn and with stage 2 for the 2D things (the game draws its HUD, menus and console
// there; at stage 1 it does nothing: 1.2's 0x5BD8D0 tests stage == 2 only). The game's scenes ask for both stages
// (their mask, I3D_scene +0x144 in 1.2, is 6). So: RENDER_BEGIN and RENDER_END around the outermost Render (LS3D
// draws other scenes from inside the world's: those are not told), RENDER_WORLD at its stage 1 (draw.cpp's hook of
// the callback calls RenderStage), PRESENT in the device's Present (screenshot.cpp's hook calls RenderPresent,
// before a screenshot is copied: what mods draw there is in it). The graphics bridge (gfx.cpp) hangs on the same
// points of the world's scene: its depth buffer swapped around Render, its passes at stage 1 after RENDER_WORLD.
//
// While mods draw with the game's device (RENDER_WORLD, PRESENT), the loader keeps the game's state: on Direct3D 9
// (the game on a wrapper) the state block and the target bindings are restored between callbacks. The viewport is
// restored after the targets so that the next draw inherits the current render size. On plain Direct3D 8 nothing
// is kept (a mod puts back what it changes). Nothing is done in a frame no mod subscribed to the event.
//
// Bridge method (game thread): render.state (the hook, frames, the last scene, whether it was the world, stage 1
// seen, the device and its Direct3D 9 interface, the camera).
#include "host.h"
#include <d3d9.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <utility>
#include "json.hpp"
#include "mml/game/game_build.h"
#include "mml/game/game.h"

using json = nlohmann::json;

namespace host {
namespace {

RenderFn oRender;   // (host.h)
bool g_hooked;
int g_depth;                    // Render inside Render
void *g_scene;                  // the outermost Render's scene, while it draws
bool g_world;
uint64_t g_renders, g_worldRenders, g_stage1, g_presents;
bool g_stage1ThisRender;
void *g_lastScene;
bool g_lastWorld;
void DistanceBeforeFrame();
bool SyncFogHooks(std::string *err);
void ResidencyBeforeFrame();

// Direct3D 8 by its vtable (no headers): the slots used here.
enum { kDev8GetTransform = 38, kDev8GetViewport = 41 };
template <class F> F Slot(void *obj, int i) { return reinterpret_cast<F>((*reinterpret_cast<void ***>(obj))[i]); }

// Scene wireframe affects only triangle draws in the main world's geometry phase.
std::vector<MmlMod *> g_wireframeOwners;
void *g_wireframeDevice;
uint64_t g_wireframeDraws;
bool g_wireframeReady;
enum { kWireSetState = 50, kWireGetState = 51 };
using WireStateGet = HRESULT(__stdcall *)(void *, D3DRENDERSTATETYPE, DWORD *);
using WireStateSet = HRESULT(__stdcall *)(void *, D3DRENDERSTATETYPE, DWORD);

struct WireFill {
    void *device = nullptr;
    DWORD old = D3DFILL_SOLID;
    WireFill(void *d, D3DPRIMITIVETYPE type) {
        if (d != g_wireframeDevice || type < D3DPT_TRIANGLELIST || type > D3DPT_TRIANGLEFAN ||
            GetCurrentThreadId() != MainThread()) return;
        if (SUCCEEDED(Slot<WireStateGet>(d, kWireGetState)(d, D3DRS_FILLMODE, &old)) && old != D3DFILL_WIREFRAME &&
            SUCCEEDED(Slot<WireStateSet>(d, kWireSetState)(d, D3DRS_FILLMODE, D3DFILL_WIREFRAME))) {
            device = d;
            ++g_wireframeDraws;
        }
    }
    ~WireFill() {
        if (device) Slot<WireStateSet>(device, kWireSetState)(device, D3DRS_FILLMODE, old);
    }
};

template <size_t> using WireArg = uint32_t;
template <int, class> struct WireDraw;
template <int Vt, size_t... I> struct WireDraw<Vt, std::index_sequence<I...>> {
    using Fn = HRESULT(__stdcall *)(void *, D3DPRIMITIVETYPE, WireArg<I>...);
    static inline Fn next;
    static HRESULT __stdcall Draw(void *device, D3DPRIMITIVETYPE type, WireArg<I>... args) {
        WireFill fill(device, type);
        return next(device, type, args...);
    }
};
struct WireSite { int slot; void *detour; void **next; uintptr_t address = 0; };
template <int Vt, size_t OtherArgs> WireSite MakeWireSite() {
    using Hook = WireDraw<Vt, std::make_index_sequence<OtherArgs>>;
    return {Vt, reinterpret_cast<void *>(&Hook::Draw), reinterpret_cast<void **>(&Hook::next)};
}
WireSite g_wireSites[] = {MakeWireSite<70, 2>(), MakeWireSite<71, 4>(), MakeWireSite<72, 3>(), MakeWireSite<73, 7>()};

void WireframeUnhook() {
    g_wireframeReady = false;
    for (auto &s : g_wireSites) {
        if (s.address) HookRemoveLink(nullptr, s.address, s.detour);
        s.address = 0;
    }
}

void WireframeBegin(void *device) {
    if (!device || g_wireframeOwners.empty()) return;
    if (g_wireframeReady) {
        const bool same = std::all_of(std::begin(g_wireSites), std::end(g_wireSites), [&](const WireSite &s) {
            return s.address == Slot<uintptr_t>(device, s.slot);
        });
        if (!same) WireframeUnhook();
    }
    if (!g_wireframeReady) {
        std::string error;
        for (auto &s : g_wireSites) {
            const auto at = Slot<uintptr_t>(device, s.slot);
            if (!at || !HookAdd(nullptr, at, s.detour, s.next, &error)) {
                WireframeUnhook();
                return;
            }
            s.address = at;
        }
        g_wireframeReady = true;
    }
    g_wireframeDevice = device;
}

void WireframeEnd() {
    g_wireframeDevice = nullptr;
    if (g_wireframeReady && g_wireframeOwners.empty()) WireframeUnhook();
}

void *Device8() {
    if (!game::g_ls3d || !game::Ls3d().d3dDevice) return nullptr;
    void *dev = nullptr;
    MemRead(ModuleBase("LS3DF.dll") + game::Ls3d().d3dDevice, &dev, sizeof dev);
    return dev;
}

// Its Direct3D 9 interface (a wrapper's), looked up once a device.
void *g_dev9For;
IDirect3DDevice9 *g_dev9;
IDirect3DDevice9 *Device9(void *dev8) {
    if (!dev8) return nullptr;
    if (dev8 == g_dev9For) return g_dev9;
    g_dev9For = dev8;
    g_dev9 = nullptr;
    IDirect3DDevice9 *d9 = nullptr;
    auto qi = Slot<HRESULT(__stdcall *)(void *, REFIID, void **)>(dev8, 0);
    if (SUCCEEDED(qi(dev8, __uuidof(IDirect3DDevice9), reinterpret_cast<void **>(&d9))) && d9) {
        d9->Release();   // (the wrapper's device holds it)
        g_dev9 = d9;
    }
    return g_dev9;
}

bool IsWorld(void *scene) {
    if (!game::g_exe || !scene) return false;
    void *mission = nullptr, *world = nullptr;
    if (!MemRead(game::Exe().missionPtr, &mission, sizeof mission) || !mission) return false;
    MemRead(reinterpret_cast<uintptr_t>(mission) + game::kMissionScene, &world, sizeof world);
    return world == scene;
}

// The game's Direct3D 9 state kept around mods' drawing.
IDirect3DStateBlock9 *g_block;
IDirect3DDevice9 *g_blockFor;
DWORD g_targetCount;
struct Kept {
    IDirect3DDevice9 *device = nullptr;
    IDirect3DStateBlock9 *block = nullptr;
    IDirect3DSurface9 *targets[D3D_MAX_SIMULTANEOUS_RENDERTARGETS]{};
    IDirect3DSurface9 *ds = nullptr;
    DWORD targetCount = 0;
    D3DVIEWPORT9 viewport{};
    bool haveViewport = false;
};
Kept Keep(IDirect3DDevice9 *d) {
    Kept k;
    if (!d) return k;
    if (g_blockFor != d) {
        if (g_block && g_blockFor) g_block->Release();   // (a device made anew: the old block went with the old one)
        g_block = nullptr;
        g_blockFor = d;
        if (FAILED(d->CreateStateBlock(D3DSBT_ALL, &g_block))) g_block = nullptr;
        D3DCAPS9 caps{};
        g_targetCount = SUCCEEDED(d->GetDeviceCaps(&caps))
            ? std::clamp<DWORD>(caps.NumSimultaneousRTs, 1, D3D_MAX_SIMULTANEOUS_RENDERTARGETS) : 1;
    }
    k.device = d;
    k.block = g_block && SUCCEEDED(g_block->Capture()) ? g_block : nullptr;
    k.targetCount = g_targetCount;
    for (DWORD i = 0; i < k.targetCount; ++i) d->GetRenderTarget(i, &k.targets[i]);
    d->GetDepthStencilSurface(&k.ds);
    k.haveViewport = SUCCEEDED(d->GetViewport(&k.viewport));
    return k;
}
void RestoreDrawing(void *state) {
    const auto &k = *static_cast<const Kept *>(state);
    auto *d = k.device;
    if (!d) return;
    for (DWORD i = 0; i < k.targetCount; ++i)
        if (k.targets[i] || i != 0) d->SetRenderTarget(i, k.targets[i]);
    d->SetDepthStencilSurface(k.ds);
    if (k.block) k.block->Apply();
    // SetRenderTarget can reset the viewport to the backing surface's full size.
    if (k.haveViewport) d->SetViewport(&k.viewport);
}
void ReleaseDrawing(Kept &k) {
    for (auto *target : k.targets) if (target) target->Release();
    if (k.ds) k.ds->Release();
}

MmlEvent Ev(MmlEventType type, void *dev) {
    MmlEvent ev{};
    ev.size = sizeof ev;
    ev.type = type;
    ev.scene = g_scene;
    ev.world = g_world ? 1 : 0;
    ev.device = dev;
    return ev;
}

// A drawing event, the device's state kept around it.
void DispatchDrawing(const MmlEvent &ev) {
    if (!Subscribed(ev.type)) return;
    Kept k = Keep(Device9(ev.device));
    GfxQuiet(true);
    Dispatch(ev, k.device ? RestoreDrawing : nullptr, &k);
    GfxQuiet(false);
    ReleaseDrawing(k);
}

int __stdcall hkRender(void *driver, void *scene) {
    if (!WindowRenderReady()) return 0; // native ResetDevice has freed its global vertex/index buffers
    if (++g_depth != 1) {
        int r = oRender(driver, scene);
        g_depth--;
        return r;
    }
    g_scene = scene;
    g_world = IsWorld(scene);
    WindowScene(scene);
    g_stage1ThisRender = false;
    g_renders++;
    if (g_world) g_worldRenders++;
    void *dev = Device8();
    if (dev) ScreenshotHookPresent(nullptr);   // (PRESENT: the device's Present hooked once it exists)
    GfxFrameBegin();   // (gfx.cpp: the frame's GPU time, to its Present)
    if (g_world) HumansBeforeRender();   // (humans.cpp: the poses the bridge holds; the mods' bone_set come after)
    if (Subscribed(MML_EVENT_RENDER_BEGIN)) Dispatch(Ev(MML_EVENT_RENDER_BEGIN, dev));
    if (g_world) HumansFlushPoses();
    if (g_world) {
        SkinFrameBegin();   // (skin.cpp: the frame's count, for the palettes drawn before)
        GeomFrameBegin();   // (geom.cpp: the game's geometry hidden, surveyed, captured)
        GameCameraFrame();   // (gamecam.cpp: a mod's field of view held on the game's camera)
        DistanceBeforeFrame();
        FrameCameraBegin(scene);   // (view.cpp: the frame drawn from a mod's camera; the views start from it)
        ResidencyBeforeFrame();   // resolve camera-relative regions AFTER the current override, before any view
        if (TexturePrefetchWanted()) TexturePrefetchFrame(scene);
        ScaleBeforeRender();   // (scale.cpp: the actors drawn at the mods' sizes: the shadows and the views too)
        GfxMarkTiming(GfxTimingMark::ShadowBegin);
        ShadowsBeforeWorld(driver, scene, oRender);   // (shadows.cpp: the map from the sun, LS3D drawing it, before the views)
        GfxMarkTiming(GfxTimingMark::ShadowEnd);
        GfxViewsNewFrame();
        {
            ProfScope ps(nullptr, "scene views");
            ProfPhaseScope ph(2);
            ViewsDraw(driver, scene, oRender);   // (view.cpp: the scene from the mods' cameras, before the frame's own)
        }
        GfxBeforeWorld();   // (gfx.cpp: the readable depth buffer, when a mod has a pass)
        GeomFrameDrawing(true);
        GfxMarkTiming(GfxTimingMark::WorldBegin);
    }
    int r;
    {
        ProfPhaseScope ph(1);
        if (g_world) WireframeBegin(dev);
        r = g_world ? RenderWithVisibility(0, oRender, driver, scene) : oRender(driver, scene);
        WireframeEnd();
    }
    if (g_world) {
        ScaleAfterRender();   // (their own sizes back before anything of the game's reads them)
        FrameCameraEnd();   // (the game's camera back)
        GeomFrameDrawing(false);
        GfxAfterWorld();
        GeomFrameEnd();
        ShadersFrameEnd();   // (shaders.cpp: the survey done)
    }
    if (Subscribed(MML_EVENT_RENDER_END)) Dispatch(Ev(MML_EVENT_RENDER_END, dev));
    g_lastScene = scene;
    g_lastWorld = g_world;
    g_scene = nullptr;
    g_depth--;
    return r;
}

bool Camera(void *dev8, MmlRenderCamera *c) {
    if (!dev8) return false;
    D3DMATRIX v{}, p{};
    D3DVIEWPORT9 vp{};   // (D3DVIEWPORT8: the same layout)
    if (auto *d9 = Device9(dev8)) {
        if (FAILED(d9->GetTransform(D3DTS_VIEW, &v)) || FAILED(d9->GetTransform(D3DTS_PROJECTION, &p)) ||
            FAILED(d9->GetViewport(&vp))) return false;
    } else {
        auto getT = Slot<HRESULT(__stdcall *)(void *, D3DTRANSFORMSTATETYPE, D3DMATRIX *)>(dev8, kDev8GetTransform);
        auto getV = Slot<HRESULT(__stdcall *)(void *, D3DVIEWPORT9 *)>(dev8, kDev8GetViewport);
        if (FAILED(getT(dev8, D3DTS_VIEW, &v)) || FAILED(getT(dev8, D3DTS_PROJECTION, &p)) ||
            FAILED(getV(dev8, &vp))) return false;
    }
    uint32_t size = c->size;
    *c = MmlRenderCamera{};
    c->size = size;
    memcpy(c->view, &v, sizeof c->view);
    memcpy(c->proj, &p, sizeof c->proj);
    c->right = {v._11, v._21, v._31};
    c->up = {v._12, v._22, v._32};
    c->fwd = {v._13, v._23, v._33};
    // the view's translation is -eye in the camera's axes: eye = -(t.x right + t.y up + t.z fwd)
    c->eye = {-(v._41 * c->right.x + v._42 * c->up.x + v._43 * c->fwd.x),
              -(v._41 * c->right.y + v._42 * c->up.y + v._43 * c->fwd.y),
              -(v._41 * c->right.z + v._42 * c->up.z + v._43 * c->fwd.z)};
    if (p._11 != 0) c->fov_x = 2.0f * std::atan(1.0f / p._11);
    if (p._22 != 0) c->fov_y = 2.0f * std::atan(1.0f / p._22);
    if (p._33 != 0) c->near_z = -p._43 / p._33;
    if (p._33 != 1) c->far_z = p._43 / (1.0f - p._33);
    c->width = static_cast<int>(vp.Width);
    c->height = static_cast<int>(vp.Height);
    return true;
}
DWORD SafeCamera(void *dev8, MmlRenderCamera *c, bool *ok) {
    __try { *ok = Camera(dev8, c); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { *ok = false; return GetExceptionCode(); }
}

// The camera the last frame of the mission's world was drawn with (taken at its stage 1): camera_project, camera_ray.
MmlRenderCamera g_frameCamera{sizeof(MmlRenderCamera)};
bool g_haveFrameCamera;
} // namespace

int RenderProject(const float w[3], float out[3]) {
    if (!g_haveFrameCamera) return 0;
    const MmlRenderCamera &c = g_frameCamera;
    float d[3] = {w[0] - c.eye.x, w[1] - c.eye.y, w[2] - c.eye.z};
    float z = d[0] * c.fwd.x + d[1] * c.fwd.y + d[2] * c.fwd.z;
    if (!(z > c.near_z * 0.5f)) return 0;   // behind the camera
    float x = d[0] * c.right.x + d[1] * c.right.y + d[2] * c.right.z, y = d[0] * c.up.x + d[1] * c.up.y + d[2] * c.up.z;
    // NDC from the projection (row vectors): x' = x _11 + z _31, w' = z
    float nx = (x * c.proj[0] + z * c.proj[8]) / z, ny = (y * c.proj[5] + z * c.proj[9]) / z;
    out[0] = (nx + 1) * 400.0f;
    out[1] = (1 - ny) * 300.0f;
    out[2] = z;
    return 1;
}

bool RenderFrameCamera(MmlRenderCamera *out) {
    if (!g_haveFrameCamera) return false;
    *out = g_frameCamera;
    return true;
}

int RenderRay(float x, float y, float origin[3], float dir[3]) {
    if (!g_haveFrameCamera) return 0;
    const MmlRenderCamera &c = g_frameCamera;
    float nx = x / 400.0f - 1, ny = 1 - y / 300.0f;
    float vx = (nx - c.proj[8]) / c.proj[0], vy = (ny - c.proj[9]) / c.proj[5];
    float d[3] = {c.right.x * vx + c.up.x * vy + c.fwd.x, c.right.y * vx + c.up.y * vy + c.fwd.y, c.right.z * vx + c.up.z * vy + c.fwd.z};
    float l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(l > 0)) return 0;
    origin[0] = c.eye.x; origin[1] = c.eye.y; origin[2] = c.eye.z;
    dir[0] = d[0] / l; dir[1] = d[1] / l; dir[2] = d[2] / l;
    return 1;
}

void RenderInit() {
    if (!game::g_ls3d || !game::Ls3d().render) return;
    std::string err;
    uintptr_t at = ModuleBase("LS3DF.dll") + game::Ls3d().render;
    g_hooked = HookAdd(nullptr, at, reinterpret_cast<void *>(&hkRender), reinterpret_cast<void **>(&oRender), &err);
    if (!g_hooked) HWARN("render: I3D_driver::Render not hooked: %s", err.c_str());
}

void RenderStage(int stage) {
    if (g_depth == 1 && (stage == 1 || stage == 2)) WireframeEnd();
    if (stage != 1 || g_depth != 1 || g_stage1ThisRender) return;   // the outermost scene's, once
    g_stage1ThisRender = true;
    g_stage1++;
    if (g_world) GfxMarkTiming(GfxTimingMark::WorldEnd);
    if (g_world) GfxTakeWorldLight();   // the world's fog and sun: what was drawn up to here
    if (g_world) { bool ok = false; SafeCamera(Device8(), &g_frameCamera, &ok); g_haveFrameCamera = g_haveFrameCamera || ok; }
    GfxQuiet(true);                     // (the mods' drawing is not the world's light)
    SceneCollectStage(g_world);
    DispatchDrawing(Ev(MML_EVENT_RENDER_WORLD, Device8()));
    SceneCollectStage(false);
    if (g_world && DrawWorldWanted()) {   // (worlddraw.cpp: the mods' and the bridge's shapes, after the mods' drawing)
        IDirect3DDevice9 *d9 = Device9(Device8());
        Kept k = Keep(d9);
        DrawWorldNow(d9);
        RestoreDrawing(&k);
        ReleaseDrawing(k);
    }
    GfxQuiet(false);
    if (g_world) {                      // the graphics bridge: the frame with the mods' drawing in it to the passes
        ProfScope ps(nullptr, "graphics bridge");
        ProfPhaseScope ph(3);
        GfxStage1();
        GfxMarkTiming(GfxTimingMark::BridgeEnd);
    }
    if (g_world) GfxViewsShowNow();     // view.show: views copied onto the frame
}

int SceneWireframe(MmlMod *owner, int enabled) {
    if (GetCurrentThreadId() != MainThread()) return 0;
    if (!enabled) {
        SceneWireframeModGone(owner);
        return 1;
    }
    if (!g_hooked) return 0;
    if (std::find(g_wireframeOwners.begin(), g_wireframeOwners.end(), owner) == g_wireframeOwners.end())
        g_wireframeOwners.push_back(owner);
    return 1;
}

void SceneWireframeModGone(MmlMod *owner) {
    g_wireframeOwners.erase(std::remove(g_wireframeOwners.begin(), g_wireframeOwners.end(), owner), g_wireframeOwners.end());
    if (g_wireframeOwners.empty() && !g_wireframeDevice && g_wireframeReady) WireframeUnhook();
}

void RenderViewWorld(int handle) {
    if (!Subscribed(MML_EVENT_VIEW_WORLD)) return;
    void *dev8 = Device8();
    MmlEvent ev = Ev(MML_EVENT_VIEW_WORLD, dev8);
    ev.view = handle;
    DispatchDrawing(ev);
}

void RenderPresent(void *dev8) {
    g_presents++;
    DispatchDrawing(Ev(MML_EVENT_PRESENT, dev8));
}

void *RenderDevice(int version) {
    void *dev = Device8();
    if (version == 8) return dev;
    if (version == 9) return Device9(dev);
    return nullptr;
}

int RenderCamera(MmlRenderCamera *out) {
    if (!out) return 0;
    bool ok = false;
    SafeCamera(Device8(), out, &ok);
    return ok ? 1 : 0;
}

// ---- LS3D's driver states a measure changes (render.set): I3D_driver's SetState and GetState (its vtable +0x14,
// +0x18, stdcall(driver, id[, value])); RS_USE_OCCLUSION (39: the occluders hide what is behind them, a sector's
// visuals tested against them every frame) and RS_LOD_QUALITY (20: a float, 1 by default, the levels of detail's
// distance scale). Game thread.
namespace {
constexpr int kRsLodQuality = 20, kRsOcclusion = 39;
using DrvSetFn = int(__stdcall *)(void *self, int id, int value);
using DrvGetFn = int(__stdcall *)(void *self, int id);
void *Driver() {
    if (!game::g_exe || !game::Exe().i3dDriver) return nullptr;
    void *d = nullptr;
    __try { d = *reinterpret_cast<void **>(game::Exe().i3dDriver); } __except (EXCEPTION_EXECUTE_HANDLER) { d = nullptr; }
    return d;
}
int DrvGet(void *d, int id) { return (*reinterpret_cast<DrvGetFn **>(d))[0x18 / 4](d, id); }
void DrvSet(void *d, int id, int v) { (*reinterpret_cast<DrvSetFn **>(d))[0x14 / 4](d, id, v); }
float AsFloat(int v) { float f; memcpy(&f, &v, 4); return f; }
int AsInt(float f) { int v; memcpy(&v, &f, 4); return v; }

// ---- The whole city (render.set's whole_city), everything the game would leave out of a far view put in:
// - the city's buildings (cache.bin's blocks), streamed by the game within 200 m of the camera (game_build.h
//   cityCache): held, CacheTick does not run; in its place every block not active is made so by the game's own
//   ActivateBlock and their fade-ins ended at once (they are timed by the game's time, which a measure may hold).
//   After a mission's load the new cache's blocks are made active at its first tick. Given back, the game's tick
//   puts the far blocks away itself at its next turn;
// - the occluders (RS_USE_OCCLUSION off: what they hide is tested by the frustum alone; their state given back);
// - the draw distance of each visual, its last LOD's (hkGetLod below);
// - the game camera's far plane (HoldFar below; camera.set's camera has its own `far`).
constexpr int kBlockSize = 0x74;
using CacheTickFn = char(__fastcall *)(void *cache, void *edx, int dtMs);
using ActivateFn = void(__thiscall *)(void *cache, int block);
using FinishFadesFn = void(__thiscall *)(void *mission);
CacheTickFn oCacheTick;
bool g_wholeCity, g_cacheHooked;
bool g_customDistance, g_distanceTick, g_cacheUpdated, g_streamHooked;
using InRangeFn = char(__fastcall *)(void *cache, void *edx, int block, float x, float z, float radius);
using DeactivateFn = void(__fastcall *)(void *cache, void *edx, int block);
InRangeFn oInRange;
DeactivateFn oDeactivate;
float g_streamRadius = 1000.0f;
int g_occlusionBefore = 1;
uint64_t g_blocksActivated;
struct ResidencyBox {float lo[3]{},hi[3]{};bool camera=false,applied=true;float radius=0;};
std::map<MmlMod *,ResidencyBox> g_residency;
uint64_t g_residencyScene=1;
bool g_nativeCacheTick=false,g_residencyFailed=false;

struct Blocks { uint8_t *begin; int count; };
Blocks CityBlocks() {
    Blocks b{};
    if (!game::g_exe || !game::Exe().cityCache) return b;
    __try {
        uint8_t *cache = reinterpret_cast<uint8_t *>(game::Exe().cityCache);
        if (!cache[0x24]) return b;   // (no city cache in this mission)
        uint8_t *begin = *reinterpret_cast<uint8_t **>(cache + 4), *end = *reinterpret_cast<uint8_t **>(cache + 8);
        if (begin && end > begin) b = {begin, static_cast<int>((end - begin) / kBlockSize)};
    } __except (EXCEPTION_EXECUTE_HANDLER) { b = {}; }
    return b;
}
int ActiveBlocks(const Blocks &b) {
    int n = 0;
    for (int i = 0; i < b.count; i++) n += b.begin[i * kBlockSize + 4] != 0;
    return n;
}
} // namespace

const void *TextureCityBlocks(std::vector<TextureCityBlock> &blocks) {
    blocks.clear();
    const auto native = CityBlocks();
    if (native.count <= 0 || native.count > 4096) return nullptr;
    for (int i = 0; i < native.count; ++i) {
        auto *block = native.begin + i * kBlockSize;
        blocks.push_back({game::at<float>(block, 0x18), game::at<float>(block, 0x1C),
                          game::at<float>(block, 0x20), block[4] != 0});
    }
    return native.begin;
}

namespace {
bool AppendTextureStaticRoots(uint8_t *block, std::vector<void *> &roots) {
    // Both ActivateBlock/DeactivateBlock turn these native frames on/off without destroying them.
    if (void *root = game::at<void *>(block, 0)) roots.push_back(root);
    const auto first = game::at<uintptr_t>(block, 0x0C), last = game::at<uintptr_t>(block, 0x10);
    if (first == last) return true;
    if (!first || last < first || (last - first) % sizeof(void *) ||
        (last - first) / sizeof(void *) > 4096) return false;
    for (auto at = first; at < last; at += sizeof(void *)) {
        void *root = nullptr;
        if (!MemRead(at, &root, sizeof(root))) return false;
        if (root) roots.push_back(root);
    }
    return true;
}

template<class Visit>
bool TextureModelPlacements(uint8_t *block, Visit visit) {
    const auto first = game::at<uintptr_t>(block, 0x68), last = game::at<uintptr_t>(block, 0x6C);
    if (first == last) return true;
    if (!first || last < first || (last - first) % 0x44 || (last - first) / 0x44 > 4096) return false;
    for (auto at = first; at < last; at += 0x44) {
        uint8_t usesModel = 0;
        if (!MemRead(at + 0x34, &usesModel, sizeof(usesModel))) return false;
        if (!usesModel) continue;
        uint16_t ids[2]{};
        if (!MemRead(at + 2, ids, sizeof(ids))) return false;
        if (ids[0] != 0xFFFF && !visit(at, ids[0], ids[1])) return false;
    }
    return true;
}

void *TextureModelFrame(uint16_t model, uint16_t slot) {
    const uintptr_t cache = game::Exe().cityCache;
    uintptr_t types[2]{}, pool[2]{};
    if (!MemRead(cache + 0x14, types, sizeof(types)) || !types[0] ||
        types[1] < types[0] || model >= (types[1] - types[0]) / 0x14 ||
        !MemRead(types[0] + model * 0x14u + 8, pool, sizeof(pool)) ||
        !pool[0] || pool[1] < pool[0] || slot >= (pool[1] - pool[0]) / 8) return nullptr;
    void *root = nullptr;
    return MemRead(pool[0] + slot * 8u, &root, sizeof(root)) ? root : nullptr;
}
}

bool TextureCitySources(unsigned index, std::vector<void *> &roots, std::vector<TextureCityPlacement> &models) {
    const auto native = CityBlocks();
    if (index >= static_cast<unsigned>(native.count)) return false;
    auto *block = native.begin + index * kBlockSize;
    return AppendTextureStaticRoots(block, roots) &&
        TextureModelPlacements(block, [&](uintptr_t at, uint16_t model, uint16_t) {
            // ActivateBlock in both builds writes these transforms into the model and
            // applies a separate scale to the visuals in its native flat frame list.
            TextureCityPlacement placement{model};
            if (!MemRead(at + 0x08, placement.position, sizeof placement.position) ||
                !MemRead(at + 0x14, placement.rotation, sizeof placement.rotation) ||
                !MemRead(at + 0x24, placement.scale, sizeof placement.scale) ||
                !MemRead(at + 0x38, placement.visual_scale, sizeof placement.visual_scale)) return false;
            models.push_back(placement);
            return true;
        });
}

void *TextureCityModelTemplate(uint16_t model) {
    // Both builds clone from slot zero. Its placement can change, its model materials are shared.
    return TextureModelFrame(model, 0);
}

void TextureCityRoots(unsigned index, std::vector<void *> &roots) {
    const auto native = CityBlocks();
    if (index >= static_cast<unsigned>(native.count)) return;
    auto *block = native.begin + index * kBlockSize;
    if (!block[4]) return;
    AppendTextureStaticRoots(block, roots);

    TextureModelPlacements(block, [&](uintptr_t, uint16_t model, uint16_t slot) {
        if (slot != 0xFFFF)
            if (void *root = TextureModelFrame(model, slot)) roots.push_back(root);
        return true;
    });
}

namespace {
bool ResidencyTouches(const uint8_t *block,const ResidencyBox &box){
    if(!box.applied)return false;
    const float x=*reinterpret_cast<const float *>(block+0x18),z=*reinterpret_cast<const float *>(block+0x1C),r=*reinterpret_cast<const float *>(block+0x20);
    return std::isfinite(x)&&std::isfinite(z)&&std::isfinite(r)&&r>=0&&
        x+r>=box.lo[0]&&x-r<=box.hi[0]&&z+r>=box.lo[2]&&z-r<=box.hi[2];
}
bool ResidencyWanted(int block){
    if(g_residency.empty())return false;const Blocks b=CityBlocks();if(block<0||block>=b.count)return false;
    for(const auto &owner:g_residency)if(ResidencyTouches(b.begin+block*kBlockSize,owner.second))return true;
    return false;
}
// Finish ONLY fade records appended by this native ActivateBlock. Native FinishTimeTransparentObjects would
// also finish unrelated mission fades. Layout and setter/release calls verified in BOTH native functions.
bool ActivateResidentBlock(void *cache,int block){
    __try{
        const auto &e=game::Exe();void *mission=*reinterpret_cast<void **>(e.missionPtr);if(!mission)return false;
        const uintptr_t before=game::at<uintptr_t>(mission,0x84),end=game::at<uintptr_t>(mission,0x88);
        if(end<before||(end-before)%8||(end-before)>8u*1000000)return false;const size_t count=(end-before)/8;
        reinterpret_cast<ActivateFn>(e.cacheActivate)(cache,block);
        const uintptr_t startNow=game::at<uintptr_t>(mission,0x84),endNow=game::at<uintptr_t>(mission,0x88);
        if(endNow<startNow||(endNow-startNow)%8||(endNow-startNow)/8<count||(endNow-startNow)>8u*1000000)return false;
        // Remove each appended record before its native virtual calls, exactly as the native reverse loop.
        while(game::at<uintptr_t>(mission,0x88)>startNow+count*8){
            uintptr_t &tail=game::at<uintptr_t>(mission,0x88);tail-=8;void *visual=*reinterpret_cast<void **>(tail);
            if(!visual)return false;
            using Alpha=int(__stdcall *)(void *,float);Slot<Alpha>(visual,0x84/4)(visual,1.0f);
            using Release=unsigned(__stdcall *)(void *);Slot<Release>(visual,0)(visual);
        }
        return true;
    }__except(EXCEPTION_EXECUTE_HANDLER){return false;}
}
void ResidencyBeforeFrame(){
    g_residencyFailed=false;if(g_residency.empty()||!game::g_exe)return;
    MmlViewCamera camera{};const bool haveCamera=FrameCameraState(g_scene,&camera);
    for(auto &owner:g_residency)if(owner.second.camera){
        auto &box=owner.second;box.applied=haveCamera;
        if(haveCamera)for(unsigned a=0;a<3;a++){
            box.lo[a]=camera.world[12+a]-box.radius;box.hi[a]=camera.world[12+a]+box.radius;
            box.applied=box.applied&&std::isfinite(box.lo[a])&&std::isfinite(box.hi[a]);
        }
    }
    const Blocks b=CityBlocks();void *cache=reinterpret_cast<void *>(game::Exe().cityCache);
    for(int i=0;i<b.count;i++)if(!b.begin[i*kBlockSize+4]&&ResidencyWanted(i)){
        if(!ActivateResidentBlock(cache,i)||!b.begin[i*kBlockSize+4]){g_residencyFailed=true;return;}
    }
}
void ResidencyReconcileLater(){
    // Let the native cache remove now-unowned blocks using its own range/hysteresis, even with time held.
    if(game::g_exe&&CityBlocks().count)game::at<int>(reinterpret_cast<void *>(game::Exe().cityCache),0x28)=100;
}
// Every block active, their fade-ins ended: the count made active now.
int ActivateAll() {
    const Blocks b = CityBlocks();
    const game::ExeBuild &e = game::Exe();
    int made = 0;
    for (int i = 0; i < b.count; i++)
        if (!b.begin[i * kBlockSize + 4]) { reinterpret_cast<ActivateFn>(e.cacheActivate)(reinterpret_cast<void *>(e.cityCache), i); made++; }
    if (made) {
        void *mission = *reinterpret_cast<void **>(e.missionPtr);
        if (mission) reinterpret_cast<FinishFadesFn>(e.missionFinishFades)(mission);
        g_blocksActivated += made;
    }
    return made;
}
// The game camera's far plane (the mission's scene's camera, I3D_scene +0x17C: the one CacheTick streams around),
// set by the game once at a mission's load (600 m in the city): held at g_cityFar by its own SetRange (I3D_camera's
// vtable +0x58), the game's put back after. A far plane the game sets meanwhile (a mission's load) is the one put back.
constexpr int kCamNearZ = 0x144, kCamFarZ = 0x148, kCamSetRange = 0x58 / 4;
using CamSetRangeFn = int(__stdcall *)(void *cam, float lo, float hi);
float g_cityFar = 5000.0f, g_gameFar;
void *g_farCamera;
void *SceneCamera() {
    void *mission = *reinterpret_cast<void **>(game::Exe().missionPtr);
    void *scene = mission ? game::at<void *>(mission, 0x10) : nullptr;
    return scene ? game::at<void *>(scene, 0x17C) : nullptr;
}
void HoldFar(bool hold) {
    void *cam = SceneCamera();
    if (!cam) return;
    const float nearZ = game::at<float>(cam, kCamNearZ), farZ = game::at<float>(cam, kCamFarZ);
    if (cam != g_farCamera) { g_farCamera = cam; g_gameFar = farZ; }
    auto setRange = (*reinterpret_cast<CamSetRangeFn **>(cam))[kCamSetRange];
    if (hold && farZ != g_cityFar) { g_gameFar = farZ; setRange(cam, nearZ, g_cityFar); }
    else if (!hold && farZ == g_cityFar && g_gameFar > nearZ) setRange(cam, nearZ, g_gameFar);
}
void DistanceBeforeFrame() {
    std::string why;
    if (SyncFogHooks(&why)) AtmosphereFrameBegin();
    else { AtmosphereSceneClosed(); Log(MML_LOG_WARN, "render", "native fog hooks: %s", why.c_str()); }
    HoldFar(g_wholeCity || g_customDistance);
    if (g_customDistance) if (void *cam = SceneCamera()) {
        const float px = game::at<float>(cam, 0x1A4), py = game::at<float>(cam, 0x1B8);
        if (px != 0 && py != 0) g_streamRadius = g_cityFar * std::sqrt(1.0f + 1.0f / (px * px) + 1.0f / (py * py));
    }
}

// Keep native pool cleanup, the 100 ms cadence, quad tests and 30 m hysteresis. Only a custom-distance tick's
// activation radius changes. Its old 230/580 m deactivation test is replaced by the same native quad test at
// the new radius + 30, after activation. Other callers (mission teardown included) retain native behavior.
char __fastcall hkInRange(void *cache, void *edx, int block, float x, float z, float radius) {
    if (g_distanceTick) { radius = g_streamRadius; g_cacheUpdated = true; }
    return oInRange(cache, edx, block, x, z, radius);
}
void __fastcall hkDeactivate(void *cache, void *edx, int block) {
    if (!g_distanceTick&&!(g_nativeCacheTick&&ResidencyWanted(block)))oDeactivate(cache, edx, block);
}
// While a mod's camera (or camera.set's) is drawn, the city's blocks are streamed around it, not around the game's
// camera it stands in for: CacheTick reads the scene camera frame's world position (its matrix's translation, +0x40,
// with the world matrix valid: flag 0x20), so for the tick that translation is the drawn eye, put back after. (Without
// it a free camera flew over an empty city: only what is within 200 m of the player was there.)
constexpr int kFrameWorldPos = 0x40, kFrameFlagsAt = 0xAC;
char CacheTickAround(void *cache, void *edx, int dtMs) {
    float eye[3];
    void *cam = FrameCameraEye(eye) ? SceneCamera() : nullptr;
    if (!cam || !(game::at<uint32_t>(cam, kFrameFlagsAt) & 0x20)) return oCacheTick(cache, edx, dtMs);
    float *pos = &game::at<float>(cam, kFrameWorldPos), was[3] = {pos[0], pos[1], pos[2]};
    for (int i = 0; i < 3; i++) pos[i] = eye[i];
    char r = oCacheTick(cache, edx, dtMs);
    for (int i = 0; i < 3; i++) pos[i] = was[i];
    return r;
}
char __fastcall hkCacheTick(void *cache, void *edx, int dtMs) {
    if (!g_wholeCity) {
        g_cacheUpdated = false;
        g_distanceTick = g_customDistance;
        char r;g_nativeCacheTick=true;
        __try{r=CacheTickAround(cache,edx,dtMs);}__finally{g_nativeCacheTick=false;}
        g_distanceTick = false;
        if (g_customDistance && g_cacheUpdated) {
            const Blocks b = CityBlocks();
            const float x = game::at<float>(cache, 0x2C), z = game::at<float>(cache, 0x34);
            for (int i = 0; i < b.count; i++)
                if (b.begin[i * kBlockSize + 4] && !ResidencyWanted(i) && !oInRange(cache, nullptr, i, x, z, g_streamRadius + 30.0f))
                    oDeactivate(cache, nullptr, i);
        }
        HoldFar(g_customDistance);
        return r;
    }
    ActivateAll();
    HoldFar(true);
    return 0;
}
// No visual left out by its distance: past the start of its last LOD's fade (0.5 * the last LOD's distance + the LOD
// before's, or the last LOD's own when that is nearer: game_build.h getObjectLod) the caller's squared distance is
// made that start, so the game's own code picks its last LOD and draws it whole (alpha 1); the levels of detail
// nearer are the game's. The caller's variable is written: m_AddFGroups reads its fade from it after.
using GetLodFn = int(__fastcall *)(void *visual, float *dist2);
GetLodFn oGetLod;
bool g_lodHooked;
const float *g_lodQuality;   // LS3D's RSLodQuality
uint64_t g_lodKept;   // visuals drawn past their last LOD's distance (or its fade), all frames
struct SourceLodState { void *visual;int lod;uint32_t changed; };
std::vector<SourceLodState> g_sourceLods;
int SourceLod(void *visual,float *dist2){
    // GetObjectLOD is not pure: it writes cur_lod (+20C), which RenderFGroup uses to select its buffer/count.
    // Returning a bare zero prepares one level but consumes a previously camera-selected level instead.
    g_sourceLods.push_back({visual,game::at<int>(visual,0x20C),game::at<uint32_t>(visual,0x1D8)&0x2000000u});
    const uint32_t callback=game::at<uint32_t>(visual,kFrameFlagsAt)&0x400u;
    game::at<uint32_t>(visual,kFrameFlagsAt)&=~0x400u; // source preparation must not send gameplay LOD callbacks
    *dist2=0;int result;
    __try{result=oGetLod(visual,dist2);}__finally{game::at<uint32_t>(visual,kFrameFlagsAt)|=callback;}
    return result;
}
int __fastcall hkGetLod(void *visual, float *dist2) {
    if(SceneCollecting())return SourceLod(visual,dist2);
    if (g_wholeCity || g_customDistance) {
        const uint8_t *mesh = game::at<uint8_t *>(visual, 0x1E0);
        const int n = mesh ? *reinterpret_cast<const int *>(mesh + 8) : 0;
        const uint8_t *last = n > 0 ? *reinterpret_cast<uint8_t *const *>(mesh + 0xC + (n - 1) * 4) : nullptr;
        const float far2 = last ? *reinterpret_cast<const float *>(last + 0x38) : 0.0f;
        if (far2 > 0) {
            float fade = 0.5f * far2;
            if (n > 1)
                if (const uint8_t *before = *reinterpret_cast<uint8_t *const *>(mesh + 0xC + (n - 2) * 4))
                    fade += *reinterpret_cast<const float *>(before + 0x38);
            const float q = *g_lodQuality * game::at<float>(visual, 0x114);
            const float limit = std::min(fade, far2) * 0.999f * q * q;
            if (*dist2 > limit && limit > 0) { *dist2 = limit; g_lodKept++; }
        }
    }
    return oGetLod(visual, dist2);
}
json CityJson() {
    const Blocks b = CityBlocks();
    json j = {{"whole", g_wholeCity}, {"blocks", b.count}, {"active", ActiveBlocks(b)}, {"activated", g_blocksActivated},
              {"lods_kept", g_lodKept}, {"far", g_cityFar}, {"distance_mode", g_wholeCity ? 2 : g_customDistance ? 1 : 0},
              {"stream_radius", g_customDistance ? json(g_streamRadius) : json(nullptr)}};
    if (g_gameFar > 0) j["game_far"] = g_gameFar;
    return j;
}
bool HookCacheTick(std::string *err) {
    if (g_cacheHooked) return true;
    const game::ExeBuild &e = game::Exe();
    if (!e.cacheTick) { *err = "the city's streaming is not known in this build"; return false; }
    if (!HookAdd(nullptr, e.cacheTick, reinterpret_cast<void *>(&hkCacheTick), reinterpret_cast<void **>(&oCacheTick), err)) return false;
    g_cacheHooked = true;
    return true;
}

// Hardware/table fog and the software vertex-fog path must agree. Intercept LS3D's own fog setter, preserving
// its enable/disable decisions for HUD, backdrop and fog-free sectors. No D3D state or IGraph cache is bypassed.
// Software fog uses the light's percent-of-camera-far fields: borrow ONLY those two derived fields for its call,
// restoring them immediately. The scene's light, color and mission data remain intact.
using FogFn = void(__fastcall *)(int state, int type, float start, float end, uint32_t color);
using FogProcessFn = void(__fastcall *)(uint8_t *alpha, float *vertices, unsigned stride, unsigned count, void *light, int mode);
FogFn oFog;
FogProcessFn oFogProcess;
bool g_fogHooked;
bool g_sourceRadiance;
int g_fogMode;
float g_fogStart = 100.0f, g_fogEnd = 1000.0f;
uint64_t g_fogCalls, g_fogVertexCalls;
void __fastcall hkFog(int state, int type, float start, float end, uint32_t color) {
    if(g_sourceRadiance && state==1)state=0;
    if (g_depth && g_world && (g_fogMode || AtmosphereReady()) && state == 1) {
        g_fogCalls++;
        if (g_fogMode == 1 || AtmosphereReady()) state = 0;
        else { type = 0; start = g_fogStart; end = g_fogEnd; }
    }
    oFog(state, type, start, end, color);
}
void __fastcall hkFogProcess(uint8_t *alpha, float *vertices, unsigned stride, unsigned count, void *light, int mode) {
    if(g_sourceRadiance && light && (mode==0 || mode==1)){
        for(unsigned i=0;i<count;i++)alpha[i*stride]=mode==0?255:0;
        return;
    }
    if (!g_depth || !g_world || (!g_fogMode && !AtmosphereReady()) || !light || (mode != 0 && mode != 1)) {
        oFogProcess(alpha, vertices, stride, count, light, mode);
        return;
    }
    g_fogVertexCalls++;
    if (g_fogMode == 1 || AtmosphereReady()) {
        for (unsigned i = 0; i < count; i++) alpha[i * stride] = mode == 0 ? 255 : 0;
        return;
    }
    void *cam = *reinterpret_cast<void **>(ModuleBase("LS3DF.dll") + game::Ls3d().currentCamera);
    const float farZ = cam ? game::at<float>(cam, kCamFarZ) : 0;
    if (!(farZ > 0)) { oFogProcess(alpha, vertices, stride, count, light, mode); return; }
    float &nearRatio = game::at<float>(light, 0x19C), &farRatio = game::at<float>(light, 0x1D0);
    const float wasNear = nearRatio, wasFar = farRatio;
    nearRatio = g_fogStart / g_fogEnd;
    farRatio = g_fogEnd / farZ;
    oFogProcess(alpha, vertices, stride, count, light, mode);
    nearRatio = wasNear;
    farRatio = wasFar;
}
json FogJson() {
    return {{"mode", g_fogMode}, {"start", g_fogStart}, {"end", g_fogEnd},
            {"atmosphere_ready", AtmosphereReady()},
            {"hardware_calls", g_fogCalls}, {"vertex_calls", g_fogVertexCalls}};
}
bool HookFog(std::string *err) {
    if (g_fogHooked) return true;
    const uintptr_t ls = ModuleBase("LS3DF.dll");
    const auto &l = game::Ls3d();
    if (!l.setFog || !l.fogProcess) { *err = "native fog is not known in this build"; return false; }
    if (!HookAdd(nullptr, ls + l.setFog, reinterpret_cast<void *>(&hkFog), reinterpret_cast<void **>(&oFog), err)) return false;
    if (!HookAdd(nullptr, ls + l.fogProcess, reinterpret_cast<void *>(&hkFogProcess), reinterpret_cast<void **>(&oFogProcess), err)) {
        HookRemoveLink(nullptr, ls + l.setFog, reinterpret_cast<void *>(&hkFog));
        return false;
    }
    g_fogHooked = true;
    return true;
}
bool SyncFogHooks(std::string *err) {
    if (g_sourceRadiance || g_fogMode || AtmosphereActive() || AtmosphereReady()) return HookFog(err);
    if (g_fogHooked) {
        const uintptr_t ls = ModuleBase("LS3DF.dll");
        HookRemoveLink(nullptr, ls + game::Ls3d().setFog, reinterpret_cast<void *>(&hkFog));
        HookRemoveLink(nullptr, ls + game::Ls3d().fogProcess, reinterpret_cast<void *>(&hkFogProcess));
        g_fogHooked = false;
    }
    return true;
}
} // namespace

void RenderMissionClosed() {
    TexturePrefetchReset();
    g_farCamera = nullptr;
    g_gameFar = 0;
    FrameCameraMissionClosed();
    AtmosphereSceneClosed();
    SceneResidencySceneChanged();
}

bool SceneResidencySet(MmlMod *mod,const float lo[3],const float hi[3]){
    if(!mod||SceneCollecting())return false;
    if(!lo&&!hi){if(g_residency.erase(mod))ResidencyReconcileLater();return true;}
    if(!lo||!hi)return false;
    for(unsigned a=0;a<3;a++)if(!std::isfinite(lo[a])||!std::isfinite(hi[a])||lo[a]>hi[a]||hi[a]-lo[a]>20000)return false;
    if(game::g_exe){std::string error;const auto &e=game::Exe();
        if(!e.cacheActivate||!e.cacheDeactivate||!HookCacheTick(&error))return false;
        if(!oDeactivate&&!HookAdd(nullptr,e.cacheDeactivate,reinterpret_cast<void *>(&hkDeactivate),reinterpret_cast<void **>(&oDeactivate),&error))return false;
    }
    ResidencyBox box;std::copy_n(lo,3,box.lo);std::copy_n(hi,3,box.hi);
    auto found=g_residency.find(mod);if(found!=g_residency.end()&&!found->second.camera&&
        !memcmp(found->second.lo,box.lo,sizeof box.lo)&&!memcmp(found->second.hi,box.hi,sizeof box.hi))return true;
    const bool replacing=found!=g_residency.end();g_residency[mod]=box;if(replacing)ResidencyReconcileLater();return true;
}
bool SceneResidencyCameraSet(MmlMod *mod,float radius){
    if(!mod||SceneCollecting()||!std::isfinite(radius)||radius<0||radius>10000)return false;
    if(radius==0)return SceneResidencySet(mod,nullptr,nullptr);
    if(radius<0.1f)return false;
    const auto found=g_residency.find(mod);
    if(found!=g_residency.end()&&found->second.camera&&found->second.radius==radius)return true;
    const float lo[3]={-radius,-radius,-radius},hi[3]={radius,radius,radius};
    if(!SceneResidencySet(mod,lo,hi))return false;
    auto &box=g_residency[mod];box.camera=true;box.applied=false;box.radius=radius;return true;
}
bool SceneResidencyState(MmlMod *mod,MmlSceneResidencyState *out){
    if(!out||out->size<sizeof(MmlSceneResidencyState))return false;
    MmlSceneResidencyState result{};result.size=sizeof result;result.scene_generation=g_residencyScene;result.owners=unsigned(g_residency.size());
    const Blocks blocks=CityBlocks();result.blocks=blocks.count;result.active=ActiveBlocks(blocks);
    const auto found=g_residency.find(mod);
    if(found!=g_residency.end()){
        result.requested=1;std::copy_n(found->second.lo,3,result.lo);std::copy_n(found->second.hi,3,result.hi);
        for(int i=0;i<blocks.count;i++)if(ResidencyTouches(blocks.begin+i*kBlockSize,found->second)){
            result.required++;result.available+=blocks.begin[i*kBlockSize+4]!=0;
        }
        result.ready=found->second.applied&&game::g_exe&&*reinterpret_cast<void **>(game::Exe().missionPtr)&&!g_residencyFailed&&result.available==result.required;
    }
    *out=result;return true;
}
void SceneResidencyModGone(MmlMod *mod){if(g_residency.erase(mod))ResidencyReconcileLater();}
void SceneResidencySceneChanged(){g_residency.clear();g_residencyFailed=false;++g_residencyScene;ResidencyReconcileLater();}

float RenderCameraEnvelope(const MmlViewCamera &camera) {
    // A sphere contains all far-frustum corners even when looking straight up or down.
    const float tx = std::max(std::abs(camera.tan_left), std::abs(camera.tan_right));
    const float ty = std::max(std::abs(camera.tan_up), std::abs(camera.tan_down));
    return camera.far_z * std::sqrt(1.0f + tx * tx + ty * ty);
}

float RenderNativeLodQuality() {
    if (g_wholeCity || g_customDistance || !game::g_ls3d || !game::Ls3d().rsLodQuality) return 0;
    const uintptr_t base = ModuleBase("LS3DF.dll");
    float quality = 0;
    if (base) MemRead(base + game::Ls3d().rsLodQuality, &quality, sizeof quality);
    return std::isfinite(quality) && quality > 0 ? quality : 0;
}

void RenderDistanceCamera(MmlViewCamera *c) {
    if (!c || (!g_customDistance && !g_wholeCity)) return;
    c->far_z = g_cityFar;
    g_streamRadius = RenderCameraEnvelope(*c);
}

void CityFollowsCamera() {
    static bool tried;
    if (g_cacheHooked || tried || !game::g_exe) return;
    tried = true;   // (once: a build without the city's streaming known, or a hook refused, says so in the log)
    std::string err;
    if (!HookCacheTick(&err)) Log(MML_LOG_WARN, "render", "the city streamed around a mod's camera: off (%s)", err.c_str());
}

void RenderBeforeReset() {
    TexturePrefetchReset();
    if (g_block) g_block->Release();
    g_block = nullptr;
    g_blockFor = nullptr;
}

bool RenderSourceLod(std::string *why) {
    if(g_lodHooked)return true;
    const uintptr_t ls=ModuleBase("LS3DF.dll");const auto &l=game::Ls3d();
    if(!ls||!l.getObjectLod){*why="no native object LOD provider";return false;}
    g_lodQuality=reinterpret_cast<const float *>(ls+l.rsLodQuality);
    if(!HookAdd(nullptr,ls+l.getObjectLod,reinterpret_cast<void *>(&hkGetLod),reinterpret_cast<void **>(&oGetLod),why))return false;
    g_lodHooked=true;return true;
}
void RenderSourceLodBegin(){g_sourceLods.clear();}
bool RenderSourceRadiance(std::string *why){return HookFog(why);}
void RenderSourceRadianceBegin(){
    g_sourceRadiance=true;
    // The collector saved the device AND native property cache before entering this scope.
    // Disable camera fog and its separate overlay passes; outgoing path atmosphere belongs to the consumer.
    oFog(0,0,0,0,0);
}
void RenderSourceRadianceEnd(){g_sourceRadiance=false;std::string ignored;SyncFogHooks(&ignored);}
void RenderSourceLodEnd(){
    // Reverse replay also handles proxy/delegated visuals queried more than once in this transaction.
    for(auto i=g_sourceLods.rbegin();i!=g_sourceLods.rend();++i){
        game::at<int>(i->visual,0x20C)=i->lod;
        auto &flags=game::at<uint32_t>(i->visual,0x1D8);flags=(flags&~0x2000000u)|i->changed;
    }
    g_sourceLods.clear();
}
bool RenderMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (method == "render.set") {
        json p = json::parse(paramsJson.empty() ? "null" : paramsJson, nullptr, false);
        if (!p.is_object()) p = json::object();
        void *d = Driver();
        if (!d) { *ok = false; *reply = "render.set: no LS3D driver (no game known, or not made yet)"; return true; }
        const int mode = p.value("distance_mode", p.contains("whole_city") ? (p["whole_city"].get<bool>() ? 2 : 0) : g_wholeCity ? 2 : g_customDistance ? 1 : 0);
        const float farZ = p.value("far", g_cityFar);
        const int fogMode = p.value("fog_mode", g_fogMode);
        const float fogStart = p.value("fog_start", g_fogStart), fogEnd = p.value("fog_end", g_fogEnd);
        if (mode < 0 || mode > 2 || !(farZ >= 100 && farZ <= 100000)) {
            *ok = false; *reply = "render.set: distance_mode 0 (game), 1 (custom), 2 (whole city); far 100..100000 metres"; return true;
        }
        if (fogMode == 3 || p.contains("fog_density") || p.contains("fog_height") || p.contains("fog_base") ||
            p.contains("fog_sun") || p.contains("fog_tint")) {
            *ok = false; *reply = "Atmosphere is SDK-owned: use scene_atmosphere / atmosphere.set; migrate old loader settings with tools/migrate_atmosphere.py"; return true;
        }
        if (fogMode < 0 || fogMode > 2 || !(fogStart >= 0 && fogEnd > fogStart && fogEnd <= 100000)) {
            *ok = false; *reply = "render.set: fog_mode 0 game, 1 off, 2 linear; 0 <= fog_start < fog_end <= 100000 metres"; return true;
        }
        if (p.contains("fog_mode") || p.contains("fog_start") || p.contains("fog_end")) {
            const int wasMode = g_fogMode;
            g_fogMode = fogMode;
            std::string err;
            if (!SyncFogHooks(&err)) { g_fogMode = wasMode; *ok = false; *reply = "render.set: fog: " + err; return true; }
            g_fogStart = fogStart;
            g_fogEnd = fogEnd;
        }
        if (p.contains("occlusion")) DrvSet(d, kRsOcclusion, p["occlusion"].get<bool>() ? 1 : 0);
        if (p.contains("lod_quality")) {
            const float q = p["lod_quality"].get<float>();
            if (!(q > 0.001f && q < 1000.0f)) { *ok = false; *reply = "render.set: lod_quality 0.001..1000 (1 the game's)"; return true; }
            DrvSet(d, kRsLodQuality, AsInt(q));
        }
        if (p.contains("batch_objects")) BatchSkip(p["batch_objects"].get<bool>());
        if (p.contains("batch")) {
            std::string err;
            if (!BatchSet(p["batch"].get<bool>(), &err)) { *ok = false; *reply = "render.set: batch: " + err; return true; }
        }
        if (p.contains("whole_city") || p.contains("distance_mode") || p.contains("far")) {
            const game::ExeBuild &e = game::Exe();
            const game::Ls3dBuild &l = game::Ls3d();
            if (!e.cacheTick || !l.getObjectLod) { *ok = false; *reply = "render.set: whole_city: the city's streaming is not known in this build"; return true; }
            std::string err;
            if (!HookCacheTick(&err)) { *ok = false; *reply = "render.set: whole_city: CacheTick not hooked (" + err + ")"; return true; }
            if (!g_lodHooked) {
                const uintptr_t ls = ModuleBase("LS3DF.dll");
                g_lodQuality = reinterpret_cast<const float *>(ls + l.rsLodQuality);
                if (!HookAdd(nullptr, ls + l.getObjectLod, reinterpret_cast<void *>(&hkGetLod), reinterpret_cast<void **>(&oGetLod), &err)) {
                    *ok = false; *reply = "render.set: whole_city: GetObjectLOD not hooked (" + err + ")"; return true;
                }
                g_lodHooked = true;
            }
            if (mode == 1 && !g_streamHooked) {
                if ((!oInRange&&!HookAdd(nullptr, e.cacheInRange, reinterpret_cast<void *>(&hkInRange), reinterpret_cast<void **>(&oInRange), &err)) ||
                    (!oDeactivate&&!HookAdd(nullptr, e.cacheDeactivate, reinterpret_cast<void *>(&hkDeactivate), reinterpret_cast<void **>(&oDeactivate), &err))) {
                    *ok = false; *reply = "render.set: native distance streaming: " + err; return true;
                }
                g_streamHooked = true;
            }
            const bool on = mode == 2;
            if (p.contains("far")) {
                if (g_wholeCity || g_customDistance) HoldFar(false);
                g_cityFar = farZ;
            }
            if (on && !g_wholeCity) g_occlusionBefore = DrvGet(d, kRsOcclusion);   // (the occluders' state given back after)
            // Preserve legacy benchmark behavior, while the saved distance control is independent of occluders.
            if (p.contains("whole_city") && !p.contains("distance_mode") && on != g_wholeCity && !p.contains("occlusion"))
                DrvSet(d, kRsOcclusion, on ? 0 : g_occlusionBefore);
            g_wholeCity = on;
            g_customDistance = mode == 1;
            HoldFar(mode != 0);
            g_streamRadius = g_cityFar * 2.0f;   // safe until the first main-camera frustum is available
            if (const Blocks b = CityBlocks(); b.count) game::at<int>(reinterpret_cast<void *>(e.cityCache), 0x28) = 100;
            if (on) ActivateAll();
            HLOG("render: distance mode %d, far %.0f m, occluders %s", mode, g_cityFar, DrvGet(d, kRsOcclusion) ? "on" : "off");
        }
        *reply = json({{"occlusion", DrvGet(d, kRsOcclusion) != 0}, {"lod_quality", AsFloat(DrvGet(d, kRsLodQuality))},
                       {"city", CityJson()}, {"fog", FogJson()}, {"batch", json::parse(BatchStateJson())}})
                     .dump(-1, ' ', false, json::error_handler_t::replace);
        *ok = true;
        return true;
    }
    if (method == "render.batch_probe") {
        json p = json::parse(paramsJson.empty() ? "null" : paramsJson, nullptr, false);
        float at[3] = {0, 0, 0};
        if (p.is_object() && p.contains("at")) for (int i = 0; i < 3; i++) at[i] = p["at"][i].get<float>();
        *reply = BatchProbeJson(at, p.is_object() ? p.value("radius", 30.0f) : 30.0f);
        *ok = true;
        return true;
    }
    if (method != "render.state") return false;
    void *dev = Device8();
    json out = {{"hooked", g_hooked}, {"renders", g_renders}, {"world_renders", g_worldRenders}, {"stage1", g_stage1},
                {"wireframe", {{"owners", g_wireframeOwners.size()}, {"ready", g_wireframeReady},
                               {"draws", g_wireframeDraws}}},
                {"presents", g_presents}, {"last_scene_world", g_lastWorld}};
    char b[32];
    snprintf(b, sizeof b, "0x%08X", static_cast<unsigned>(reinterpret_cast<uintptr_t>(g_lastScene)));
    out["last_scene"] = b;
    int rect[4];
    if (g_lastScene && MemRead(reinterpret_cast<uintptr_t>(g_lastScene)+0x23C,rect,sizeof rect)) {
        out["scene_viewport"] = {rect[0],rect[1],rect[2],rect[3]};
        uintptr_t camera = 0; float aspect = 0;
        if (MemRead(reinterpret_cast<uintptr_t>(g_lastScene)+0x17C,&camera,sizeof camera) && camera &&
            MemRead(camera+0x158,&aspect,sizeof aspect)) out["scene_aspect"] = aspect;
    }
    snprintf(b, sizeof b, "0x%08X", static_cast<unsigned>(reinterpret_cast<uintptr_t>(dev)));
    out["device8"] = dev ? json(b) : json(nullptr);
    out["direct3d9"] = Device9(dev) != nullptr;
    MmlRenderCamera c{};
    c.size = sizeof c;
    if (RenderCamera(&c))
        out["camera"] = {{"eye", {c.eye.x, c.eye.y, c.eye.z}}, {"fwd", {c.fwd.x, c.fwd.y, c.fwd.z}},
                         {"fov_y_deg", c.fov_y * 57.29578f}, {"near", c.near_z}, {"far", c.far_z},
                         {"viewport", {c.width, c.height}}};
    if (void *d = Driver()) out["ls3d"] = {{"occlusion", DrvGet(d, kRsOcclusion) != 0}, {"lod_quality", AsFloat(DrvGet(d, kRsLodQuality))}};
    if (game::g_exe && game::Exe().cityCache) out["city"] = CityJson();
    out["fog"] = FogJson();
    out["batch"] = json::parse(BatchStateJson());
    if (!g_hooked) out["note"] = "no game known: nothing is drawn here";
    *reply = out.dump(-1, ' ', false, json::error_handler_t::replace);
    *ok = true;
    return true;
}

} // namespace host
