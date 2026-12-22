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
    char b[sizeof(void *) * 2 + 3];
    snprintf(b, sizeof b, "0x%p", reinterpret_cast<void *>(v));
    return b;
}
// A followed actor's place this frame: the eye and the point looked at from its model frame's world matrix (its
// rows its axes, normalized: a frame's own scale left out). False: it has no frame now.
bool FollowPose() {
    bool ok = false;
    auto f = [&] {
#ifdef MML_ENGINE_PORT
        float w[16];
        if (!engine::known(g_heldCam.follow, false) || !engine::matrix(engine::world.frame(g_heldCam.follow), w)) return;
#else
        void *frame = game::at<void *>(g_heldCam.follow, game::kActorFrame);
        if (!frame) return;
        const float *w = &game::at<float>(frame, game::kFrameWorld);
#endif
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
#ifndef MML_ENGINE_PORT
    RenderDistanceCamera(&c);
#endif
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
#ifndef MML_ENGINE_PORT
    CityFollowsCamera();   // (render.cpp: the city's blocks streamed around this eye, not the game camera's)
#endif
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
#ifdef MML_ENGINE_PORT
    g_heldCam = {};
    g_ovEyeAt = 0;
#endif
    CameraActionsClear(nullptr);
}

void FrameCameraBegin(void *scene) {
    if (g_framePut) return;
    g_activeProvider = nullptr;
    if (g_heldCam.on && static_cast<int>(g_heldCam.until - GetTickCount()) <= 0) g_heldCam.on = false;
    if (g_ov.fn && !ModAlive(g_ov.mod)) g_ov = Override{};
#ifdef MML_ENGINE_PORT
    if ((!g_ov.fn && !g_heldCam.on && g_providers.empty()) || !engine::ready() || !cameraReady()) return;
#else
    if ((!g_ov.fn && !g_heldCam.on && g_providers.empty()) || !game::g_ls3d || !game::g_exe) return;
    if (!EnsureHooks()) { g_ovLast = "skipped: " + g_hookWhy; return; }
#endif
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
#ifdef MML_ENGINE_PORT
    if (!out || !scene || !cameraReady()) return false;
#else
    if(!out||!scene||!game::g_ls3d)return false;
    if(!g_ls3d)g_ls3d=ModuleBase("LS3DF.dll");
#endif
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
#ifdef MML_ENGINE_PORT
    if (!EngineSupportsEvent(MML_EVENT_RENDER_WORLD) || !cameraReady() || (method == "camera.set" && !engine::ready())) {
        *ok = false;
        *reply = "no active scene camera binding";
        return true;
    }
#endif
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
    for (const Provider &provider : g_providers)
        out["providers"].push_back({{"mod", ModIdOf(provider.camera.mod)}, {"priority", provider.priority}});
    float o[3], d[3];
    if (RenderRay(400, 300, o, d)) {
        out["frame_camera"] = {{"eye", {o[0], o[1], o[2]}}, {"fwd", {d[0], d[1], d[2]}}};
    }
    *reply = out.dump(-1, ' ', false, json::error_handler_t::replace);
    return true;
}
