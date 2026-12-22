// Screenshots of the game's own frame: the back buffer, copied when the frame is complete (in the device's Present,
// before the frame is shown), written raw to <game>\mml\shots\<n>.bgra; the MCP server makes the PNG.
//
// The device is the IDirect3DDevice8 LS3D renders with (game_build.h `d3dDevice`). With a wrapper that runs the game
// on Direct3D 9 (dxwrapper's d3d8to9, as in the lab), the device answers QueryInterface(IDirect3DDevice9): the back
// buffer is then resolved (it may be multisampled) with StretchRect into a plain render target and read back
// (mafia-ragdoll's `gfx grab` does the same). On plain Direct3D 8, CopyRects into an image surface (a multisampled
// back buffer cannot be read there). Present is hooked at the first request (the function the device's vtable
// points at) and stays hooked; it costs nothing while no shot is asked for.
//
// The file: a 16-byte header {u32 magic 'MMLS', u32 width, u32 height, u32 0}, then width*height BGRA pixels, top
// row first (alpha 255).
//
// Bridge methods (game thread): screenshot (asks for the next frame presented; returns the shot's id),
// screenshot.when {actor, at, normal} (the frame presented when the actor crosses a plane: its id; a repeatable test
// takes its shot at one place of a drive, not at whatever moment a call arrives), screenshot.state {id} (done, ok or
// the error, the file, the size; a crossing's actor place and its distance past the plane).
#include "host.h"
#include <d3d9.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <wrl/client.h>
#include "json.hpp"
#ifdef MML_ENGINE_PORT
#include "mml/game/mathx.h"
#else
#include "mml/game/game_build.h"
#include "mml/game/game.h"
#endif

using json = nlohmann::json;

namespace host {
namespace {

// Direct3D 8 by its vtables (no headers): the slots used here.
enum { kDevPresent = 15, kDevGetBackBuffer = 16, kDevCreateImageSurface = 27, kDevCopyRects = 28 };
enum { kUnkRelease = 2, kSurfGetDesc = 8, kSurfLockRect = 9, kSurfUnlockRect = 10 };
struct SurfaceDesc { uint32_t format, type, usage, pool, size, multiSample, width, height; };   // D3DSURFACE_DESC (8)
struct LockedRect { int pitch; void *bits; };
enum { kFmtA8R8G8B8 = 21, kFmtX8R8G8B8 = 22, kFmtR5G6B5 = 23, kFmtX1R5G5B5 = 24, kFmtA1R5G5B5 = 25 };

template <class F> F Slot(void *obj, int i) { return reinterpret_cast<F>((*reinterpret_cast<void ***>(obj))[i]); }
ULONG Release(void *o) { return Slot<ULONG(__stdcall *)(void *)>(o, kUnkRelease)(o); }

#ifndef MML_ENGINE_PORT
using PresentFn = HRESULT(__stdcall *)(void *dev, const RECT *src, const RECT *dst, HWND wnd, const void *dirty);
PresentFn g_present;
std::atomic<bool> g_hooked;
#endif
std::mutex g_mx;
int g_nextId = 1, g_wantId = 0;   // the shot asked for (0: none)
struct Result {
    int id;
    bool ok;
    std::string path, error;
    int width, height;
    bool crossing;
    float pos[3], past;
    bool haveCamera = false;
    MmlRenderCamera camera{};
};
std::vector<Result> g_results;    // the last few

// screenshot.when: the shot taken in the Present of the frame in which the actor's world place passes the plane (at,
// normal) from the side it was on when armed; given up after `until`
struct Crossing {
    int id = 0;
    void *actor = nullptr;
    float at[3], normal[3];
    int side = 0;                 // the side it was on (0: not seen yet)
    ULONGLONG until = 0;
} g_cross;

std::string WriteShot(int id, uint32_t w, uint32_t h, const uint8_t *bits, int pitch) {
    std::string dir = MmlDir() + "shots\\";
    MakeDir(dir);
    std::string path = dir + std::to_string(id) + ".bgra";
    FILE *f = FileOpen(path, "wb");
    if (!f) return "cannot write " + path;
    uint32_t head[4] = {0x534C4D4D, w, h, 0};
    fwrite(head, 4, 4, f);
    std::vector<uint32_t> row(w);
    for (uint32_t y = 0; y < h; y++) {
        const uint32_t *src = reinterpret_cast<const uint32_t *>(bits + static_cast<size_t>(pitch) * y);
        for (uint32_t x = 0; x < w; x++) row[x] = src[x] | 0xFF000000u;
        fwrite(row.data(), 4, w, f);
    }
    fclose(f);
    return "";
}

// IID_IDirect3DDevice9 {D0223B96-BF7A-43FD-92BD-A43B0D82B9EB}
const GUID kIidDevice9 = {0xD0223B96, 0xBF7A, 0x43FD, {0x92, 0xBD, 0xA4, 0x3B, 0x0D, 0x82, 0xB9, 0xEB}};

// Video capture uses an event after the resolve and stages only completed copies. COM calls stay on the
// render thread. The worker owns only CPU pixels and writes files independently of the renderer.
using Microsoft::WRL::ComPtr;
struct StreamFrame {
    Result result{};
    uint64_t simulationMs{};
    double wallSeconds{};
};
struct StreamSlot {
    ComPtr<IDirect3DSurface9> target, staging;
    ComPtr<IDirect3DQuery9> event;
    StreamFrame frame;
};
struct StreamWrite {
    StreamFrame frame;
    std::unique_ptr<uint32_t[]> pixels;
};
std::array<StreamSlot, 3> g_streamSlots;
ComPtr<IDirect3DDevice9> g_streamDevice;
std::mutex g_streamMutex;
std::vector<StreamFrame> g_streamReady;
unsigned g_streamOutstanding, g_streamDropped;
constexpr unsigned kStreamCapacity = 32;
bool g_streamActive, g_streamSimulation;
uint64_t g_streamNext, g_streamInterval;
double g_streamCounterHz;
std::string g_streamError;

void ReleaseStreamSlots() {
    for (auto &slot : g_streamSlots) slot = {};
    g_streamDevice.Reset();
}

void CALLBACK WriteStreamFrame(PTP_CALLBACK_INSTANCE, void *context) {
    std::unique_ptr<StreamWrite> work(static_cast<StreamWrite *>(context));
    auto &r = work->frame.result;
    size_t pixels = static_cast<size_t>(r.width) * r.height;
    for (size_t i = 0; i < pixels; ++i) work->pixels[i] |= 0xff000000u;
    FILE *file = FileOpen(r.path, "wb");
    if (file) {
        const uint32_t header[4] = {0x534C4D4D, static_cast<uint32_t>(r.width), static_cast<uint32_t>(r.height), 0};
        bool written = fwrite(header, sizeof header, 1, file) == 1 &&
                       fwrite(work->pixels.get(), sizeof(uint32_t), pixels, file) == pixels;
        r.ok = fclose(file) == 0 && written;
    }
    if (!r.ok) r.error = "cannot write capture frame";
    std::lock_guard<std::mutex> guard(g_streamMutex);
    g_streamReady.push_back(std::move(work->frame));
    --g_streamOutstanding;
}

bool ReadStreamSlot(StreamSlot &slot) {
    auto work = std::make_unique<StreamWrite>();
    auto &r = slot.frame.result;
    work->pixels = std::make_unique_for_overwrite<uint32_t[]>(static_cast<size_t>(r.width) * r.height);
    if (FAILED(g_streamDevice->GetRenderTargetData(slot.target.Get(), slot.staging.Get()))) return false;
    D3DLOCKED_RECT lr{};
    if (FAILED(slot.staging->LockRect(&lr, nullptr, D3DLOCK_READONLY))) return false;
    size_t rowBytes = r.width * sizeof(uint32_t);
    for (int y = 0; y < r.height; ++y)
        memcpy(work->pixels.get() + static_cast<size_t>(y) * r.width,
               static_cast<const char *>(lr.pBits) + static_cast<ptrdiff_t>(y) * lr.Pitch, rowBytes);
    slot.staging->UnlockRect();
    work->frame = std::exchange(slot.frame, {});
    {
        std::lock_guard<std::mutex> guard(g_streamMutex);
        ++g_streamOutstanding;
    }
    // The callback can begin before submission returns, so transfer ownership first.
    auto *context = work.release();
    if (TrySubmitThreadpoolCallback(WriteStreamFrame, context, nullptr)) return true;
    delete context;
    std::lock_guard<std::mutex> guard(g_streamMutex);
    --g_streamOutstanding;
    return false;
}

bool QueryDevice9(void *device, IDirect3DDevice9 **out) {
#ifdef MML_ENGINE_PORT
    // DXVK's D3D8 wrapper owns the underlying D3D9 device. Its QueryInterface
    // need not expose it. The adapter supplies the exact pair at device attach.
    if (!device || device != RenderDevice(8)) return false;
    *out = static_cast<IDirect3DDevice9 *>(RenderDevice(9));
    if (*out) (*out)->AddRef();
    return *out != nullptr;
#else
    return SUCCEEDED(static_cast<IUnknown *>(device)->QueryInterface(kIidDevice9, reinterpret_cast<void **>(out))) && *out;
#endif
}
bool StreamPresent(void *device) {
    StreamSlot *vacant = nullptr;
    bool pending = false;
    for (auto &slot : g_streamSlots) {
        if (slot.frame.result.id) {
            HRESULT state = slot.event->GetData(nullptr, 0, 0);
            if (FAILED(state) || (state == S_OK && !ReadStreamSlot(slot))) return false;
        }
        if (slot.frame.result.id) pending = true;
        else if (!vacant) vacant = &slot;
    }
    if (!g_streamActive) {
        if (!pending) ReleaseStreamSlots();
        return true;
    }
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    double wall = counter.QuadPart / g_streamCounterHz;
    uint64_t simulated = GameMissionMilliseconds();
    uint64_t stamp = g_streamSimulation ? simulated : static_cast<uint64_t>(wall * 1000.);
    if (stamp < g_streamNext) return true;
    g_streamNext = stamp + g_streamInterval;
    {
        std::lock_guard<std::mutex> guard(g_streamMutex);
        if (!vacant || g_streamReady.size() + g_streamOutstanding >= kStreamCapacity) {
            ++g_streamDropped;
            return true;
        }
    }
    if (!g_streamDevice && !QueryDevice9(device, g_streamDevice.GetAddressOf())) return false;
    ComPtr<IDirect3DSurface9> back;
    D3DSURFACE_DESC desc{};
    if (FAILED(g_streamDevice->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, back.GetAddressOf())) ||
        FAILED(back->GetDesc(&desc))) return false;
    if (!vacant->target && (FAILED(g_streamDevice->CreateRenderTarget(desc.Width, desc.Height, D3DFMT_X8R8G8B8,
            D3DMULTISAMPLE_NONE, 0, FALSE, vacant->target.GetAddressOf(), nullptr)) ||
        FAILED(g_streamDevice->CreateOffscreenPlainSurface(desc.Width, desc.Height, D3DFMT_X8R8G8B8,
            D3DPOOL_SYSTEMMEM, vacant->staging.GetAddressOf(), nullptr)) ||
        FAILED(g_streamDevice->CreateQuery(D3DQUERYTYPE_EVENT, vacant->event.GetAddressOf())))) return false;
    if (FAILED(g_streamDevice->StretchRect(back.Get(), nullptr, vacant->target.Get(), nullptr, D3DTEXF_NONE)) ||
        FAILED(vacant->event->Issue(D3DISSUE_END))) return false;
    auto &frame = vacant->frame;
    frame.simulationMs = simulated;
    frame.wallSeconds = wall;
    frame.result.id = g_nextId++;
    frame.result.path = MmlDir() + "shots\\" + std::to_string(frame.result.id) + ".bgra";
    frame.result.width = desc.Width;
    frame.result.height = desc.Height;
    frame.result.haveCamera = RenderFrameCamera(&frame.result.camera);
    return true;
}

json ShotJson(const Result &r) {
    json j{{"id", r.id}, {"done", true}, {"ok", r.ok}, {"path", r.path}, {"error", r.error},
           {"width", r.width}, {"height", r.height}};
    if (r.crossing) j["crossing"] = {{"pos", {r.pos[0], r.pos[1], r.pos[2]}}, {"past", r.past}};
    if (r.ok && r.haveCamera) {
        const auto &camera = r.camera;
        auto xyz = [](const MmlVec3 &v) { return json{v.x, v.y, v.z}; };
        j["camera"] = {{"eye", xyz(camera.eye)}, {"right", xyz(camera.right)}, {"up", xyz(camera.up)},
                       {"forward", xyz(camera.fwd)}, {"near", camera.near_z},
                       {"projection_xy", {camera.proj[0], camera.proj[5], camera.proj[8], camera.proj[9]}}};
    }
    return j;
}

// Through Direct3D 9 under a wrapper; false: the device is not Direct3D 9 underneath.
bool Capture9(void *dev8, int id, int *w, int *h, std::string *err) {
    IDirect3DDevice9 *d9 = nullptr;
    if (!QueryDevice9(dev8, &d9)) return false;
    IDirect3DSurface9 *bb = nullptr, *rt = nullptr, *sys = nullptr;
    D3DSURFACE_DESC d{};
    HRESULT hr = d9->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    if (SUCCEEDED(hr)) {
        bb->GetDesc(&d);
        *w = static_cast<int>(d.Width);
        *h = static_cast<int>(d.Height);
        hr = d9->CreateRenderTarget(d.Width, d.Height, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr);
    }
    if (SUCCEEDED(hr)) hr = d9->StretchRect(bb, nullptr, rt, nullptr, D3DTEXF_NONE);
    if (SUCCEEDED(hr)) hr = d9->CreateOffscreenPlainSurface(d.Width, d.Height, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr);
    if (SUCCEEDED(hr)) hr = d9->GetRenderTargetData(rt, sys);
    D3DLOCKED_RECT lr{};
    if (SUCCEEDED(hr)) hr = sys->LockRect(&lr, nullptr, D3DLOCK_READONLY);
    if (SUCCEEDED(hr)) {
        *err = WriteShot(id, d.Width, d.Height, static_cast<const uint8_t *>(lr.pBits), lr.Pitch);
        sys->UnlockRect();
    } else {
        char b[128];
        snprintf(b, sizeof b, "Direct3D 9 copy failed (0x%08X; back buffer format %d, multisample %d)", static_cast<unsigned>(hr),
                 static_cast<int>(d.Format), static_cast<int>(d.MultiSampleType));
        *err = b;
    }
    if (sys) sys->Release();
    if (rt) rt->Release();
    if (bb) bb->Release();
    d9->Release();
    return true;
}

// Plain Direct3D 8 with a multisampled back buffer: nothing can read that buffer, so the front buffer is taken
// (GetFrontBuffer: what the screen shows, desktop-sized in a window) and the game window's client area cut out of
// it. It is the frame shown before this one, and only what is visible on the screen: a window over the game's is in
// the picture.
enum { kDevGetCreationParameters = 9, kDevGetDisplayMode = 8, kDevGetFrontBuffer = 30 };
std::string CaptureFront(void *dev, int id, int *w, int *h) {
    struct DisplayMode { UINT width, height, refresh; uint32_t format; } mode{};
    struct CreationParams { UINT adapter; int type; HWND focus; DWORD flags; } cp{};
    if (FAILED(Slot<HRESULT(__stdcall *)(void *, DisplayMode *)>(dev, kDevGetDisplayMode)(dev, &mode)) || !mode.width)
        return "GetDisplayMode failed";
    Slot<HRESULT(__stdcall *)(void *, CreationParams *)>(dev, kDevGetCreationParameters)(dev, &cp);
    // The front buffer is the screen: only taken while the game's window is the one in front, else it would hold
    // whatever else the owner has open over it (seen once: a chat window instead of the game).
    HWND fg = GetForegroundWindow();
    if (!cp.focus || !fg || GetAncestor(fg, GA_ROOT) != GetAncestor(cp.focus, GA_ROOT) || IsIconic(cp.focus))
        return "the game's window is not in front: on plain Direct3D 8 with a multisampled back buffer the loader can only "
               "copy the screen, and the screen shows other windows now (bring the game to the front, or turn its "
               "antialiasing off, or run it through a Direct3D 9 wrapper)";
    void *img = nullptr;
    if (FAILED(Slot<HRESULT(__stdcall *)(void *, UINT, UINT, uint32_t, void **)>(dev, kDevCreateImageSurface)(dev, mode.width, mode.height, kFmtA8R8G8B8, &img)) || !img)
        return "CreateImageSurface for the front buffer failed";
    std::string err;
    if (FAILED(Slot<HRESULT(__stdcall *)(void *, void *)>(dev, kDevGetFrontBuffer)(dev, img))) {
        err = "GetFrontBuffer failed";
    } else {
        RECT r{0, 0, static_cast<LONG>(mode.width), static_cast<LONG>(mode.height)};
        if (cp.focus && GetClientRect(cp.focus, &r)) {   // windowed: the client area on the screen
            POINT tl{r.left, r.top}, br{r.right, r.bottom};
            ClientToScreen(cp.focus, &tl);
            ClientToScreen(cp.focus, &br);
            r = {std::max<LONG>(tl.x, 0), std::max<LONG>(tl.y, 0), std::min<LONG>(br.x, static_cast<LONG>(mode.width)), std::min<LONG>(br.y, static_cast<LONG>(mode.height))};
        }
        LockedRect lr{};
        if (r.right <= r.left || r.bottom <= r.top) err = "the game's window is not on the screen";
        else if (FAILED(Slot<HRESULT(__stdcall *)(void *, LockedRect *, const RECT *, DWORD)>(img, kSurfLockRect)(img, &lr, nullptr, 0x10)))
            err = "LockRect failed";
        else {
            *w = r.right - r.left;
            *h = r.bottom - r.top;
            std::vector<uint32_t> px(static_cast<size_t>(*w) * *h);
            for (int y = 0; y < *h; y++) {
                const uint32_t *row = reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(lr.bits) + static_cast<size_t>(lr.pitch) * (r.top + y));
                for (int x = 0; x < *w; x++) px[static_cast<size_t>(y) * *w + x] = row[r.left + x] | 0xFF000000u;
            }
            Slot<HRESULT(__stdcall *)(void *)>(img, kSurfUnlockRect)(img);
            err = WriteShot(id, static_cast<uint32_t>(*w), static_cast<uint32_t>(*h), reinterpret_cast<const uint8_t *>(px.data()), *w * 4);
        }
    }
    Release(img);
    return err;
}

std::string Capture(void *dev, int id, int *w, int *h) {
    std::string err9;
    if (Capture9(dev, id, w, h, &err9)) return err9;
    void *bb = nullptr, *img = nullptr;
    std::string err;
    if (FAILED(Slot<HRESULT(__stdcall *)(void *, UINT, int, void **)>(dev, kDevGetBackBuffer)(dev, 0, 0, &bb)) || !bb)
        return "GetBackBuffer failed";
    SurfaceDesc d{};
    Slot<HRESULT(__stdcall *)(void *, SurfaceDesc *)>(bb, kSurfGetDesc)(bb, &d);
    *w = static_cast<int>(d.width);
    *h = static_cast<int>(d.height);
    if (d.multiSample) {
        Release(bb);
        return CaptureFront(dev, id, w, h);
    } else if (FAILED(Slot<HRESULT(__stdcall *)(void *, UINT, UINT, uint32_t, void **)>(dev, kDevCreateImageSurface)(dev, d.width, d.height, d.format, &img)) || !img)
        err = "CreateImageSurface failed (format " + std::to_string(d.format) + ")";
    else if (FAILED(Slot<HRESULT(__stdcall *)(void *, void *, const RECT *, UINT, void *, const POINT *)>(dev, kDevCopyRects)(dev, bb, nullptr, 0, img, nullptr)))
        err = "CopyRects failed";
    else {
        LockedRect lr{};
        if (FAILED(Slot<HRESULT(__stdcall *)(void *, LockedRect *, const RECT *, DWORD)>(img, kSurfLockRect)(img, &lr, nullptr, 0x10 /* READONLY */)))
            err = "LockRect failed";
        else {
            std::vector<uint32_t> px(static_cast<size_t>(d.width) * d.height);
            for (uint32_t y = 0; y < d.height; y++) {
                const uint8_t *row = static_cast<const uint8_t *>(lr.bits) + static_cast<size_t>(lr.pitch) * y;
                uint32_t *out = px.data() + static_cast<size_t>(y) * d.width;
                for (uint32_t x = 0; x < d.width; x++) {
                    uint32_t c;
                    if (d.format == kFmtA8R8G8B8 || d.format == kFmtX8R8G8B8) c = reinterpret_cast<const uint32_t *>(row)[x];
                    else {
                        uint16_t s = reinterpret_cast<const uint16_t *>(row)[x];
                        if (d.format == kFmtR5G6B5) c = ((s >> 11) * 255 / 31) << 16 | (((s >> 5) & 63) * 255 / 63) << 8 | (s & 31) * 255 / 31;
                        else c = (((s >> 10) & 31) * 255 / 31) << 16 | (((s >> 5) & 31) * 255 / 31) << 8 | (s & 31) * 255 / 31;
                    }
                    out[x] = c | 0xFF000000u;
                }
            }
            Slot<HRESULT(__stdcall *)(void *)>(img, kSurfUnlockRect)(img);
            if (d.format != kFmtA8R8G8B8 && d.format != kFmtX8R8G8B8 && d.format != kFmtR5G6B5 && d.format != kFmtX1R5G5B5 && d.format != kFmtA1R5G5B5)
                err = "back buffer format " + std::to_string(d.format) + " not read";
            else
                err = WriteShot(id, d.width, d.height, reinterpret_cast<const uint8_t *>(px.data()), static_cast<int>(d.width * 4));
        }
    }
    if (img) Release(img);
    Release(bb);
    return err;
}

void CaptureTo(void *dev, int id, int *w, int *h, std::string *err) { *err = Capture(dev, id, w, h); }

DWORD SafeCapture(void *dev, int id, int *w, int *h, std::string *err) {
    __try { CaptureTo(dev, id, w, h, err); return 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); }
}

#ifdef MML_ENGINE_PORT
DWORD SafePlace(void *actor, V3 *out) {
    MmlVec3 p{};
    if (!ActorWorldPosition(actor, &p)) return ERROR_NOT_FOUND;
    *out = {p.x, p.y, p.z};
    return 0;
}
#else
void ReadPlace(void *actor, V3 *out) { *out = game::ActorWorldPos(actor); }
DWORD SafePlace(void *actor, V3 *out) {
    __try { ReadPlace(actor, out); return 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); }
}

#endif
void CapturePresent(void *dev) {
    int id = 0;
    bool crossing = false;
    V3 place{};
    float past = 0;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        id = g_wantId;
        g_wantId = 0;
        if (g_cross.id && !id) {   // (the crossing's plane, each frame)
            const Crossing &c = g_cross;
            std::string err;
            if (GetTickCount64() > c.until) err = "the actor did not cross the plane in time";
            else if (DWORD ex = SafePlace(c.actor, &place)) err = "the actor could not be read (exception " + std::to_string(ex) + ")";
            if (!err.empty()) {
                g_results.push_back({c.id, false, "", err, 0, 0, false, {}, 0});
                if (g_results.size() > 16) g_results.erase(g_results.begin());
                g_cross = Crossing{};
            } else {
                past = (place.x - c.at[0]) * c.normal[0] + (place.y - c.at[1]) * c.normal[1] + (place.z - c.at[2]) * c.normal[2];
                int side = past >= 0 ? 1 : -1;
                if (!g_cross.side) g_cross.side = side;
                else if (side != g_cross.side) {
                    id = g_cross.id, crossing = true;
                    g_cross = Crossing{};
                }
            }
        }
    }
    if (id) {
        int w = 0, h = 0;
        std::string err;
        MmlRenderCamera camera{};
        bool haveCamera = RenderFrameCamera(&camera);
        if (DWORD ex = SafeCapture(dev, id, &w, &h, &err)) err = "a fault while copying the frame (exception " + std::to_string(ex) + ")";
        std::lock_guard<std::mutex> lk(g_mx);
        g_results.push_back({id, err.empty(), MmlDir() + "shots\\" + std::to_string(id) + ".bgra", err, w, h,
                             crossing, {place.x, place.y, place.z}, past, haveCamera, camera});
        if (g_results.size() > 16) g_results.erase(g_results.begin());
    }
    if ((g_streamActive || g_streamDevice) && !StreamPresent(dev)) {
        g_streamActive = false;
        g_streamError = "Direct3D 9 stream capture failed";
        ReleaseStreamSlots();
    }
}
#ifndef MML_ENGINE_PORT
HRESULT __stdcall PresentHook(void *dev, const RECT *src, const RECT *dst, HWND wnd, const void *dirty) {
    if (!WindowRenderReady()) return D3D_OK;
    RenderPresent(dev);
    GammaPresent(dev);
    CapturePresent(dev);
    ProfPresentBegin();   // (the frame's record: its end, the time Present blocks)
    if (!dst && !wnd) {   // (a full screen made a borderless window: the picture at its proportions, the bars black)
        dst = FullscreenDest();
        FullscreenPresent();
    }
    HRESULT hr = GfxShow(dev, [&] { return g_present(dev, src, dst, wnd, dirty); });   // (a mod's pictures before it: gfx_show)
    ProfPresentEnd(hr);
    return hr;
}

bool EnsureHooked(std::string *err) {
    if (g_hooked) return true;
    if (!game::g_ls3d || !game::Ls3d().d3dDevice) { *err = "the device is not known for this build"; return false; }
    void *dev = nullptr;
    MemRead(ModuleBase("LS3DF.dll") + game::Ls3d().d3dDevice, &dev, 4);
    if (!dev) { *err = "no Direct3D device yet"; return false; }
    void *present = nullptr;
    if (!MemRead(reinterpret_cast<uintptr_t>(*reinterpret_cast<void ***>(dev) + kDevPresent), &present, 4) || !present) {
        *err = "cannot read the device's vtable";
        return false;
    }
    if (!HookAdd(nullptr, reinterpret_cast<uintptr_t>(present), reinterpret_cast<void *>(&PresentHook), reinterpret_cast<void **>(&g_present), err))
        return false;
    HLOG("screenshot: Present hooked at %s", DescribeAddress(reinterpret_cast<uintptr_t>(present)).c_str());
    g_hooked = true;
    return true;
}
#else
bool EnsureHooked(std::string *err) {
    if (RenderDevice(8)) return true;
    *err = "no Direct3D device yet";
    return false;
}
#endif

} // namespace
#ifdef MML_ENGINE_PORT
void EngineScreenshotPresent(void *dev) { CapturePresent(dev); }
#endif

void ScreenshotBeforeReset() {
    if (g_streamActive || g_streamDevice) {
        g_streamActive = false;
        g_streamError = "device reset interrupted stream capture";
        ReleaseStreamSlots();
    }
}

bool ScreenshotHookPresent(std::string *err) {
    std::string e;
    return EnsureHooked(err ? err : &e);
}

// Game thread (the bridge's jobs run there): hooking is done on the thread that renders.
bool ScreenshotMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (method != "screenshot" && method != "screenshot.state" && method != "screenshot.when" &&
        method != "screenshot.stream") return false;
    *ok = false;
    if (method == "screenshot") {
        std::string err;
        if (!EnsureHooked(&err)) { *reply = "screenshot: " + err; return true; }
        std::lock_guard<std::mutex> lk(g_mx);
        if (!g_wantId) g_wantId = g_nextId++;   // one asked for and not taken yet: the same frame answers both
        *reply = json{{"id", g_wantId}}.dump(-1, ' ', false, json::error_handler_t::replace);
        *ok = true;
        return true;
    }
    json p;
    try { p = json::parse(paramsJson.empty() || paramsJson == "null" ? "{}" : paramsJson); } catch (...) {}
    if (method == "screenshot.stream") {
        auto action = p.is_object() ? p.value("action", "poll") : "";
        if (action == "start") {
            std::string err;
            int interval = p.value("interval_ms", 32);
            if (interval < 16 || interval > 1000) { *reply = "interval_ms: 16..1000"; return true; }
            if (!EnsureHooked(&err)) { *reply = err; return true; }
#ifdef MML_ENGINE_PORT
            if (!RenderDevice(9)) { *reply = "stream capture requires Direct3D 9"; return true; }
#endif
            std::lock_guard<std::mutex> guard(g_streamMutex);
            if (g_streamActive || g_streamDevice || g_streamOutstanding || !g_streamReady.empty()) {
                *reply = "the previous stream must stop and drain first";
                return true;
            }
            LARGE_INTEGER frequency{};
            QueryPerformanceFrequency(&frequency);
            g_streamCounterHz = static_cast<double>(frequency.QuadPart);
            MakeDir(MmlDir() + "shots\\");
            g_streamActive = true;
            g_streamSimulation = p.value("simulation", false);
            g_streamInterval = interval;
            g_streamNext = g_streamDropped = 0;
            g_streamError.clear();
        } else if (action == "stop") {
            g_streamActive = false;
        } else if (action != "poll") {
            *reply = "action must be start, poll, or stop";
            return true;
        }
        std::vector<StreamFrame> ready;
        bool busy = g_streamActive || g_streamDevice;
        {
            std::lock_guard<std::mutex> guard(g_streamMutex);
            busy = busy || g_streamOutstanding;
            ready.swap(g_streamReady);
        }
        json frames = json::array();
        for (const auto &frame : ready) {
            auto row = ShotJson(frame.result);
            row["wall_s"] = frame.wallSeconds;
            row["simulation_ms"] = frame.simulationMs;
            frames.push_back(std::move(row));
        }
        *reply = json{{"busy", busy}, {"dropped", g_streamDropped}, {"error", g_streamError},
                      {"frames", std::move(frames)}}.dump(-1, ' ', false, json::error_handler_t::replace);
        *ok = true;
        return true;
    }
    if (method == "screenshot.when") {
        std::string err;
        void *actor = nullptr;
        auto v3 = [&](const char *k, float *o) {
            if (!p.is_object() || !p.contains(k) || !p[k].is_array() || p[k].size() != 3) return false;
            for (int i = 0; i < 3; i++) o[i] = p[k][i].is_number() ? p[k][i].get<float>() : 0;
            return true;
        };
        Crossing c;
        if (!EnsureHooked(&err)) { *reply = "screenshot.when: " + err; return true; }
        if (!p.is_object() || !p.contains("actor") || !p["actor"].is_string() || !ParseActor(p["actor"].get<std::string>(), &actor, &err) || !actor) {
            *reply = "screenshot.when: actor: " + (err.empty() ? std::string("an actor (\"player\", \"car\", an address)") : err);
            return true;
        }
        if (!v3("at", c.at) || !v3("normal", c.normal)) { *reply = "screenshot.when: at and normal: [x, y, z] each"; return true; }
        c.actor = actor;
        c.until = GetTickCount64() + static_cast<ULONGLONG>(p.value("timeout_ms", 20000));
        std::lock_guard<std::mutex> lk(g_mx);
        c.id = g_nextId++;
        g_cross = c;   // (one crossing at a time: a new one replaces it)
        *reply = json{{"id", c.id}}.dump(-1, ' ', false, json::error_handler_t::replace);
        *ok = true;
        return true;
    }
    int id = p.is_object() ? p.value("id", 0) : 0;
    std::lock_guard<std::mutex> lk(g_mx);
    for (const Result &r : g_results)
        if (r.id == id) {
            *reply = ShotJson(r).dump(-1, ' ', false, json::error_handler_t::replace);
            *ok = true;
            return true;
        }
    *reply = json{{"id", id}, {"done", false}}.dump(-1, ' ', false, json::error_handler_t::replace);
    *ok = true;
    return true;
}

} // namespace host
