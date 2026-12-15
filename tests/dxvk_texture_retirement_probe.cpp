// Live test for bounded retirement of native textures observed through the loader SDK.
#include "mml/mml.h"
#include "json.hpp"
#include <windows.h>
#include <d3d9.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>

MIDL_INTERFACE("b70b91fc-1b8c-4980-9da2-b184fcb5205b")
IMmlD3D9TextureTrial : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE ReleaseImage() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetImageState(UINT64 *, UINT64 *, BOOL *) = 0;
    virtual HRESULT STDMETHODCALLTYPE ScheduleRelease() = 0;
    virtual HRESULT STDMETHODCALLTYPE PollRelease() = 0;
    virtual void STDMETHODCALLTYPE CancelRelease() = 0;
    virtual UINT64 STDMETHODCALLTYPE GetAuditId() = 0;
};

namespace {
using Json = nlohmann::json;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using Texture = IDirect3DBaseTexture9;
struct Candidate {
    ComPtr<Texture> texture;
    ComPtr<IMmlD3D9TextureTrial> trial;
    uint64_t id = 0, bytes = 0;
    bool pending = false, detached = false, restored = false;
};
const MmlHost *host;
MmlMod *owner;
std::unordered_map<Texture *, ComPtr<Texture>> destination;
std::unordered_set<Texture *> origin;
std::vector<Candidate> selected;
ComPtr<IDirect3DQuery9> completion;
enum class Observe { Off, Destination, Origin } observe;
bool watching = false, recover = false, issued = false, fenceReady = false, error = false;
unsigned polls = 0, cancelled = 0;
uint64_t usedBefore = 0, usedAfter = 0, lastRecoveryClock = 0, completedClock = 0;
uint32_t maxPollUs = 0, maxUploadUs = 0;
struct Pose { uint64_t clock; MmlVec3 eye, forward; float far_z, fov_x, fov_y; };
std::vector<Pose> poses;
uint32_t different = 0, managed = 0, interfaces = 0, identified = 0, accepted = 0;
struct Route {
    MmlVec3 start, end;
    float startYaw, endYaw, pitch, radius;
    unsigned frames, step = 0;
    bool running = false;
};
Route route{};
bool routeSet = false;
uint64_t requestedClock = 0;

uint64_t Tick() {
    LARGE_INTEGER time;
    QueryPerformanceCounter(&time);
    return static_cast<uint64_t>(time.QuadPart);
}

uint32_t Microseconds(Clock::time_point begin) {
    return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - begin).count());
}

void ObserveDraw(const MmlSceneDraw *draw, void *) {
    if (observe == Observe::Off || draw->view || (draw->flags & MML_SCENE_DRAW_COLLECTION) ||
        draw->stage_stride < sizeof(MmlSceneTextureStage)) return;
    for (unsigned index = 0; index < 2; ++index) {
        const auto *stage = reinterpret_cast<const MmlSceneTextureStage *>(
            reinterpret_cast<const char *>(draw->stages) + index * draw->stage_stride);
        auto *texture = static_cast<Texture *>(stage->texture);
        if (!texture) continue;
        if (observe == Observe::Origin) origin.insert(texture);
        else if (index == 0 && draw->kind == 1 && stage->color_op > D3DTOP_DISABLE)
            destination.try_emplace(texture, texture);
    }
}

bool KnownFormat(D3DFORMAT format) {
    return format == D3DFMT_DXT1 || format == D3DFMT_DXT3 || format == D3DFMT_DXT5 ||
           format == D3DFMT_A8R8G8B8 || format == D3DFMT_X8R8G8B8;
}

void Arm(uint64_t budget, size_t maxTextures) {
    std::vector<Candidate> choices;
    for (const auto &[texture, ref] : destination) {
        if (origin.contains(texture) || texture->GetType() != D3DRTYPE_TEXTURE) continue;
        ++different;
        ComPtr<IDirect3DTexture9> image;
        if (FAILED(ref.As(&image))) continue;
        D3DSURFACE_DESC info{};
        if (FAILED(image->GetLevelDesc(0, &info)) || info.Pool != D3DPOOL_MANAGED ||
            info.Usage || !KnownFormat(info.Format)) continue;
        ++managed;
        Candidate candidate;
        if (FAILED(ref.As(&candidate.trial))) continue;
        ++interfaces;
        candidate.id = candidate.trial->GetAuditId();
        UINT64 used = 0;
        BOOL missing = FALSE;
        if (!candidate.id || FAILED(candidate.trial->GetImageState(&candidate.bytes, &used, &missing)) ||
            missing || !candidate.bytes || candidate.bytes > budget) continue;
        ++identified;
        candidate.texture = ref;
        choices.push_back(std::move(candidate));
    }
    std::sort(choices.begin(), choices.end(), [](const Candidate &a, const Candidate &b) {
        if (a.bytes != b.bytes) return a.bytes > b.bytes;
        return a.id < b.id;
    });
    for (auto &candidate : choices) {
        if (selected.size() == maxTextures) break;
        if (candidate.bytes > budget || FAILED(candidate.trial->ScheduleRelease())) continue;
        ++accepted;
        UINT64 bytes = 0, used = 0;
        BOOL missing = FALSE;
        candidate.trial->GetImageState(&bytes, &used, &missing);
        if (selected.empty()) usedBefore = used;
        candidate.pending = true;
        budget -= candidate.bytes;
        selected.push_back(std::move(candidate));
    }
}

void Frame(const MmlEvent *, void *) {
    if (selected.empty()) return;
    if (issued && !fenceReady) {
        const auto status = completion->GetData(nullptr, 0, 0);
        error |= FAILED(status);
        if (status == S_OK) {
            fenceReady = true;
            completedClock = Tick();
        }
    }
    for (auto &candidate : selected) {
        if (!candidate.pending) continue;
        const auto begin = Clock::now();
        const auto status = candidate.trial->PollRelease();
        maxPollUs = (std::max)(maxPollUs, Microseconds(begin));
        ++polls;
        if (status == S_FALSE) continue;
        candidate.pending = false;
        if (FAILED(status)) {
            ++cancelled;
            continue;
        }
        UINT64 bytes = 0, used = 0;
        BOOL missing = FALSE;
        if (FAILED(candidate.trial->GetImageState(&bytes, &used, &missing)) || bytes || !missing) {
            error = true;
            continue;
        }
        candidate.detached = true;
        usedAfter = used;
    }
    if (!recover || issued || error) return;
    auto next = std::find_if(selected.begin(), selected.end(),
        [](const Candidate &item) { return item.detached && !item.restored; });
    if (next != selected.end()) {
        const auto begin = Clock::now();
        next->texture->PreLoad();
        maxUploadUs = (std::max)(maxUploadUs, Microseconds(begin));
        UINT64 bytes = 0, used = 0;
        BOOL incomplete = TRUE;
        if (FAILED(next->trial->GetImageState(&bytes, &used, &incomplete)) || incomplete || bytes != next->bytes)
            error = true;
        else {
            next->restored = true;
            lastRecoveryClock = Tick();
        }
    }
    if (error || std::any_of(selected.begin(), selected.end(),
        [](const Candidate &item) { return item.detached && !item.restored; })) return;
    auto *device = static_cast<IDirect3DDevice9 *>(host->render_device(9));
    if (!device || FAILED(device->CreateQuery(D3DQUERYTYPE_EVENT, completion.GetAddressOf())) ||
        FAILED(completion->Issue(D3DISSUE_END))) {
        error = true;
        return;
    }
    issued = true;
}

void View(const MmlEvent *event, void *) {
    if (!watching || !event->world || poses.size() >= 512) return;
    MmlRenderCamera camera{};
    camera.size = sizeof(camera);
    if (!host->render_camera(&camera)) return;
    poses.push_back({Tick(), camera.eye, camera.fwd, camera.far_z, camera.fov_x, camera.fov_y});
    if (!route.running || route.radius <= 0 || recover) return;
    const float dx = camera.eye.x - route.end.x;
    const float dz = camera.eye.z - route.end.z;
    if (dx * dx + dz * dz > route.radius * route.radius) return;
    // The trigger uses the drawn position. The next frame is never held for recovery.
    requestedClock = Tick();
    recover = true;
}

int MoveCamera(MmlViewCamera *camera, void *) {
    if (!routeSet) return 0;
    if (route.running && route.step < route.frames) ++route.step;
    const float t = static_cast<float>(route.step) / static_cast<float>(route.frames);
    const float yaw = std::lerp(route.startYaw, route.endYaw, t);
    const float sy = std::sin(yaw), cy = std::cos(yaw);
    const float sp = std::sin(route.pitch), cp = std::cos(route.pitch);
    const float world[] = {
        cy, 0, -sy, 0,
        -sy * sp, cp, -cy * sp, 0,
        sy * cp, sp, cy * cp, 0,
        std::lerp(route.start.x, route.end.x, t), std::lerp(route.start.y, route.end.y, t),
        std::lerp(route.start.z, route.end.z, t), 1,
    };
    std::copy(std::begin(world), std::end(world), camera->world);
    return 1;
}

void Cleanup() {
    for (auto &candidate : selected) {
        candidate.trial->CancelRelease();
        if (candidate.detached && !candidate.restored) candidate.texture->PreLoad();
    }
    selected.clear();
    completion.Reset();
    destination.clear();
    origin.clear();
}

void ResetTrial() {
    Cleanup();
    observe = Observe::Off;
    routeSet = false;
    watching = recover = issued = fenceReady = error = false;
    polls = cancelled = different = managed = interfaces = identified = accepted = 0;
    usedBefore = usedAfter = lastRecoveryClock = completedClock = requestedClock = 0;
    maxPollUs = maxUploadUs = 0;
    poses.clear();
}

int Command(const char *args, MmlReply *reply, void *) {
    const auto request = Json::parse(args && *args ? args : "{}", nullptr, false);
    if (!request.is_object()) return 2;
    if (request.contains("audit")) {
        if (!MML_HAS(host, scene_texture_audit_read)) return 2;
        const auto &audit = request.at("audit");
        MmlTextureAuditSettings config{};
        if (!audit.is_null()) {
            config.size = sizeof(config);
            config.radius = audit.at("radius").get<float>();
            config.bytes_per_batch = audit.at("bytes").get<uint32_t>();
            config.retention_ms = audit.at("retention_ms").get<uint32_t>();
            config.upload_ms = audit.at("upload_ms").get<uint32_t>();
            config.flags = audit.value("flags", 0u);
            if (config.flags && (!MML_HAS(host, scene_texture_audit_features) ||
                (host->scene_texture_audit_features(owner) & config.flags) != config.flags)) return 2;
        }
        if (!host->scene_texture_audit(owner, audit.is_null() ? nullptr : &config)) return 2;
    }
    if (request.value("reset", false)) ResetTrial();
    if (request.contains("route")) {
        const auto &path = request.at("route");
        const auto start = path.at("start").get<std::array<float, 3>>();
        const auto end = path.at("end").get<std::array<float, 3>>();
        const auto frames = path.at("frames").get<unsigned>();
        if (!frames || frames > 480) return 2;
        route = {{start[0], start[1], start[2]}, {end[0], end[1], end[2]},
            path.at("start_yaw").get<float>(), path.at("end_yaw").get<float>(),
            path.at("pitch").get<float>(), path.value("radius", 0.f), frames};
        routeSet = true;
    }
    if (request.value("go", false)) {
        if (!routeSet || route.running) return 2;
        route.running = true;
        poses.clear();
        watching = true;
    }
    if (request.contains("observe")) {
        const auto phase = request.at("observe").get<std::string>();
        if (phase == "destination") {
            destination.clear();
            observe = Observe::Destination;
        } else if (phase == "origin") {
            origin.clear();
            observe = Observe::Origin;
        } else if (phase == "off") observe = Observe::Off;
        else return 2;
    }
    if (request.contains("arm")) {
        if (!selected.empty()) return 2;
        const uint64_t budget = request.at("arm").get<uint64_t>();
        const bool extended = request.value("extended", false);
        if (!budget || budget > (extended ? 64 : 8) * 1024ull * 1024) return 2;
        Arm(budget, extended ? 24 : 4);
    }
    if (request.value("recover", false))
        recover = true;
    Json emitted = Json::array();
    if (request.contains("watch")) {
        watching = request.at("watch").get<bool>();
        if (watching) poses.clear();
        else {
            for (const auto &pose : poses)
                emitted.push_back({{"clock", pose.clock}, {"eye", {pose.eye.x, pose.eye.y, pose.eye.z}},
                    {"forward", {pose.forward.x, pose.forward.y, pose.forward.z}},
                    {"far_z", pose.far_z}, {"fov_x", pose.fov_x}, {"fov_y", pose.fov_y}});
        }
    }
    auto entries = Json::array();
    for (const auto &item : selected)
        entries.push_back({{"id", item.id}, {"bytes", item.bytes}, {"pending", item.pending},
            {"detached", item.detached}, {"restored", item.restored}});
    Json response{{"destination", destination.size()}, {"origin", origin.size()},
        {"different", different}, {"managed", managed}, {"interfaces", interfaces},
        {"identified", identified}, {"accepted", accepted},
        {"selected", entries}, {"polls", polls}, {"cancelled", cancelled},
        {"used_before", usedBefore}, {"used_after", usedAfter}, {"max_poll_us", maxPollUs},
        {"max_upload_us", maxUploadUs}, {"last_recovery_clock", lastRecoveryClock},
        {"fence_ready", fenceReady}, {"completed_clock", completedClock}, {"requested_clock", requestedClock},
        {"route_step", route.step},
        {"error", error}, {"views", emitted}};
    if (request.value("audit_read", false)) {
        if (!MML_HAS(host, scene_texture_audit_read)) return 2;
        MmlTextureAuditEvent transitions[256];
        uint64_t dropped = 0;
        const auto count = host->scene_texture_audit_read(owner, transitions, 256, &dropped);
        auto events = Json::array();
        for (uint32_t i = 0; i < count; ++i) {
            const auto &event = transitions[i];
            events.push_back({event.qpc, event.texture, event.reserved_bytes, event.kind});
        }
        MmlTexturePrefetchState state{};
        state.size = sizeof(state);
        const bool active = host->scene_texture_prefetch_state(owner, &state) != 0;
        response["audit"] = {{"active", active}, {"taken", count}, {"dropped", dropped}, {"events", events},
            {"active_blocks", state.active_blocks}, {"scanned_blocks", state.scanned_blocks},
            {"indexed", state.textures}, {"submitted_bytes", state.submitted_bytes}};
    }
    const auto body = response.dump();
    host->reply_append(reply, body.data(), body.size());
    return 0;
}
}

MML_EXPORT int mml_mod_load(const MmlHost *api, MmlMod *mod) {
    host = api;
    owner = mod;
    if (!MML_HAS(host, scene_draw_observe) || !host->scene_draw_observe(owner, ObserveDraw, nullptr)) return 1;
    if (!MML_HAS(host, camera_provider) ||
        !host->camera_provider(owner, std::numeric_limits<int>::max(), MoveCamera, nullptr)) return 1;
    host->command(owner, "trial", "Retire a bounded set of SDK-observed native textures", Command, nullptr);
    host->subscribe(owner, MML_EVENT_FRAME, Frame, nullptr);
    host->subscribe(owner, MML_EVENT_RENDER_WORLD, View, nullptr);
    return 0;
}

MML_EXPORT void mml_mod_unload() {
    Cleanup();
}
