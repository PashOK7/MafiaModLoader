#include <mml/mml.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <d3d11_4.h>
#include <wrl/client.h>

#include "frames.h"
#include "shaders/FsrComposite.h"
#include "shaders/FsrPrepare.h"
#ifdef MML_ANTIALIASING_COMBINED
#include "../antialiasing/backends.h"
#endif

namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
// Wait for submission only. The D3D11 queue waits on the actual GPU fence.
constexpr unsigned minAckMs = 5, maxAckMs = 33;
unsigned ackBudgetMs, submitMaxUs;
uint64_t ackMaxUs, ackOver5Ms, ackTimeouts;

const MmlHost *host;
MmlMod *owner;
MmlChannel *setupChannel, *readyChannel, *frameChannel, *resultChannel;
fsr::Setup setup{};
fsr::Ready ready{};
fsr::Result result{};
uint64_t pending, resultVersion, sequence, drawn, missed, resets, activeBackend;
Clock::time_point setupAt, lastFrame, resourcesLostAt;
unsigned preset, phase, requestedVersion;
float sharpness;
bool holdsUpscaler, motionAsked, primed, waitingForSetup, failed, resetHistory = true;
bool composited, logNextFrame = true;
uint64_t loggedFrames, loggedMisses, loggedTimeouts;
const char *state = "off";
float eye[3], direction[3], previousFov;

struct Graphics {
    unsigned generation = 0;
    ComPtr<ID3D11PixelShader> prepare, composite;
    ComPtr<ID3D11DeviceContext4> context4;
    ComPtr<ID3D11RenderTargetView> input[fsr::Output];
    unsigned inputGeneration[fsr::Output]{};

    bool Prepare(const MmlGfxFrame &f) {
        if (context4 && generation == f.generation) return true;
        *this = {};
        generation = f.generation;
        auto *device = static_cast<ID3D11Device *>(f.device);
        auto *context = static_cast<ID3D11DeviceContext *>(f.context);
        return SUCCEEDED(device->CreatePixelShader(kFsrPrepare, sizeof kFsrPrepare, nullptr, prepare.GetAddressOf())) &&
               SUCCEEDED(device->CreatePixelShader(kFsrComposite, sizeof kFsrComposite, nullptr, composite.GetAddressOf())) &&
               SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(context4.GetAddressOf())));
    }

    bool Inputs(ID3D11Device *device, const MmlSharedTexture (&textures)[fsr::TextureCount]) {
        for (unsigned i = 0; i < fsr::Output; ++i) {
            if (input[i] && inputGeneration[i] == textures[i].generation) continue;
            auto *texture = static_cast<ID3D11Texture2D *>(textures[i].texture);
            if (FAILED(device->CreateRenderTargetView(texture, nullptr, input[i].ReleaseAndGetAddressOf()))) return false;
            inputGeneration[i] = textures[i].generation;
        }
        return true;
    }
} graphics;

int Upscale(const MmlGfxFrame *frame, void *);

void NativeSize() {
    if (holdsUpscaler) host->gfx_upscale(owner, 0, 0, Upscale, nullptr);
    host->gfx_jitter(owner, 0, 0, 0);
    if (motionAsked) host->gfx_motion(owner, 0);
    motionAsked = primed = composited = false;
    logNextFrame = true;
    resetHistory = true;
    phase = 0;
}

void Stop() {
    NativeSize();
    if (holdsUpscaler) host->gfx_upscale(owner, 0, 0, nullptr, nullptr);
    holdsUpscaler = false;
}

void ReleaseBackend() {
    if (setup.id && setup.preset) {
        setup = {++sequence, 0, 0, 0, 0};
        host->channel_write(setupChannel, &setup, sizeof setup);
    }
    activeBackend = pending = 0;
    result = {};
    ready = {};
    graphics = {};
}

int Fail(const char *reason) {
    host->log(owner, MML_LOG_WARN, "FSR stopped: %s. Returning to native rendering.", reason);
    state = reason;
    failed = true;
    Stop();
    ReleaseBackend();
    return 0;
}

void Claim() {
    if (holdsUpscaler || preset == 0 || failed) return;
    if (waitingForSetup) {
        fsr::Ready reply{};
        if (host->channel_read(readyChannel, &reply, sizeof reply, nullptr) != sizeof reply ||
            reply.id != setup.id) return;
        waitingForSetup = false;
        host->log(owner, MML_LOG_INFO, "FSR backend answered the pending setup. Resuming at native size.");
    }
    holdsUpscaler = host->gfx_upscale(owner, 0, 0, Upscale, nullptr) != 0;
    state = holdsUpscaler ? "waiting for frame" : "another upscaler is active";
}

bool ReadResult() {
    fsr::Result reply{};
    if (host->channel_read(resultChannel, &reply, sizeof reply, &resultVersion) != sizeof reply ||
        reply.id != pending || reply.setup != setup.id) return false;
    result = reply;
    pending = 0;
    return true;
}

bool AwaitSubmission(float frameMs) {
    // At low frame rates an allocator can still be in use when the worker
    // picks it up. Give this submission one frame interval, with a hard cap.
    ackBudgetMs = unsigned(std::clamp(std::ceil(frameMs), float(minAckMs), float(maxAckMs)));
    const auto start = Clock::now();
    const auto deadline = start + std::chrono::milliseconds(ackBudgetMs);
    while (!ReadResult()) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0 || !host->channel_wait(resultChannel, resultVersion, uint32_t(left))) {
            if (ReadResult()) break;
            ++ackTimeouts;
            return false;
        }
    }
    const auto us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
    ackMaxUs = std::max(ackMaxUs, us);
    submitMaxUs = std::max(submitMaxUs, result.submitUs);
    ackOver5Ms += us > 5000;
    return true;
}

float Halton(unsigned index, unsigned base) {
    float sum = 0, step = 1;
    for (; index; index /= base) {
        step /= float(base);
        sum += float(index % base) * step;
    }
    return sum - 0.5f;
}

void QueueJitter() {
    const unsigned index = phase % ready.phaseCount + 1;
    ++phase;
    host->gfx_jitter(owner, 1, Halton(index, 2), Halton(index, 3));
}

int AwaitResources() {
    if (resourcesLostAt == Clock::time_point{}) resourcesLostAt = Clock::now();
    if (motionAsked) NativeSize();
    state = "waiting for shared frames";
    if (Clock::now() - resourcesLostAt > std::chrono::seconds(10))
        return Fail("the shared frame textures are unavailable");
    return 0;
}

int Upscale(const MmlGfxFrame *f, void *) {
    if (!f || !MML_GFX_HAS(f, render_height) || !f->k || !f->width || !f->height ||
        !f->device || !f->context || !f->target || !f->color || !f->depth) return 0;
    if (!graphics.Prepare(*f)) return Fail("Direct3D 11.4 shared fence support is unavailable");
    if (setup.width != f->width || setup.height != f->height ||
        setup.preset != preset || setup.version != requestedVersion) {
        NativeSize();
        pending = 0;
        ready = {};
        setup = {++sequence, f->width, f->height, preset, requestedVersion};
        setupAt = Clock::now();
        resourcesLostAt = {};
        state = "initializing the AMD SDK";
        if (!host->channel_write(setupChannel, &setup, sizeof setup)) return Fail("could not request backend setup");
        return 0;
    }

    if (host->channel_read(readyChannel, &ready, sizeof ready, nullptr) != sizeof ready || ready.id != setup.id) {
        if (activeBackend) return AwaitResources();
        // Another mod may still be unloading on the sidecar thread. Release
        // the render slot but keep this request valid until cancelled.
        if (Clock::now() - setupAt > std::chrono::seconds(10)) {
            Stop();
            waitingForSetup = true;
            state = "waiting for 64-bit backend";
            host->log(owner, MML_LOG_WARN, "FSR backend has not replied in 10 s. Continuing at native size.");
        }
        return 0;
    }
    if (!fsr::usable(ready, setup))
        return Fail("the AMD SDK could not configure an upscaler");

    MmlSharedFence inputFence{}, outputFence{};
    inputFence.size = outputFence.size = sizeof(MmlSharedFence);
    if (!host->gfx_shared_fence(owner, fsr::inputFence, &inputFence) ||
        !host->gfx_shared_fence(owner, fsr::outputFence, &outputFence) ||
        !inputFence.fence || !outputFence.fence) return AwaitResources();
    MmlSharedTexture textures[fsr::TextureCount]{};
    for (unsigned i = 0; i < fsr::TextureCount; ++i) {
        auto &texture = textures[i];
        texture.size = sizeof texture;
        const bool output = i == fsr::Output;
        if (!host->gfx_shared_texture(owner, fsr::names[i], &texture) ||
            texture.width != (output ? f->width : ready.width) ||
            texture.height != (output ? f->height : ready.height) || !texture.texture || !texture.srv) return AwaitResources();
    }
    fsr::Ready current{};
    if (host->channel_read(readyChannel, &current, sizeof current, nullptr) != sizeof current ||
        current.id != ready.id || current.backend != ready.backend) return AwaitResources();
    resourcesLostAt = {};
    if (activeBackend != ready.backend) {
        activeBackend = ready.backend;
        pending = 0;
        result = {};
        for (auto &view : graphics.input) view.Reset();
        NativeSize();
    }
    if (!motionAsked) {
        if (!host->gfx_jitter(owner, 1, 0, 0)) return Fail("another mod owns camera jitter");
        motionAsked = true;
        if (!host->gfx_motion(owner, 1)) return Fail("motion vectors are unavailable");
        setupAt = Clock::now();
        state = "warming up";
        return 0;
    }
    auto *out = static_cast<ID3D11Fence *>(outputFence.fence);
    // Cold shader creation can take longer than the active-frame budget. Keep
    // drawing the native, unjittered scene until the first GPU job has finished.
    if (!primed && (pending || (result.id && result.setup == setup.id))) {
        if (Clock::now() - setupAt > std::chrono::seconds(10)) return Fail("the first dispatch timed out");
        if (pending && !ReadResult()) return 0;
        const uint64_t completed = out->GetCompletedValue();
        if (result.status || completed == UINT64_MAX) return Fail("the first dispatch failed");
        if (completed < result.id) return 0;
        if (!host->gfx_upscale(owner, ready.width, ready.height, Upscale, nullptr))
            return Fail("could not select the render size");
        primed = true;
        setupAt = Clock::now();
        QueueJitter();
        return 0;
    }
    const bool sized = primed ? f->render_width == ready.width && f->render_height == ready.height
                              : f->render_width >= ready.width && f->render_height >= ready.height;
    if (!sized || !f->motion) {
        if (Clock::now() - setupAt > std::chrono::seconds(2))
            return Fail("the graphics bridge did not supply the render size and motion vectors");
        resetHistory = true;
        if (primed) QueueJitter();
        return 0;
    }
    if (pending && !ReadResult()) {
        resetHistory = true;
        ++missed;
        if (Clock::now() - lastFrame > std::chrono::milliseconds(250)) return Fail("the backend stopped acknowledging frames");
        QueueJitter();
        return 0;
    }
    if (result.setup == setup.id && result.status) return Fail("the AMD SDK did not submit the frame");

    const float a = f->k->depth_proj[0], b = f->k->depth_proj[1];
    if (!a || a == 1 || !f->k->proj[1] || !std::isfinite(f->jitter[0]) || !std::isfinite(f->jitter[1])) {
        resetHistory = true;
        if (primed) QueueJitter();
        return 0;
    }
    const float nearZ = -b / a;
    const float farZ = -b / (a - 1);
    const float fovY = 2 * std::atan(1 / std::abs(f->k->proj[1]));
    if (!(nearZ > 0 && farZ > nearZ && std::isfinite(farZ) && fovY > 0 && fovY < 3.14f)) {
        resetHistory = true;
        if (primed) QueueJitter();
        return 0;
    }
    if (!graphics.Inputs(static_cast<ID3D11Device *>(f->device), textures)) return Fail("could not open the frame textures");

    auto *in = static_cast<ID3D11Fence *>(inputFence.fence);
    auto *context = graphics.context4.Get();
    const uint64_t id = ++sequence;
    // A previous acknowledgement guarantees the output signal was queued.
    // Its input is still in use until that signal completes.
    if (result.id && result.setup == setup.id && FAILED(context->Wait(out, result.id)))
        return Fail("could not reuse the shared frame");
    ID3D11RenderTargetView *targets[] = {graphics.input[0].Get(), graphics.input[1].Get(), graphics.input[2].Get()};
    D3D11_VIEWPORT viewport{0, 0, float(ready.width), float(ready.height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->OMSetRenderTargets(fsr::Output, targets, nullptr);
    context->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context->PSSetShader(graphics.prepare.Get(), nullptr, 0);
    context->Draw(3, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    if (FAILED(context->Signal(in, id))) return Fail("could not signal the shared input");
    context->Flush();

    const auto now = Clock::now();
    const float delta = std::chrono::duration<float, std::milli>(now - lastFrame).count();
    float travelSquared = 0, alignment = 0;
    for (unsigned i = 0; i < 3; ++i) {
        const float distance = f->k->eye[i] - eye[i];
        travelSquared += distance * distance;
        alignment += f->k->fwd[i] * direction[i];
        eye[i] = f->k->eye[i];
        direction[i] = f->k->fwd[i];
    }
    const bool reset = resetHistory || delta > 250 || travelSquared > 25 ||
                       alignment < 0.5f || std::abs(previousFov - fovY) > 0.1f;
    previousFov = fovY;
    lastFrame = now;
    const fsr::Frame frame{id, setup.id, activeBackend, f->jitter[0], f->jitter[1], std::clamp(delta, 1.0f, 250.0f),
                           sharpness, nearZ, farZ, fovY, reset ? 1u : 0u};
    pending = id;
    if (!host->channel_write(frameChannel, &frame, sizeof frame)) return Fail("could not send the input frame");
    // The warm-up uses an in-bounds subrectangle of a full-size frame. Never
    // composite it or reuse its history for the first real low-resolution frame.
    if (!primed) return 0;
    const bool submitted = AwaitSubmission(delta);
    QueueJitter();
    if (!submitted) {
        resetHistory = true;
        ++missed;
        return 0;
    }
    if (result.status || FAILED(context->Wait(out, id))) return Fail("the AMD SDK could not complete the dispatch");

    viewport.Width = float(f->width);
    viewport.Height = float(f->height);
    auto *target = static_cast<ID3D11RenderTargetView *>(f->target);
    auto *source = static_cast<ID3D11ShaderResourceView *>(textures[fsr::Output].srv);
    context->RSSetViewports(1, &viewport);
    context->OMSetRenderTargets(1, &target, nullptr);
    context->PSSetShaderResources(1, 1, &source);
    context->PSSetShader(graphics.composite.Get(), nullptr, 0);
    context->Draw(3, 0);
    resetHistory = false;
    resets += reset;
    ++drawn;
    composited = true;
    if (logNextFrame) {
        logNextFrame = false;
        host->log(owner, MML_LOG_INFO,
                  "FSR first composite provider=%s preset=%u render=%ux%u display=%ux%u reset=%u setup=%llu",
                  ready.provider, preset, ready.width, ready.height, setup.width, setup.height, frame.reset, setup.id);
    }
    state = "active";
    return 1;
}

void ApplyQuality(unsigned mode) {
    const double amount = host->config_number(owner, "sharpness", 0.2);
    sharpness = std::isfinite(amount) ? static_cast<float>(std::clamp(amount, 0.0, 1.0)) : 0.2f;
    const auto version = fsr::versionChoice(host->config_number(owner, "fsr_version", 0));
    if (preset != mode || version != requestedVersion || failed) {
        requestedVersion = version;
        Stop();
        setup.width = 0;
        failed = waitingForSetup = false;
        preset = mode;
    }
    if (preset) Claim();
    else {
        ReleaseBackend();
        state = "off";
    }
}

#ifndef MML_ANTIALIASING_COMBINED
void ReadSettings() {
    const double requested = host->config_number(owner, "preset", 2);
    ApplyQuality(std::isfinite(requested) ? static_cast<unsigned>(std::lround(std::clamp(requested, 0.0, 5.0))) : 2);
}
#endif

void OnEvent(const MmlEvent *event, void *) {
    switch (event->type) {
#ifndef MML_ANTIALIASING_COMBINED
    case MML_EVENT_CONFIG_CHANGED: ReadSettings(); break;
#endif
    case MML_EVENT_RENDER_END: Claim(); break;
    case MML_EVENT_DEVICE_RESET_BEGIN:
        if (preset) {
            NativeSize();
            graphics = {};
        }
        break;
    case MML_EVENT_MISSION_CLOSE:
        if (drawn != loggedFrames || missed != loggedMisses || ackTimeouts != loggedTimeouts) {
            host->log(owner, MML_LOG_INFO,
                      "FSR since last close frames=%llu missed=%llu timeouts=%llu",
                      drawn - loggedFrames, missed - loggedMisses, ackTimeouts - loggedTimeouts);
            loggedFrames = drawn;
            loggedMisses = missed;
            loggedTimeouts = ackTimeouts;
        }
        [[fallthrough]];
    case MML_EVENT_MISSION_LOADED:
    case MML_EVENT_GAME_LOADED:
    case MML_EVENT_DEVICE_RESET_END:
        // A mission load can outlast the normal submission budget. Keep
        // outstanding ownership and restart the clock.
        logNextFrame = true;
        resetHistory = true;
        phase = 0;
        lastFrame = Clock::now();
        if (motionAsked) setupAt = lastFrame;
        resourcesLostAt = {};
        break;
    default: break;
    }
}

int Status(const char *, MmlReply *reply, void *) {
    char json[768];
    std::snprintf(json, sizeof json,
                  R"({"state":"%s","preset":%u,"fsr_version":%u,"provider":"%s","render":[%u,%u],"display":[%u,%u],"frames":%llu,"missed":%llu,"history_resets":%llu,"ack_budget_ms":%u,"ack_max_us":%llu,"submit_max_us":%u,"ack_over_5ms":%llu,"ack_timeouts":%llu})",
                  state, preset, requestedVersion, ready.id == setup.id && !ready.status ? ready.provider : "", ready.width, ready.height,
                  setup.width, setup.height, drawn, missed, resets, ackBudgetMs, ackMaxUs, submitMaxUs, ackOver5Ms, ackTimeouts);
    host->reply_append(reply, json, size_t(-1));
    return 0;
}
int Load(const MmlHost *api, MmlMod *mod) {
    if (!MML_HAS(api, gfx_motion) || !MML_HAS(api, gfx_jitter) || !MML_HAS(api, gfx_upscale) || !MML_HAS(api, gfx_shared_fence) || !MML_HAS(api, channel_wait)) return 1;
    setupChannel = api->channel_open(mod, "setup", sizeof(fsr::Setup));
    readyChannel = api->channel_open(mod, "ready", sizeof(fsr::Ready));
    frameChannel = api->channel_open(mod, "frame", sizeof(fsr::Frame));
    resultChannel = api->channel_open(mod, "result", sizeof(fsr::Result));
    if (!setupChannel || !readyChannel || !frameChannel || !resultChannel) return 1;
    host = api;
    owner = mod;
    LARGE_INTEGER ticks;
    QueryPerformanceCounter(&ticks);
    sequence = ticks.QuadPart;
    for (auto event : {MML_EVENT_RENDER_END, MML_EVENT_MISSION_CLOSE,
                       MML_EVENT_MISSION_LOADED, MML_EVENT_GAME_LOADED, MML_EVENT_DEVICE_RESET_BEGIN,
                       MML_EVENT_DEVICE_RESET_END}) host->subscribe(mod, event, OnEvent, nullptr);
#ifdef MML_ANTIALIASING_COMBINED
    host->command(mod, "fsr_state", "{} -> FSR provider, preset, resolutions and submitted frames", Status, nullptr);
#else
    host->subscribe(mod, MML_EVENT_CONFIG_CHANGED, OnEvent, nullptr);
    host->command(mod, "state", "{} -> FSR provider, preset, resolutions and submitted frames", Status, nullptr);
    ReadSettings();
#endif
    return 0;
}

void Unload() {
    if (host && preset) Stop();
    graphics = {};
}
}

#ifdef MML_ANTIALIASING_COMBINED
int antialiasing::LoadFsr(const MmlHost *api, MmlMod *mod) { return Load(api, mod); }
void antialiasing::ConfigureFsr(unsigned quality) { ApplyQuality(quality); }
antialiasing::Availability antialiasing::FsrStatus() {
    if (failed) return Availability::Failed;
    if (!preset) return Availability::Unknown;
    if (!holdsUpscaler && !waitingForSetup) return Availability::Occupied;
    return primed && composited && ready.id == setup.id ? Availability::Ready : Availability::Starting;
}
void antialiasing::UnloadFsr() { Unload(); }
#else
MML_EXPORT uint32_t mml_mod_api(void) { return MML_API_VERSION; }
MML_EXPORT int mml_mod_load(const MmlHost *api, MmlMod *mod) { return Load(api, mod); }
MML_EXPORT void mml_mod_unload(MmlMod *) { Unload(); }
#endif
