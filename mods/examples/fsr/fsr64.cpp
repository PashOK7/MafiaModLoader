#include <mml/mml.h>
#include <mml/path.h>
#include <mml/side.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <wrl/client.h>

#include <dx12/ffx_api_dx12.h>
#include <ffx_upscale.h>

#include "frames.h"
#ifdef MML_ANTIALIASING_COMBINED
#include "../antialiasing/backends.h"
#endif

namespace {
using Microsoft::WRL::ComPtr;

const MmlSideHost *host;
MmlSideMod *owner;
MmlSideChannel *setupChannel, *readyChannel, *frameChannel, *resultChannel;
std::atomic<bool> stopping{false};
std::thread worker;
std::mutex backendMutex;
uint64_t seenSetup, backendId;
HMODULE runtime;
PfnFfxCreateContext createContext;
PfnFfxDestroyContext destroyContext;
PfnFfxDispatch dispatch;
PfnFfxQuery query;

struct Backend {
    ID3D12Device *device = nullptr;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12GraphicsCommandList> list;
    struct Slot {
        ComPtr<ID3D12CommandAllocator> commands;
        uint64_t fence = 0;
    } slots[3];
    unsigned nextSlot = 0;
    HANDLE completed = nullptr;
    ID3D12Fence *inputFence = nullptr, *outputFence = nullptr;
    ID3D12Resource *textures[fsr::TextureCount]{};
    ComPtr<ID3D12Resource> output;
    ffxContext context = nullptr;
    ffxCreateContextDescUpscaleVersion apiVersion{};
    ffxOverrideVersion overrideVersion{};
    unsigned requestedVersion = 0;
    ffxCreateBackendDX12Desc backendDesc{};
    ffxCreateContextDescUpscale contextDesc{};
    fsr::Ready ready{};
    uint64_t lastSignal = 0, unconfirmed = 0;
} gpu;

bool OpenRuntime() {
    if (runtime) return createContext && destroyContext && dispatch && query;
    std::string file = host->mod_dir(owner);
    if (!file.empty() && file.back() != '/' && file.back() != '\\') file += '\\';
    file += "x64\\amd_fidelityfx_loader_dx12.dll";
    wchar_t wide[1024];
    if (!mml_widen(file.c_str(), wide, ARRAYSIZE(wide))) {
        host->log(owner, MML_LOG_ERROR, "could not convert the AMD FSR SDK path to UTF-16");
        return false;
    }
    runtime = LoadLibraryExW(wide, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!runtime) {
        host->log(owner, MML_LOG_ERROR, "could not load AMD FSR SDK: Windows error %lu", GetLastError());
        return false;
    }
    createContext = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(runtime, "ffxCreateContext"));
    destroyContext = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(runtime, "ffxDestroyContext"));
    dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(runtime, "ffxDispatch"));
    query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(runtime, "ffxQuery"));
    return createContext && destroyContext && dispatch && query;
}

bool WaitFor(uint64_t value, DWORD timeout) {
    if (!value) return true;
    if (!gpu.outputFence || !gpu.completed) return false;
    const auto complete = gpu.outputFence->GetCompletedValue();
    if (complete == UINT64_MAX) return false;
    if (fsr::completed(complete, value)) return true;
    if (FAILED(gpu.outputFence->SetEventOnCompletion(value, gpu.completed))) return false;
    const auto deadline = GetTickCount64() + timeout;
    for (;;) {
        const auto now = GetTickCount64();
        const auto left = now >= deadline ? 0u : static_cast<DWORD>(deadline - now);
        const auto result = WaitForSingleObject(gpu.completed, left);
        const auto current = gpu.outputFence->GetCompletedValue();
        if (fsr::completed(current, value)) return true;
        if (current == UINT64_MAX || result != WAIT_OBJECT_0 || !left) return false;
        // An older wait may have timed out and signalled our event late.
    }
}

bool Drain(DWORD timeout) {
    // ExecuteCommandLists has no return value. A failed Signal leaves
    // untracked work on the queue. Retry only the marker, never the work.
    if (gpu.unconfirmed) {
        if (FAILED(gpu.queue->Signal(gpu.outputFence, gpu.unconfirmed))) return false;
        gpu.lastSignal = gpu.unconfirmed;
        gpu.unconfirmed = 0;
    }
    return WaitFor(gpu.lastSignal, timeout);
}

bool ReleaseScene(bool keepContext) {
    if (!Drain(1500)) return false;
    if (!keepContext && gpu.context) {
        const auto rc = destroyContext(&gpu.context, nullptr);
        if (rc != FFX_API_RETURN_OK) {
            host->log(owner, MML_LOG_ERROR, "ffxDestroyContext returned %u", rc);
            return false;
        }
        gpu.context = nullptr;
    }
    for (unsigned i = 0; i < fsr::TextureCount; ++i) {
        if (gpu.textures[i]) host->texture_remove(owner, fsr::names[i]);
        gpu.textures[i] = nullptr;
    }
    if (!keepContext) gpu.output.Reset();
    return true;
}

bool MakeQueue() {
    if (gpu.queue && gpu.list && gpu.completed && gpu.inputFence && gpu.outputFence) return true;
    gpu.device = static_cast<ID3D12Device *>(host->texture_d3d12_device());
    if (!gpu.device) return false;
    D3D12_COMMAND_QUEUE_DESC desc{};
    if (FAILED(gpu.device->CreateCommandQueue(&desc, IID_PPV_ARGS(gpu.queue.ReleaseAndGetAddressOf())))) return false;
    for (auto &slot : gpu.slots)
        if (FAILED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                      IID_PPV_ARGS(slot.commands.ReleaseAndGetAddressOf())))) return false;
    if (FAILED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, gpu.slots[0].commands.Get(), nullptr,
                                            IID_PPV_ARGS(gpu.list.ReleaseAndGetAddressOf()))) ||
        FAILED(gpu.list->Close())) return false;
    if (!gpu.completed) gpu.completed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    MmlSideFence input{}, output{};
    input.size = output.size = sizeof(MmlSideFence);
    if (!gpu.completed || !host->fence_create(owner, fsr::inputFence, &input) ||
        !host->fence_create(owner, fsr::outputFence, &output)) return false;
    gpu.inputFence = static_cast<ID3D12Fence *>(input.d3d12_fence);
    gpu.outputFence = static_cast<ID3D12Fence *>(output.d3d12_fence);
    return gpu.inputFence && gpu.outputFence;
}

bool MakeTextures(const fsr::Setup &setup) {
    for (unsigned i = 0; i < fsr::TextureCount; ++i) {
        MmlSideTexture texture{};
        texture.size = sizeof texture;
        const bool output = i == fsr::Output;
        if (!host->texture_create(owner, fsr::names[i], output ? setup.width : gpu.ready.width,
                                  output ? setup.height : gpu.ready.height, fsr::formats[i], &texture)) return false;
        gpu.textures[i] = static_cast<ID3D12Resource *>(texture.d3d12_resource);
        if (!gpu.textures[i]) return false;
    }
    if (gpu.output) return true;
    D3D12_RESOURCE_DESC desc = gpu.textures[fsr::Output]->GetDesc();
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    return SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(gpu.output.ReleaseAndGetAddressOf())));
}

bool SelectVersion(unsigned version) {
    gpu.overrideVersion = {};
    if (!version) return true;
    if (version != 3 && version != 4) return false;
    uint64_t count = 0;
    ffxQueryDescGetVersions list{{FFX_API_QUERY_DESC_TYPE_GET_VERSIONS},
                                 FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, gpu.device, &count};
    if (query(nullptr, &list.header) != FFX_API_RETURN_OK || !count || count > 64) return false;
    uint64_t ids[64]{};
    const char *names[64]{};
    const auto capacity = count;
    list.versionIds = ids;
    list.versionNames = names;
    if (query(nullptr, &list.header) != FFX_API_RETURN_OK || count > capacity) return false;
    // The SDK may reuse its name storage on the next query. Consume both
    // arrays together now and keep only the ID for this context.
    const auto id = fsr::providerId(version, ids, names, size_t(count));
    if (!id) {
        host->log(owner, MML_LOG_WARN, "Requested FSR %u.x is unavailable on this device. Choose Auto.", version);
        return false;
    }
    gpu.overrideVersion = {{FFX_API_DESC_TYPE_OVERRIDE_VERSION}, id};
    return true;
}

bool Configure(const fsr::Setup &setup) {
    const bool reuse = setup.preset && gpu.context && gpu.requestedVersion == setup.version &&
        gpu.contextDesc.maxUpscaleSize.width == setup.width && gpu.contextDesc.maxUpscaleSize.height == setup.height;
    if (!ReleaseScene(reuse)) return false;
    if (!setup.preset) return true;
    if (setup.preset > 5 || !setup.width || !setup.height || setup.width > 16384 || setup.height > 16384) return false;
    if (!OpenRuntime() || !MakeQueue()) return false;
    if (!reuse) {
        if (!SelectVersion(setup.version)) return false;
        gpu.apiVersion = {{FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION,
                           setup.version ? &gpu.overrideVersion.header : nullptr}, FFX_UPSCALER_VERSION};
        gpu.backendDesc = {{FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12, &gpu.apiVersion.header}, gpu.device};
        auto &create = gpu.contextDesc;
        create = {};
        create.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &gpu.backendDesc.header};
        create.maxRenderSize = create.maxUpscaleSize = {setup.width, setup.height};
        create.flags = FFX_UPSCALE_ENABLE_AUTO_EXPOSURE | FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION |
                       FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
        const auto rc = createContext(&gpu.context, &create.header, nullptr);
        if (rc != FFX_API_RETURN_OK) {
            host->log(owner, MML_LOG_ERROR, "ffxCreateContext returned %u", rc);
            return false;
        }
        gpu.requestedVersion = setup.version;
    }
    ffxQueryGetProviderVersion version{{FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION}};
    if (query(&gpu.context, &version.header) != FFX_API_RETURN_OK || !version.versionName) return false;
    if (setup.version && (version.versionId != gpu.overrideVersion.versionId ||
                          !fsr::matchesVersion(version.versionName, setup.version))) {
        host->log(owner, MML_LOG_ERROR, "FSR %u.x selection did not match the created context.", setup.version);
        return false;
    }
    std::snprintf(gpu.ready.provider, sizeof gpu.ready.provider, "%s", version.versionName);

    ffxQueryDescUpscaleGetRenderResolutionFromQualityMode resolution{
        {FFX_API_QUERY_DESC_TYPE_UPSCALE_GETRENDERRESOLUTIONFROMQUALITYMODE},
        setup.width, setup.height, setup.preset - 1, &gpu.ready.width, &gpu.ready.height};
    if (query(&gpu.context, &resolution.header) != FFX_API_RETURN_OK) return false;
    int32_t phases = 0;
    ffxQueryDescUpscaleGetJitterPhaseCount phaseCount{
        {FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT}, gpu.ready.width, setup.width, &phases};
    if (query(&gpu.context, &phaseCount.header) != FFX_API_RETURN_OK || phases <= 0) return false;
    gpu.ready.phaseCount = phases;
    if (!fsr::usable(gpu.ready, setup)) return false;
    if (!MakeTextures(setup)) return false;
    host->log(owner, MML_LOG_INFO, "%s: %ux%u to %ux%u (%d Halton phases)",
              gpu.ready.provider, gpu.ready.width, gpu.ready.height, setup.width, setup.height, phases);
    return true;
}

void Transition(ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    gpu.list->ResourceBarrier(1, &barrier);
}

bool Submit(const fsr::Frame &frame) {
    if (frame.setup != gpu.ready.id || gpu.ready.status || !gpu.context ||
        gpu.unconfirmed || frame.id <= gpu.lastSignal) return false;
    auto &slot = gpu.slots[gpu.nextSlot++ % 3];
    if (!WaitFor(slot.fence, 100) || FAILED(slot.commands->Reset()) ||
        FAILED(gpu.list->Reset(slot.commands.Get(), nullptr))) return false;
    const auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    for (unsigned i = 0; i < fsr::Output; ++i) Transition(gpu.textures[i], D3D12_RESOURCE_STATE_COMMON, read);

    ffxDispatchDescUpscale parameters{};
    parameters.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    parameters.commandList = gpu.list.Get();
    parameters.color = ffxApiGetResourceDX12(gpu.textures[fsr::Color]);
    parameters.depth = ffxApiGetResourceDX12(gpu.textures[fsr::Depth]);
    parameters.motionVectors = ffxApiGetResourceDX12(gpu.textures[fsr::Motion]);
    parameters.output = ffxApiGetResourceDX12(gpu.output.Get(), FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    parameters.jitterOffset = {frame.jitterX, frame.jitterY};
    parameters.motionVectorScale = {1, 1};
    parameters.renderSize = {gpu.ready.width, gpu.ready.height};
    parameters.frameTimeDelta = frame.deltaMs;
    parameters.preExposure = 1;
    parameters.enableSharpening = frame.sharpness > 0;
    parameters.sharpness = frame.sharpness;
    parameters.reset = frame.reset != 0;
    parameters.cameraNear = frame.nearZ;
    parameters.cameraFar = frame.farZ;
    parameters.cameraFovAngleVertical = frame.fovY;
    parameters.viewSpaceToMetersFactor = 1;
    const auto rc = dispatch(&gpu.context, &parameters.header);
    if (rc != FFX_API_RETURN_OK) {
        gpu.list->Close();
        host->log(owner, MML_LOG_ERROR, "ffxDispatch returned %u", rc);
        return false;
    }

    for (unsigned i = 0; i < fsr::Output; ++i) Transition(gpu.textures[i], read, D3D12_RESOURCE_STATE_COMMON);
    auto *shared = gpu.textures[fsr::Output];
    auto *work = gpu.output.Get();
    Transition(work, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(shared, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.list->CopyResource(shared, work);
    Transition(shared, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    Transition(work, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (FAILED(gpu.list->Close()) || FAILED(gpu.queue->Wait(gpu.inputFence, frame.id))) return false;
    ID3D12CommandList *commands[] = {gpu.list.Get()};
    gpu.queue->ExecuteCommandLists(1, commands);
    if (FAILED(gpu.queue->Signal(gpu.outputFence, frame.id))) {
        gpu.unconfirmed = frame.id;
        return false;
    }
    slot.fence = gpu.lastSignal = frame.id;
    return true;
}

void Worker() {
    uint64_t seen = 0;
    while (!stopping) {
        if (!host->channel_wait(frameChannel, seen, 10)) continue;
        fsr::Frame frame{};
        if (host->channel_read(frameChannel, &frame, sizeof frame, &seen) != sizeof frame ||
            !frame.id || frame.backend != backendId) continue;
        std::lock_guard lock(backendMutex);
        const auto start = std::chrono::steady_clock::now();
        const bool ok = Submit(frame);
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count();
        const fsr::Result result{frame.id, frame.setup, ok ? 0u : 1u, us > UINT32_MAX ? UINT32_MAX : uint32_t(us)};
        host->channel_write(resultChannel, &result, sizeof result);
    }
}

void OnFrame(MmlSideMod *, const char *, const char *, void *) {
    fsr::Setup setup{};
    uint64_t version = 0;
    if (host->channel_read(setupChannel, &setup, sizeof setup, &version) != sizeof setup ||
        version == seenSetup || !setup.id) return;
    // The host marshals texture and fence publication on the sidecar thread.
    std::lock_guard lock(backendMutex);
    seenSetup = version;
    gpu.ready = {};
    gpu.ready.id = setup.id;
    gpu.ready.backend = backendId;
    gpu.ready.status = Configure(setup) ? 0u : 1u;
    if (gpu.ready.status) host->log(owner, MML_LOG_ERROR, "could not configure FSR for %ux%u", setup.width, setup.height);
    host->channel_write(readyChannel, &gpu.ready, sizeof gpu.ready);
}
int Load(const MmlSideHost *api, MmlSideMod *mod) {
    if (!MML_SIDE_HAS(api, fence_create) || !MML_SIDE_HAS(api, channel_wait)) return 1;
    host = api;
    owner = mod;
    setupChannel = host->channel_open(mod, "setup", sizeof(fsr::Setup));
    readyChannel = host->channel_open(mod, "ready", sizeof(fsr::Ready));
    frameChannel = host->channel_open(mod, "frame", sizeof(fsr::Frame));
    resultChannel = host->channel_open(mod, "result", sizeof(fsr::Result));
    if (!setupChannel || !readyChannel || !frameChannel || !resultChannel) return 1;
    LARGE_INTEGER ticks;
    QueryPerformanceCounter(&ticks);
    backendId = ticks.QuadPart;
    const fsr::Ready starting{0, backendId};
    host->channel_write(readyChannel, &starting, sizeof starting);
    host->subscribe(mod, "FRAME", OnFrame, nullptr);
    worker = std::thread(Worker);
    return 0;
}

void Unload() {
    stopping = true;
    if (worker.joinable()) worker.join();
    if (gpu.context) {
        if (!Drain(1500) && gpu.device && SUCCEEDED(gpu.device->GetDeviceRemovedReason())) {
            host->log(owner, MML_LOG_WARN, "Waiting for outstanding FSR work before unloading.");
            if (!Drain(5000) && SUCCEEDED(gpu.device->GetDeviceRemovedReason())) {
                // A live but unresponsive queue can still reference all of
                // these objects after DLL unload. Keep the affected backend
                // alive until process exit instead of freeing in-flight work.
                host->log(owner, MML_LOG_ERROR, "FSR GPU queue did not retire. Holding resources until exit.");
                for (auto *texture : gpu.textures) if (texture) texture->AddRef();
                if (gpu.inputFence) gpu.inputFence->AddRef();
                if (gpu.outputFence) gpu.outputFence->AddRef();
                gpu.queue.Detach();
                gpu.list.Detach();
                gpu.output.Detach();
                for (auto &slot : gpu.slots) slot.commands.Detach();
                return;
            }
        }
        destroyContext(&gpu.context, nullptr);
    }
    if (gpu.completed) CloseHandle(gpu.completed);
    gpu = {};
    if (runtime) FreeLibrary(runtime);
}
}

#ifdef MML_ANTIALIASING_COMBINED
int antialiasing::LoadFsrSide(const MmlSideHost *api, MmlSideMod *mod) { return Load(api, mod); }
void antialiasing::UnloadFsrSide() { Unload(); }
#else
MML_EXPORT uint32_t mml_side_api(void) { return MML_SIDE_API_VERSION; }
MML_EXPORT int mml_side_load(const MmlSideHost *api, MmlSideMod *mod) { return Load(api, mod); }
MML_EXPORT void mml_side_unload(MmlSideMod *) { Unload(); }
#endif
