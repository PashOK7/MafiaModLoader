// The game's own camera logic (mml.h game_camera, game_camera_mode, game_camera_fov; docs/MODDING.md "The game's
// camera"). After st0rm94's structs/camera.md, each field read in both builds' code (game_build.h gameCamera).
//
// G_Camera is the camera manager inside C_game: every frame its Tick places the I3D_camera it drives (+0x04) by its
// mode (+0x10), following the player (+0x08) or his car (+0x0C). A mode is switched by the game's own SetMode (End,
// the mode, Begin), as the camera-change key does; the game then drives the new mode as its own. Only the modes the
// player's state allows are offered: on foot behind him or from his eyes, in a vehicle the six its key cycles
// through; the others (the scope, a dialogue, a death, a lock, a race) belong to what sets them.
//
// The field of view is the I3D_camera's (+0x140, the near pass' +0x14C), set by its own setters (SetFOV +0x50,
// SetNearFOV +0x54); the game changes it only at a few moments (a mode pushed and popped, a dialogue's camera, the
// scope), so a held value is set again at the next frame whenever the camera has another, and the game's own value
// (kept at the first change) is given back when the holder lets go.
//
// The car it follows is the game's SetCar (End, +0x0C, the mode it last used in a vehicle, Begin): what getting into
// a car does for the player, and what the race's cameras do for the other racers. Given any car, the game's own
// camera goes behind it (a driven car watched as the player would see his own; a car the game draws does not
// sleep); the player's own car again (or none) gives it back. The game takes it back itself when the player gets
// into or out of a car; a followed car destroyed gives it back first (GameCameraActorGone).
//
// Bridge method (game thread): camera.game {mode, fov (null: the game's back), follow (a car, a person in one;
// "player" or null: back)}.
#include "host.h"
#include <cmath>
#include <cstring>
#include "json.hpp"
#ifdef MML_ENGINE_PORT
#include "../ports/scene.h"
#include "../ports/services.h"
#include "mml/engine_camera.h"
#else
#include "mml/game/game_build.h"
#include "mml/game/game.h"
#endif

using json = nlohmann::json;

namespace host {
#ifdef MML_ENGINE_PORT
bool EngineGameCameraReady() {
    const auto *b = engine::world.game_camera;
    const auto *c = engine::world.camera;
    return b && b->size >= sizeof *b && b->manager && b->records && b->set_mode && b->set_car &&
           c && c->size >= sizeof *c && c->params;
}
#endif
namespace {

// G_Camera starts with its four native pointers in each ABI. Lens parameters
// are four consecutive floats in the concrete I3D_camera of that build.
constexpr int kCamI3D = sizeof(void *), kCamCar = 3 * sizeof(void *), kCamMode = 4 * sizeof(void *);
constexpr int kVtSetFov = 20 * sizeof(void *), kVtSetNearFov = 21 * sizeof(void *);
int Lens() {
#ifdef MML_ENGINE_PORT
    return static_cast<int>(engine::world.camera->params);
#else
    return 0x140;
#endif
}
constexpr int kRecord = 0x44, kRecordName = 0x30, kRecords = 17;
constexpr int kActorPlayer = 2;   // the player's actor type (C_player)

using SetModeFn = void *(__fastcall *)(void *camera, void *edx, unsigned mode, char begin);
using SetCarFn = void(__fastcall *)(void *camera, void *edx, void *car);
using SetFloatFn = void(__stdcall *)(void *cam, float v);

MmlMod *g_fovOwner;        // the holder of the field of view (kLoaderOwner: the bridge's)
float g_fov;               // held
float g_gameFov, g_gameNearFov;   // the game's own, kept at the first change
bool g_haveGame;
void *g_followed;          // a car the bridge set the camera on (not the player's own)

template <class T> T &At(void *p, int off) { return *reinterpret_cast<T *>(static_cast<uint8_t *>(p) + off); }

void *Manager() {
#ifdef MML_ENGINE_PORT
    if (!engine::ready() || !EngineGameCameraReady()) return nullptr;
    auto *g = engine::world.game();
    return g ? engine::world.game_camera->manager(g) : nullptr;
#else
    if (!game::g_exe || !game::Exe().cameraSetMode) return nullptr;
    void *g = game::Game();
    return g ? static_cast<uint8_t *>(g) + game::Exe().gameCamera : nullptr;
#endif
}
int ActorType(void *a) {
#ifdef MML_ENGINE_PORT
    return engine::world.type(a);
#else
    return At<int>(a, game::kActorType);
#endif
}
void *Vehicle(void *a) {
#ifdef MML_ENGINE_PORT
    return engine::world.vehicle(a);
#else
    return At<void *>(a, game::kHumanVehicle);
#endif
}
void *I3D(void *m) { return m ? At<void *>(m, kCamI3D) : nullptr; }

bool OnFoot(int mode) { return mode == 1 || mode == 3; }
bool InCar(int mode) { return mode == 7 || mode == 8 || mode == 9 || mode == 12 || mode == 13 || mode == 14; }

void ModeName(int mode, char out[16]) {
    out[0] = 0;
#ifdef MML_ENGINE_PORT
    const auto *t = static_cast<const uint8_t *>(engine::world.game_camera->records);
#else
    const uint8_t *t = reinterpret_cast<const uint8_t *>(game::Exe().cameraModeTable);
#endif
    for (int i = 0; i < kRecords; i++)
        if (*reinterpret_cast<const int *>(t + i * kRecord) == mode) {
            memcpy(out, t + i * kRecord + kRecordName, 15);
            out[15] = 0;
            return;
        }
}

bool Read(MmlGameCamera *out) {
    void *m = Manager();
    void *cam = I3D(m);
    if (!m || !cam) return false;
    out->mode = At<int>(m, kCamMode);
    ModeName(out->mode, out->mode_name);
    out->car = At<void *>(m, kCamCar);
    out->fov = At<float>(cam, Lens());
    out->near_z = At<float>(cam, Lens() + 4);
    out->far_z = At<float>(cam, Lens() + 8);
    out->fov_held = g_fovOwner ? 1 : 0;
    return true;
}
DWORD SafeRead(MmlGameCamera *out, bool *ok) {
    __try { *ok = Read(out); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { *ok = false; return GetExceptionCode(); }
}

bool SetMode(int mode, std::string *why) {
    void *m = Manager();
    if (!m || !I3D(m)) { *why = "no mission (no game camera)"; return false; }
    int now = At<int>(m, kCamMode);
    bool car = At<void *>(m, kCamCar) != nullptr;
    if (!(OnFoot(now) && OnFoot(mode) && !car) && !(InCar(now) && InCar(mode) && car)) {
        char a[16], b[16];
        ModeName(now, a);
        ModeName(mode, b);
        *why = "the camera is in mode " + std::to_string(now) + (a[0] ? std::string(" (") + a + ")" : "") + ": it can go to " +
               (InCar(now) ? "7, 8, 9, 12, 13, 14 (in a vehicle)" : OnFoot(now) ? "1, 3 (on foot)" : "none of the modes offered now (the game's own)");
        return false;
    }
#ifdef MML_ENGINE_PORT
    engine::world.game_camera->set_mode(m, static_cast<unsigned>(mode), 1);
#else
    reinterpret_cast<SetModeFn>(game::Exe().cameraSetMode)(m, nullptr, static_cast<unsigned>(mode), 1);
#endif
    return true;
}
DWORD SafeSetMode(int mode, std::string *why, bool *ok) {
    __try { *ok = SetMode(mode, why); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { *ok = false; return GetExceptionCode(); }
}

void PutFov(void *cam, float fov, float nearFov) {
    (*reinterpret_cast<SetFloatFn *>(*reinterpret_cast<uint8_t **>(cam) + kVtSetFov))(cam, fov);
    (*reinterpret_cast<SetFloatFn *>(*reinterpret_cast<uint8_t **>(cam) + kVtSetNearFov))(cam, nearFov);
}

bool SetFov(MmlMod *owner, float fov, std::string *why) {
    void *cam = I3D(Manager());
    if (fov == 0) {   // the game's back
        if (g_fovOwner && g_fovOwner != owner) { *why = "another mod holds the field of view"; return false; }
        const bool restore = g_fovOwner && cam && g_haveGame;
        g_fovOwner = nullptr;
        g_haveGame = false;
        if (restore) PutFov(cam, g_gameFov, g_gameNearFov); // native correction sees the released ownership
        return true;
    }
    if (!(fov >= 0.1f && fov <= 3.0f)) { *why = "a field of view of 0.1..3.0 radians (0: the game's)"; return false; }
    if (!cam) { *why = "no mission (no game camera)"; return false; }
    if (!g_haveGame) {
        g_gameFov = At<float>(cam, Lens());
        g_gameNearFov = At<float>(cam, Lens() + 12);
        g_haveGame = true;
    }
    g_fovOwner = owner;
    g_fov = fov;
    PutFov(cam, fov, fov);
    return true;
}
DWORD SafeSetFov(MmlMod *owner, float fov, std::string *why, bool *ok) {
    __try { *ok = SetFov(owner, fov, why); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { *ok = false; return GetExceptionCode(); }
}

void Hold() {
    if (!g_fovOwner) return;
    void *cam = I3D(Manager());
    if (cam && !g_haveGame) {
        g_gameFov = At<float>(cam, Lens());
        g_gameNearFov = At<float>(cam, Lens() + 12);
        g_haveGame = true;
    }
    if (cam && (At<float>(cam, Lens()) != g_fov || At<float>(cam, Lens() + 12) != g_fov)) PutFov(cam, g_fov, g_fov);
}
DWORD SafeHold() { __try { Hold(); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); } }

// The camera on a car (null: the player's own, or him on foot), by the game's SetCar.
bool Follow(void *car, std::string *why) {
    void *m = Manager();
#ifdef MML_ENGINE_PORT
    if (!m || !I3D(m)) { *why = "no mission (no game camera)"; return false; }
    void *me = engine::player();
    void *mine = me ? Vehicle(me) : nullptr;
    if (!car) car = mine;
    engine::world.game_camera->set_car(m, car);
#else
    if (!m || !I3D(m) || !game::Exe().cameraSetCar) { *why = "no mission (no game camera)"; return false; }
    void *mine = game::PlayerCar();
    if (!car) car = mine;
    reinterpret_cast<SetCarFn>(game::Exe().cameraSetCar)(m, nullptr, car);
#endif
    g_followed = car && car != mine ? car : nullptr;
    return true;
}
DWORD SafeFollow(void *car, std::string *why, bool *ok) {
    __try { *ok = Follow(car, why); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { *ok = false; return GetExceptionCode(); }
}
// Still on the car the bridge set (the game sets its own when the player gets into or out of a car)?
bool Following() {
    void *m = Manager();
    if (g_followed && (!m || At<void *>(m, kCamCar) != g_followed)) g_followed = nullptr;
    return g_followed != nullptr;
}

} // namespace

int GameCamera(MmlGameCamera *out) {
    if (!out) return 0;
    MmlGameCamera c{};
    c.size = sizeof c;
    bool ok = false;
    if (SafeRead(&c, &ok) || !ok) return 0;
    uint32_t size = out->size && out->size < sizeof c ? out->size : static_cast<uint32_t>(sizeof c);
    memcpy(out, &c, size);
    out->size = size;
    return 1;
}

int GameCameraMode(MmlMod *mod, int mode) {
    std::string why;
    bool ok = false;
    if (SafeSetMode(mode, &why, &ok)) why = "a fault in the game's SetMode";
    if (!ok) Log(MML_LOG_WARN, ModIdOf(mod), "game_camera_mode %d: %s", mode, why.c_str());
    return ok ? 1 : 0;
}

int GameCameraFov(MmlMod *mod, float fov) {
    std::string why;
    bool ok = false;
    if (SafeSetFov(mod, fov, &why, &ok)) why = "a fault in the camera's setters";
    if (!ok) Log(MML_LOG_WARN, ModIdOf(mod), "game_camera_fov %g: %s", fov, why.c_str());
    return ok ? 1 : 0;
}

void GameCameraFrame() { if (g_fovOwner) SafeHold(); }   // (render.cpp: before the world's drawing)

int GameCameraProjection(const void *camera) {
    __try {
        const void *native = I3D(Manager());
        if (!camera) camera = native;
        return (g_fovOwner && camera && camera == native ? MML_CAMERA_PROJECTION_FOV : 0) |
               (camera && ViewProjectionOwned(camera) ? MML_CAMERA_PROJECTION_EXACT : 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

void GameCameraModGone(MmlMod *mod) {
    if (g_fovOwner != mod) return;
    std::string why;
    bool ok = false;
    SafeSetFov(mod, 0, &why, &ok);
}

void GameCameraMissionClose() { g_haveGame = false; g_followed = nullptr; } // retain the live owner's request; capture the next camera's baseline

// A followed car destroyed (its destructor, before it runs): the camera back on the player. Its model may be gone
// already (world.remove unlinks it first), and End shows the followed car's model again through it (+0x68): the car
// is taken off the camera first, so End leaves it alone.
void GameCameraActorGone(void *actor) {
    if (!actor || actor != g_followed || !Following()) return;
    if (void *m = Manager()) At<void *>(m, kCamCar) = nullptr;
    std::string why;
    bool ok = false;
    if (DWORD ex = SafeFollow(nullptr, &why, &ok)) HWARN("camera.game: giving the camera back faulted (%08X)", static_cast<unsigned>(ex));
    g_followed = nullptr;
}

bool GameCameraMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (method != "camera.game") return false;
    *ok = false;
    json p = json::parse(paramsJson.empty() ? "null" : paramsJson, nullptr, false);
    if (!p.is_object()) p = json::object();
    std::string why;
    bool done = false;
    if (p.contains("mode")) {
        if (SafeSetMode(p["mode"].get<int>(), &why, &done)) why = "a fault in the game's SetMode";
        if (!done) { *reply = "camera.game mode: " + why; return true; }
    }
    if (p.contains("fov")) {
        float fov = p["fov"].is_number() ? p["fov"].get<float>() : 0.0f;
        if (SafeSetFov(kLoaderOwner, fov, &why, &done)) why = "a fault in the camera's setters";
        if (!done) { *reply = "camera.game fov: " + why; return true; }
    }
    if (p.contains("follow")) {
        // a car, a person in a car (his car); "player" or null: the camera back on the player
        void *car = nullptr;
        const json &f = p["follow"];
        if (f.is_string() && f.get<std::string>() != "player") {
            if (!ParseActor(f.get<std::string>(), &car, &why)) { *reply = "camera.game follow: " + why; return true; }
            int type = ActorType(car);
            if (type == kActorPlayer || type == MML_ACTOR_HUMAN) {
                car = Vehicle(car);
                if (!car || ActorType(car) != MML_ACTOR_CAR) {
                    *reply = "camera.game follow: he sits in no car (the camera follows a car; a person on foot: not yet)";
                    return true;
                }
            } else if (type != MML_ACTOR_CAR) {
                *reply = "camera.game follow: not a car (actor type " + std::to_string(type) + ")";
                return true;
            }
        } else if (!f.is_null() && !f.is_string()) {
            *reply = "camera.game follow: a car (\"car\", an address), a person in one, or \"player\" / null";
            return true;
        }
        if (SafeFollow(car, &why, &done)) why = "a fault in the game's SetCar";
        if (!done) { *reply = "camera.game follow: " + why; return true; }
    }
    MmlGameCamera c{};
    c.size = sizeof c;
    if (!GameCamera(&c)) { *reply = "camera.game: no mission (no game camera)"; return true; }
    char car[3 + 2 * sizeof(uintptr_t)];
    snprintf(car, sizeof car, "0x%0*llX", int(2 * sizeof(uintptr_t)),
             static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(c.car)));
    *reply = json{{"mode", c.mode}, {"mode_name", c.mode_name}, {"car", c.car ? json(car) : json(nullptr)}, {"fov", c.fov},
                  {"fov_degrees", std::round(c.fov * 57.29578f * 10) / 10}, {"near", c.near_z}, {"far", c.far_z},
                  {"fov_held_by", g_fovOwner ? (g_fovOwner == kLoaderOwner ? "the bridge" : ModIdOf(g_fovOwner)) : "none"},
                  {"following", Following() ? json(car) : json(nullptr)},
                  {"modes_now", InCar(c.mode) ? json::array({7, 8, 9, 12, 13, 14}) : OnFoot(c.mode) && !c.car ? json::array({1, 3}) : json::array()}}
                 .dump(-1, ' ', false, json::error_handler_t::replace);
    *ok = true;
    return true;
}

} // namespace host
