// Controlled DXVK image reclamation and full GPU readback, standalone or via an SDK probe.
#include "json.hpp"
#include <windows.h>
#include <d3d9.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>
#ifdef MML_TRIAL_MOD
#include "mml/mml.h"
#endif

MIDL_INTERFACE("b70b91fc-1b8c-4980-9da2-b184fcb5205b")
IMmlD3D9TextureTrial : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE ReleaseImage() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetImageState(UINT64 *imageBytes, UINT64 *usedBytes, BOOL *needsRestore) = 0;
    virtual HRESULT STDMETHODCALLTYPE ScheduleRelease() = 0;
    virtual HRESULT STDMETHODCALLTYPE PollRelease() = 0;
    virtual void STDMETHODCALLTYPE CancelRelease() = 0;
    virtual UINT64 STDMETHODCALLTYPE GetAuditId() = 0;
};

namespace {
using Json = nlohmann::json;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using Image = std::vector<uint32_t>;
using Mips = std::vector<Image>;

void Check(HRESULT hr, const char *operation) {
    if (SUCCEEDED(hr)) return;
    char message[160];
    snprintf(message, sizeof(message), "%s: 0x%08lx", operation, static_cast<unsigned long>(hr));
    throw std::runtime_error(message);
}

void Require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

double Elapsed(Clock::time_point begin) {
    return std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
}

struct RestoreDevice {
    IDirect3DDevice9 *device;
    ComPtr<IDirect3DStateBlock9> state;
    ComPtr<IDirect3DSurface9> targets[4], depth;
    D3DVIEWPORT9 viewport{};
    DWORD count = 0;
    bool armed = false;

    explicit RestoreDevice(IDirect3DDevice9 *d) : device(d) {
        D3DCAPS9 caps{};
        Check(d->GetDeviceCaps(&caps), "GetDeviceCaps");
        count = (std::min)(caps.NumSimultaneousRTs, 4ul);
        for (DWORD i = 0; i < count; ++i) {
            const auto hr = d->GetRenderTarget(i, targets[i].GetAddressOf());
            if (hr != D3DERR_NOTFOUND) Check(hr, "GetRenderTarget");
        }
        const auto hr = d->GetDepthStencilSurface(depth.GetAddressOf());
        if (hr != D3DERR_NOTFOUND) Check(hr, "GetDepthStencilSurface");
        Check(d->GetViewport(&viewport), "GetViewport");
        Check(d->CreateStateBlock(D3DSBT_ALL, state.GetAddressOf()), "CreateStateBlock");
        Check(state->Capture(), "Capture");
        armed = true;
    }

    HRESULT Restore() {
        if (!armed) return S_OK;
        armed = false;
        HRESULT result = device->SetDepthStencilSurface(nullptr);
        for (DWORD i = 0; i < count; ++i) {
            const auto hr = device->SetRenderTarget(i, targets[i].Get());
            if (FAILED(hr)) result = hr;
        }
        const auto depthResult = device->SetDepthStencilSurface(depth.Get());
        const auto stateResult = state->Apply();
        const auto viewResult = device->SetViewport(&viewport);
        if (FAILED(depthResult)) return depthResult;
        if (FAILED(stateResult)) return stateResult;
        if (FAILED(viewResult)) return viewResult;
        return result;
    }

    ~RestoreDevice() { Restore(); }
};

void SetDrawState(IDirect3DDevice9 *d, DWORD targets) {
    Check(d->SetDepthStencilSurface(nullptr), "detach depth");
    for (DWORD i = 1; i < targets; ++i)
        Check(d->SetRenderTarget(i, nullptr), "detach secondary target");
    Check(d->SetVertexShader(nullptr), "fixed function vertex");
    Check(d->SetPixelShader(nullptr), "fixed function pixel");
    Check(d->SetTexture(1, nullptr), "clear stage 1");
    Check(d->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1), "FVF");
    for (const auto state : {D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ALPHABLENDENABLE,
         D3DRS_FOGENABLE, D3DRS_ALPHATESTENABLE, D3DRS_LIGHTING, D3DRS_STENCILENABLE,
         D3DRS_SCISSORTESTENABLE, D3DRS_CLIPPLANEENABLE, D3DRS_SRGBWRITEENABLE, D3DRS_DITHERENABLE}) {
        Check(d->SetRenderState(state, FALSE), "disable stage state");
    }
    Check(d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE), "cull");
    Check(d->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID), "fill");
    Check(d->SetRenderState(D3DRS_COLORWRITEENABLE, 15), "color write");
    Check(d->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP), "clamp U");
    Check(d->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP), "clamp V");
    Check(d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT), "min filter");
    Check(d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT), "mag filter");
    Check(d->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE), "mip filter");
    Check(d->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0), "mip clamp");
    Check(d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE), "linear sampling");
    Check(d->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0), "texcoords");
    Check(d->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE), "texture transform");
    Check(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1), "color op");
    Check(d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE), "color source");
    Check(d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1), "alpha op");
    Check(d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE), "alpha source");
    Check(d->SetTextureStageState(0, D3DTSS_RESULTARG, D3DTA_CURRENT), "stage result");
    Check(d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE), "disable stage 1 color");
    Check(d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE), "disable stage 1 alpha");
}

uint32_t Color(unsigned x, unsigned y, unsigned mip) {
    return ((x * 3 + y * 5 + mip * 17) & 255) | (((x * 31 + y * 13 + mip * 21) & 255) << 8)
         | (((x * 15 + y * 19 + mip * 29) & 255) << 16) | (((x * 7 + y * 23 + mip * 11) & 255) << 24);
}

void FillTexture(IDirect3DTexture9 *tex, bool compressed) {
    for (UINT level = 0; level < tex->GetLevelCount(); ++level) {
        D3DSURFACE_DESC info{};
        Check(tex->GetLevelDesc(level, &info), "texture desc");
        D3DLOCKED_RECT lock{};
        Check(tex->LockRect(level, &lock, nullptr, 0), "texture lock");
        for (UINT y = 0; y < (compressed ? (info.Height + 3) / 4 : info.Height); ++y) {
            auto *row = reinterpret_cast<uint32_t *>(static_cast<char *>(lock.pBits) + y * lock.Pitch);
            for (UINT x = 0; x < (compressed ? (info.Width + 3) / 4 : info.Width); ++x) {
                if (compressed) {
                    row[2 * x] = ((Color(x, y, level) & 0x7fffu) | 0x8000u) | 0x001fu << 16;
                    row[2 * x + 1] = Color(x, y, level);
                } else {
                    row[x] = Color(x, y, level);
                }
            }
        }
        Check(tex->UnlockRect(level), "texture unlock");
    }
}

void WaitReadback(IDirect3DQuery9 *fence) {
    Check(fence->Issue(D3DISSUE_END), "signal readback fence");
    const auto deadline = Clock::now() + std::chrono::seconds(2);
    for (;;) {
        const auto status = fence->GetData(nullptr, 0, D3DGETDATA_FLUSH);
        Check(status, "wait for readback fence");
        if (status == S_OK) return;
        Require(Clock::now() < deadline, "readback fence timed out");
        Sleep(1);
    }
}

void SampleLevel(IDirect3DDevice9 *d, IDirect3DTexture9 *tex, UINT level, IDirect3DQuery9 *fence, Image &image) {
    D3DSURFACE_DESC info{};
    Check(tex->GetLevelDesc(level, &info), "read sample dimensions");
    ComPtr<IDirect3DSurface9> target, readback;
    Check(d->CreateRenderTarget(info.Width, info.Height, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0,
                                FALSE, target.GetAddressOf(), nullptr), "create private target");
    Check(d->CreateOffscreenPlainSurface(info.Width, info.Height, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM,
                                        readback.GetAddressOf(), nullptr), "create readback");
    Check(d->SetRenderTarget(0, target.Get()), "set private target");
    const D3DVIEWPORT9 viewport{0, 0, info.Width, info.Height, 0, 1};
    Check(d->SetViewport(&viewport), "set sample viewport");
    Check(d->Clear(0, nullptr, D3DCLEAR_TARGET, 0x12345678, 1, 0), "clear test target");
    tex->SetLOD(level);
    Check(d->SetTexture(0, tex), "bind sample texture");
    struct Vertex { float x, y, z, rhw, u, v; };
    const auto right = static_cast<float>(info.Width) - .5f;
    const auto bottom = static_cast<float>(info.Height) - .5f;
    const Vertex quad[] = {
        {-.5f, -.5f, .5f, 1, 0, 0}, {right, -.5f, .5f, 1, 1, 0},
        {-.5f, bottom, .5f, 1, 0, 1}, {right, bottom, .5f, 1, 1, 1}
    };
    Check(d->BeginScene(), "begin isolated scene");
    const auto drawn = d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(Vertex));
    const auto ended = d->EndScene();
    Check(drawn, "draw sample");
    Check(ended, "end isolated scene");
    Check(d->GetRenderTargetData(target.Get(), readback.Get()), "GPU readback");
    WaitReadback(fence);
    image.resize(size_t(info.Width) * info.Height);
    D3DLOCKED_RECT lock{};
    Check(readback->LockRect(&lock, nullptr, D3DLOCK_READONLY), "readback lock");
    for (UINT y = 0; y < info.Height; ++y)
        memcpy(image.data() + size_t(y) * info.Width, static_cast<const char *>(lock.pBits) + y * lock.Pitch,
               size_t(info.Width) * sizeof(uint32_t));
    Check(readback->UnlockRect(), "readback unlock");
}

Mips Sample(IDirect3DDevice9 *d, IDirect3DTexture9 *texture) {
    ComPtr<IDirect3DQuery9> fence;
    Check(d->CreateQuery(D3DQUERYTYPE_EVENT, fence.GetAddressOf()), "create readback fence");
    Mips mips(texture->GetLevelCount());
    for (UINT level = 0; level < mips.size(); ++level)
        SampleLevel(d, texture, level, fence.Get(), mips[level]);
    return mips;
}

void Compare(const Mips &expected, const Mips &actual, const char *phase) {
    Require(expected.size() == actual.size(), "mip count changed");
    for (size_t level = 0; level < expected.size(); ++level) {
        Require(expected[level].size() == actual[level].size(), "mip size changed");
        const auto first = std::mismatch(expected[level].begin(), expected[level].end(), actual[level].begin());
        if (first.first == expected[level].end()) continue;
        char message[240];
        snprintf(message, sizeof(message), "%s mip %zu pixel %td: %08lx -> %08lx", phase, level,
                 first.first - expected[level].begin(), static_cast<unsigned long>(*first.first),
                 static_cast<unsigned long>(*first.second));
        throw std::runtime_error(message);
    }
}

struct ImageState {
    UINT64 image = 0;
    UINT64 used = 0;
    BOOL needsRestore = FALSE;
};

ImageState Read(IMmlD3D9TextureTrial *trial) {
    ImageState state;
    Check(trial->GetImageState(&state.image, &state.used, &state.needsRestore), "query detached state");
    return state;
}

Json Cycle(IDirect3DDevice9 *d, IDirect3DTexture9 *tex, IMmlD3D9TextureTrial *trial,
           const Mips &baseline, bool preload, bool asynchronous) {
    Check(d->SetTexture(0, nullptr), "unbind for release");
    const auto before = Read(trial);
    Require(before.image && !before.needsRestore, "baseline texture must be ready");
    auto releaseStart = Clock::now();
    if (asynchronous) {
        Check(trial->ScheduleRelease(), "schedule backing release");
        Require(trial->PollRelease() == S_FALSE, "release ran before the queued submission");
        Require(Read(trial).image == before.image, "pending release lost its image");
        ComPtr<IDirect3DQuery9> event;
        Check(d->CreateQuery(D3DQUERYTYPE_EVENT, event.GetAddressOf()), "create test submission fence");
        WaitReadback(event.Get());
        releaseStart = Clock::now();
        Require(trial->PollRelease() == S_OK, "release did not retire after fence completion");
    } else {
        Check(trial->ReleaseImage(), "release backing");
    }
    const double releaseMs = Elapsed(releaseStart);
    const auto empty = Read(trial);
    Require(empty.image == 0 && empty.needsRestore, "backing survived release");
    Require(trial->ReleaseImage() == D3DERR_INVALIDCALL, "duplicate release accepted");
    Require(before.used >= empty.used && before.used - empty.used >= before.image,
            "allocator still accounts for the detached image");
    const auto restoreStart = Clock::now();
    if (preload)
        tex->PreLoad();
    else
        Check(d->SetTexture(0, tex), "bind triggers restoration");
    const double restoreMs = Elapsed(restoreStart);
    const auto restored = Read(trial);
    Require(restored.image == before.image && !restored.needsRestore, "restore did not finish");
    const auto first = Sample(d, tex);
    Compare(baseline, first, preload ? "first draw after PreLoad" : "first draw after bind");
    size_t pixels = 0;
    for (const auto &level : first) pixels += level.size();
    return {{"path", preload ? "PreLoad" : "SetTexture"}, {"image_bytes", before.image},
            {"allocator_used_drop", before.used - empty.used}, {"first_draw_pixels", pixels},
            {"mip_levels", first.size()}, {"release_ms", releaseMs}, {"restore_submission_ms", restoreMs}};
}

Json TextureCase(IDirect3DDevice9 *device, bool compressed, UINT dimension, bool strictReference, bool asynchronous) {
    ComPtr<IDirect3DTexture9> texture;
    Check(device->CreateTexture(dimension, dimension, 0, 0,
                                compressed ? D3DFMT_DXT1 : D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                texture.GetAddressOf(), nullptr), "create test texture");
    ComPtr<IMmlD3D9TextureTrial> trial;
    Check(texture.As(&trial), "query trial interface");
    D3DLOCKED_RECT locked{};
    Check(texture->LockRect(0, &locked, nullptr, 0), "lock before rejection");
    const auto duringLock = trial->ReleaseImage();
    Check(texture->UnlockRect(0), "unlock after rejection");
    Require(duringLock == D3DERR_INVALIDCALL, "locked texture release accepted");
    FillTexture(texture.Get(), compressed);
    const auto baseline = Sample(device, texture.Get());
    for (const auto &level : baseline) {
        Require(level.size() == 1 || std::any_of(level.begin(), level.end(),
                                                [&](uint32_t pixel) { return pixel != level[0]; }),
                "baseline mip did not draw the pattern");
    }
    Require(trial->ReleaseImage() == D3DERR_INVALIDCALL, "bound texture release accepted");
    const auto atRest = Sample(device, texture.Get());
    Compare(baseline, atRest, "draw repeated before release");
    if (asynchronous) {
        Check(device->SetTexture(0, nullptr), "unbind for cancellation");
        Check(trial->ScheduleRelease(), "schedule release before a rebind");
        Check(device->SetTexture(0, texture.Get()), "rebind cancels release");
        Require(trial->PollRelease() == D3DERR_INVALIDCALL && Read(trial.Get()).image != 0,
                "rebind did not cancel the pending release");
    }
    size_t referenceDifferences = 0;
    Json firstDifference;
    if (!compressed) {
        for (UINT level = 0; level < baseline.size(); ++level) {
            const auto edge = (std::max)(1u, dimension >> level);
            for (unsigned y = 0; y < edge; ++y)
                for (unsigned x = 0; x < edge; ++x) {
                    const auto actual = baseline[level][size_t(y) * edge + x];
                    const auto expected = Color(x, y, level);
                    if (actual == expected) continue;
                    if (!referenceDifferences)
                        firstDifference = {{"level", level}, {"x", x}, {"y", y},
                                           {"source", expected}, {"draw", actual}};
                    ++referenceDifferences;
                }
        }
    }
    Require(!strictReference || referenceDifferences == 0, "RGBA source differs from baseline GPU pixels");
    const auto explicitRestore = Cycle(device, texture.Get(), trial.Get(), baseline, true, asynchronous);
    const auto bindRestore = Cycle(device, texture.Get(), trial.Get(), baseline, false, asynchronous);
    Check(device->SetTexture(0, nullptr), "clear last sampler");
    return {{"format", compressed ? "DXT1" : "RGBA8"}, {"dimension", dimension},
            {"reference_differences", referenceDifferences}, {"first_reference_difference", firstDifference},
            {"protected_while_locked_and_bound", true}, {"cycles", {explicitRestore, bindRestore}}};
}

Json Run(IDirect3DDevice9 *device, UINT dimension, bool strictReference, bool asynchronous = false) {
    Require(device, "no D3D9 device");
    RestoreDevice restore(device);
    SetDrawState(device, restore.count);
    Json results = Json::array();
    results.push_back(TextureCase(device, false, dimension, strictReference, asynchronous));
    results.push_back(TextureCase(device, true, dimension, strictReference, asynchronous));
    Check(restore.Restore(), "restore original render state");
    return {{"pass", true}, {"textures", std::move(results)}};
}

struct ProbeDevice {
    HWND window = nullptr;
    ComPtr<IDirect3DDevice9> device;

    void Create(IDirect3D9 *d3d, UINT adapter) {
        window = CreateWindowExW(0, L"STATIC", L"Managed texture reclamation trial", WS_POPUP,
            CW_USEDEFAULT, CW_USEDEFAULT, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        Require(window, "cannot create a test window");
        D3DPRESENT_PARAMETERS present{};
        present.Windowed = TRUE;
        present.hDeviceWindow = window;
        present.SwapEffect = D3DSWAPEFFECT_DISCARD;
        present.BackBufferFormat = D3DFMT_X8R8G8B8;
        present.BackBufferWidth = 64;
        present.BackBufferHeight = 64;
        Check(d3d->CreateDevice(adapter, D3DDEVTYPE_HAL, window,
                                D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE,
                                &present, device.GetAddressOf()), "create test device");
    }

    ~ProbeDevice() {
        device.Reset();
        if (window) DestroyWindow(window);
    }
};
}

#ifdef MML_TRIAL_MOD
namespace {
const MmlHost *host;
int Command(const char *args, MmlReply *reply, void *) {
    Json result;
    try {
        auto *device = static_cast<IDirect3DDevice9 *>(host->render_device(9));
        Require(device, "no D3D9 device");
        // dxwrapper returns its borrowed real interface without AddRef.
        const GUID realInterface{0x00000000, 0x1c77, 0x4d40, {0xb0, 0xcf, 0x98, 0xfe, 0xfd, 0xff, 0xff, 0xff}};
        IDirect3DDevice9 *real = nullptr;
        if (SUCCEEDED(device->QueryInterface(realInterface, reinterpret_cast<void **>(&real))) && real)
            device = real;
        const auto request = Json::parse(args && *args ? args : "{}", nullptr, false);
        const bool isolated = request.is_object() && request.value("isolated", false);
        ProbeDevice probe;
        if (isolated) {
            D3DDEVICE_CREATION_PARAMETERS parameters{};
            ComPtr<IDirect3D9> d3d;
            Check(device->GetCreationParameters(&parameters), "find the game's D3D9 adapter");
            Check(device->GetDirect3D(d3d.GetAddressOf()), "get the game's D3D9 provider");
            probe.Create(d3d.Get(), parameters.AdapterOrdinal);
            device = probe.device.Get();
        }
        result = Run(device, 256, isolated);
        result["unwrapped_device"] = real != nullptr;
        result["isolated_device"] = isolated;
    } catch (const std::exception &error) {
        result = {{"pass", false}, {"error", error.what()}};
    }
    const auto out = result.dump();
    host->reply_append(reply, out.data(), out.size());
    return 0;
}
}

MML_EXPORT int mml_mod_load(const MmlHost *api, MmlMod *owner) {
    host = api;
    host->command(owner, "check", "Release and restore two isolated managed textures", Command, nullptr);
    return 0;
}
#else
int wmain(int argc, wchar_t **argv) {
    try {
        Require(argc == 2 || (argc == 3 && wcscmp(argv[2], L"--async") == 0),
                "provide d3d9.dll path and optionally --async");
        const HMODULE module = LoadLibraryW(argv[1]);
        Require(module, "cannot load d3d9.dll");
        using CreateD3D = IDirect3D9 *(WINAPI *)(UINT);
        const auto create = reinterpret_cast<CreateD3D>(GetProcAddress(module, "Direct3DCreate9"));
        Require(create, "cannot find Direct3DCreate9");
        ComPtr<IDirect3D9> d3d;
        d3d.Attach(create(D3D_SDK_VERSION));
        Require(d3d.Get(), "cannot create D3D9");
        ProbeDevice probe;
        probe.Create(d3d.Get(), 0);
        std::puts(Run(probe.device.Get(), 1024, true, argc == 3).dump(2).c_str());
        return 0;
    } catch (const std::exception &error) {
        std::puts(error.what());
        return 1;
    }
}
#endif
