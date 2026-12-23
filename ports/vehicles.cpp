// Native cars. The binding supplies offsets from the compiled types or the
// reviewed x64 layout. Never retain a game object or a wheel across calls.
#include "scene.h"
#include "services.h"
#include "vehicle_support.h"
#include <algorithm>
#include <unordered_map>
#include <cmath>
#include <cstring>

namespace host {
namespace {
using namespace engine;
#include "car_state.inc"
#include "vehicle_step.inc"

template<typename T> T read(const void *p, unsigned off) {
    T value;
    std::memcpy(&value, static_cast<const unsigned char *>(p) + off, sizeof value);
    return value;
}
template<typename T> void write(void *p, unsigned off, const T &value) {
    std::memcpy(static_cast<unsigned char *>(p) + off, &value, sizeof value);
}

template<typename F> bool withCar(void *car, const F &fn) {
    if (!car || GetCurrentThreadId() != MainThread() || !EngineCarsReady() || !ready()) return false;
    bool ok = false;
    return attempt([&] {
        if (known(car, false) && world.type(car) == MML_ACTOR_CAR)
            ok = fn(static_cast<unsigned char *>(car) + world.cars->vehicle, *world.cars);
    }) && ok;
}

int wheelCount(void *v, const MmlEngineCars &l) {
    const int n = read<int>(v, l.vehWheelCount);
    return n >= 0 && n <= 32 ? n : 0;
}
void *wheelAt(void *v, const MmlEngineCars &l, int index) {
    if (index < 0 || index >= wheelCount(v, l)) return nullptr;
    void **list = read<void **>(v, l.vehWheels);
    return list ? list[index] : nullptr;
}

MmlWheelContact contact(void *w, const MmlEngineCars &l) {
    MmlWheelContact c{};
    c.size = sizeof c;
    c.material = -1;
    const unsigned flags = read<unsigned>(w, l.wheelFlags);
    if (flags & 0x40) c.flags |= MML_WHEEL_TOUCHED;
    if (flags & 0x40000000u) c.flags |= MML_WHEEL_DETACHED;
    if ((flags & 8) && !(c.flags & MML_WHEEL_DETACHED)) {
        c.flags |= MML_WHEEL_GROUNDED;
        int id = read<int>(w, l.wheelMaterial);
        if ((id <= 0 || id > 255) && l.material_for_row) {
            const int type = read<int>(w, l.wheelType), row = read<int>(w, l.wheelRow);
            if (type > 0 && row >= 0) id = l.material_for_row(type, row);
        }
        if (id > 0 && id <= 255) c.material = id;
        c.point = read<MmlVec3>(w, l.wheelPoint);
        c.normal = read<MmlVec3>(w, l.wheelNormal);
        c.velocity = read<MmlVec3>(w, l.wheelVelocity);
        c.rolling = read<MmlVec3>(w, l.wheelRolling);
        c.tire_force = read<MmlVec3>(w, l.wheelForce);
        c.suspension_force = read<float>(w, l.wheelSpring);
        c.slip_sine = read<float>(w, l.wheelSlip);
    }
    return c;
}

void writeBody(void *v, const MmlEngineCars &l, const MmlVehicleBody &b) {
    write(v, l.vehPos, b.pos);
    write(v, l.vehAxes, b.axes);
    write(v, l.vehTurn, b.turn);
    write(v, l.vehVelocity, b.velocity);
}
void readBody(unsigned char *v, const MmlEngineCars &l, MmlVehicleBody &body) {
    std::memcpy(body.pos, v + l.vehPos, sizeof body.pos);
    std::memcpy(body.axes, v + l.vehAxes, sizeof body.axes);
    std::memcpy(body.turn, v + l.vehTurn, sizeof body.turn);
    std::memcpy(body.velocity, v + l.vehVelocity, sizeof body.velocity);
}
} // namespace

bool EngineCarsReady() {
    const auto *l = engine::world.cars;
    return l && l->size >= offsetof(MmlEngineCars, vehBrake) && l->vehicle && l->vehWheels && l->vehWheelCount &&
           l->vehPos && l->vehAxes && l->vehVelocity && l->vehTurn && l->vehMass && l->vehRps && l->wheelFlags;
}
int VehicleBody(void *car, MmlVehicleBody *result, const MmlVehicleBody *update) {
    return withCar(car, [&](unsigned char *v, const auto &l) {
        if (update) {
            if (!Finite(*update)) return false;
            writeBody(v, l, *update);
        }
        if (result) readBody(v, l, *result);
        return true;
    });
}
GearboxNative GearboxAdapter() {
    const auto *l = world.cars;
    if (!EngineCarsReady() || l->size < sizeof *l) return {};
    return {l->player_drive, l->vehicle, l->vehAutomatic, l->vehClutchValue, l->set_gear, l->set_clutch};
}

int CarDriveState(void *car, MmlCarDriveState *state) {
    return withCar(car, [&](void *, const auto &l) {
        if (!state || state->size < sizeof *state) return false;
        *state = ReadDriveState(car, l, l.vehEffective, l.vehClutch);
        return true;
    });
}
int CarDynamics(void *car, MmlCarDynamics *state) {
    return withCar(car, [&](void *v, const auto &l) {
        if (!state || state->size < sizeof *state) return false;
        auto w = read<MmlVec3>(v, l.vehTurn);
        *state = {sizeof *state, read<MmlVec3>(v, l.vehCentre), read<MmlVec3>(v, l.vehVelocity),
                  {-w.x, -w.y, -w.z}, read<float>(v, l.vehMass)};
        return true;
    });
}
int CarAddVelocity(void *car, const MmlVec3 *linear, const MmlVec3 *angular) {
    return withCar(car, [&](void *v, const auto &l) {
        if (!linear && !angular) return false;
        auto vel = read<MmlVec3>(v, l.vehVelocity), turn = read<MmlVec3>(v, l.vehTurn);
        if (linear) vel = {vel.x + linear->x, vel.y + linear->y, vel.z + linear->z};
        if (angular) turn = {turn.x - angular->x, turn.y - angular->y, turn.z - angular->z};
        auto valid = [](MmlVec3 a) { return std::isfinite(a.x * a.x + a.y * a.y + a.z * a.z); };
        if (!valid(vel) || !valid(turn)) return false;
        write(v, l.vehVelocity, vel);
        write(v, l.vehTurn, turn);
        return true;
    });
}
int CarWheelIndex(void *car, void *visual) {
    int index = -1;
    return visual && withCar(car, [&](void *v, const auto &l) {
        for (int i = 0, n = wheelCount(v, l); i < n; ++i) {
            void *w = wheelAt(v, l, i);
            if (w && read<void *>(w, l.wheelFrame) == visual) { index = i; return true; }
        }
        return false;
    }) ? index : -1;
}
int CarWheelContact(void *car, int wheel, MmlWheelContact *out) {
    return withCar(car, [&](void *v, const auto &l) {
        if (!out || out->size < sizeof *out) return false;
        void *w = wheelAt(v, l, wheel);
        if (!w) return false;
        *out = contact(w, l);
        return true;
    });
}

bool EngineMoveReady() {
    const auto *l = world.cars;
    return EngineCarsReady() && l->size >= offsetof(MmlEngineCars, player_drive) && l->samples && l->vehRatios &&
           l->vehBrake && l->vehHandbrake && l->wheelMount && l->wheelHub && l->wheelRadius &&
           l->wheelFlat && l->wheelExtend && l->wheelCompress && l->wheelLong && l->wheelLateral;
}

bool EngineContactReady() {
    const auto *l = world.cars;
    return EngineCarsReady() && l->size >= offsetof(MmlEngineCars, player_drive) && l->contacts;
}

namespace {
#include "vehicle_sample.inc"

// Only the player's solve has a snapshot. Nested native moves still
// run normally and cannot overwrite a borrowed sample during dispatch.
NativeStep pending{};
void *solving, *driverCar;
void *DrivenCar() {
    auto *me = player();
    return me ? world.vehicle(me) : nullptr;
}
}

bool EngineMoveBegin(void *v, float dt) {
    if (!v || solving || !EngineMoveReady() || !(dt > 0) || !std::isfinite(dt)) return false;
    const auto &l = *world.cars;
    void *car = static_cast<unsigned char *>(v) - l.vehicle;
    bool valid = false;
    if (!attempt([&] {
        if (DrivenCar() != car || world.type(car) != MML_ACTOR_CAR) return;
        const int n = wheelCount(v, l);
        if (n <= 0 || n > MML_TELEMETRY_WHEELS) return;
        auto &s = pending.sample;
        s = {};
        s.size = sizeof s;
        s.dt = dt;
        s.wheel_count = n;
        s.centre = read<MmlVec3>(v, l.vehCentre);
        s.velocity = read<MmlVec3>(v, l.vehVelocity);
        const auto turn = read<MmlVec3>(v, l.vehTurn);
        s.angular_velocity = {-turn.x, -turn.y, -turn.z};
        s.forward = read<MmlVec3>(v, l.vehAxes);
        s.right = read<MmlVec3>(v, l.vehAxes + 12);
        s.up = read<MmlVec3>(v, l.vehAxes + 24);
        s.mass = read<float>(v, l.vehMass);
        const auto d = ReadDriveState(car, l, l.vehEffective, l.vehClutch);
        s.speed = d.speed;
        s.steer = d.steer_angle;
        s.steer_wanted = d.steer_wanted;
        s.brake = read<float>(v, l.vehBrake);
        s.handbrake_force = read<float>(v, l.vehHandbrake);
        s.engine_on = d.engine_on;
        s.steer_limit = d.steer_max;
        s.rps = read<float>(v, l.vehRps);
        s.gear = d.gear;
        s.effective_gear = d.gear_effective;
        s.clutch = d.clutch;
        if (s.effective_gear && s.effective_gear >= -1 && s.effective_gear <= std::min(d.gear_max, 10))
            s.ratio = read<float>(v, l.vehRatios + 4 * s.effective_gear);
        for (int i = 0; i < n; ++i) {
            void *w = wheelAt(v, l, i);
            if (!w) return;
            pending.wheels[i] = w;
            auto &t = s.wheels[i];
            t.input_flags = read<unsigned>(w, l.wheelFlags);
            t.mount = read<MmlVec3>(w, l.wheelMount);
            t.hub = read<MmlVec3>(w, l.wheelHub);
            t.radius = read<float>(w, t.input_flags & MML_TIRE_PUNCTURED ? l.wheelFlat : l.wheelRadius);
            t.length = read<float>(w, l.wheelCompression);
            t.rest_length = read<float>(w, l.wheelLength);
            t.stiffness = read<float>(w, l.wheelStiffness);
            t.damping[0] = read<float>(w, l.wheelExtend);
            t.damping[1] = read<float>(w, l.wheelCompress);
            t.contact = contact(w, l);
        }
        valid = true;
    }) || !valid) return false;
    solving = v;
    driverCar = car;
    return true;
}

bool EngineMoveEnd(void *v, bool solved) {
    if (!solving || v != solving) return false;
    struct Release { ~Release() { solving = driverCar = nullptr; } } release;
    if (!solved || !EngineMoveReady()) return false;
    const auto &l = *world.cars;
    auto &s = pending.sample;
    constexpr unsigned results = MML_TIRE_SQUEAL | MML_TIRE_LOCKED | MML_TIRE_SPIN | MML_TIRE_SLIDE;
    bool valid = false;
    if (!attempt([&] {
        if (DrivenCar() != driverCar || wheelCount(v, l) != static_cast<int>(s.wheel_count)) return;
        s.velocity_after = read<MmlVec3>(v, l.vehVelocity);
        for (unsigned i = 0; i < s.wheel_count; ++i) {
            void *w = pending.wheels[i];
            if (wheelAt(v, l, i) != w) return;
            auto &t = s.wheels[i];
            t.flags = t.input_flags & ~results;
            if (!(t.contact.flags & MML_WHEEL_GROUNDED)) continue;
            t.flags |= read<unsigned>(w, l.wheelFlags) & results;
            t.contact.tire_force = read<MmlVec3>(w, l.wheelForce);
            t.slip_valid = !(t.input_flags & MML_TIRE_HANDBRAKE) || s.handbrake_force < 0.001f;
            t.contact.slip_sine = t.slip_valid ? read<float>(w, l.wheelSlip) : 0.0f;
            t.longitudinal_limit = read<float>(w, l.wheelLong);
            t.lateral_limit = read<float>(w, l.wheelLateral);
        }
        valid = true;
    }) || !valid) return false;
    PublishMove(driverCar, pending);
    return true;
}

bool EngineContact(void *car, const void *impulse, const void *point, void *other, const void *primitive) {
    if (!car || !impulse || !point || !EngineContactReady()) return false;
    MmlCarCrash info{};
    bool observe = false;
    if (!attempt([&] {
        const auto &l = *world.cars;
        const float mass = read<float>(car, l.vehicle + l.vehMass);
        if (!(mass > 0) || !std::isfinite(mass)) return;
        const auto j = read<MmlVec3>(impulse, 0);
        const float dv = std::sqrt(j.x * j.x + j.y * j.y + j.z * j.z) / mass;
        if (!std::isfinite(dv)) return;
        observe = VehicleSubscribers(MML_EVENT_VEHICLE_CONTACT) && car == DrivenCar();
        if (observe || dv >= 1.0f)
            info = {read<MmlVec3>(point, 0), j, dv, primitive ? read<unsigned>(primitive, 0) : 0u};
    })) return false;
    if (!observe && info.speed < 1.0f) return false;
    MmlEvent event{};
    event.size = sizeof event;
    event.actor = car;
    event.other = other;
    event.crash = &info;
    if (observe) {
        event.type = MML_EVENT_VEHICLE_CONTACT;
        DispatchVehicleSample(event);
    }
    if (info.speed >= 1.0f) {
        event.type = MML_EVENT_CAR_CRASH;
        Dispatch(event);
    }
    return true;
}

bool EngineKinematicReady() {
    const auto *c = world.control;
    return c && c->size >= sizeof *c && c->motion && world.pose && world.frames &&
           world.resources && world.resources->sector && EngineSupportsEvent(MML_EVENT_ACTOR_DESTROYED);
}

namespace {
struct KinematicControl { MmlMod *owner; ULONGLONG sectorUpdate = 0; };
std::unordered_map<void *, KinematicControl> g_kinematic;

bool KinematicOnFoot(void *human) {
    MmlActorState st{sizeof st};
    bool available = false;
    return EngineKinematicReady() && actorState(human, &st) && st.alive && st.frame &&
           (st.kind == MML_ACTOR_HUMAN || st.kind == MML_ACTOR_PLAYER) &&
           attempt([&] { available = !world.vehicle(human); }) && available;
}
bool EnsureKinematicHooks() { return EngineKinematicReady(); }

bool PlaceKinematic(void *human, const MmlVec3 *point, bool updateSector) {
    bool placed = false;
    return attempt([&] {
        void *frame = world.frame(human);
        MmlVec3 local{};
        if (!frame || !localPoint(frame, point, &local)) return;
        const V3 pos{local.x, local.y, local.z};
        if (!placeFrame(frame, &pos, nullptr, nullptr)) return;
        const float coords[] = {local.x, local.y, local.z};
        world.control->motion(human, coords);
        if (updateSector) world.resources->sector(frame);
        placed = true;
    }) && placed;
}
} // namespace
#include "kinematic.inc"

int SuppressMovement(void *human, int jump) {
    if (MainThread() != GetCurrentThreadId() || g_kinematic.empty() ||
        !g_kinematic.contains(human) || !KinematicOnFoot(human)) return 0;
    return jump || attempt([&] { world.control->motion(human, nullptr); });
}

bool EngineVehicleStepReady() {
    const auto *c = world.control;
    return EngineCarsReady() && world.frames && c && c->size >= offsetof(MmlEngineControl, motion) && c->step_available &&
           c->matrix && c->previous && c->start_pose && c->still_timer && c->still_position && c->rest_timer;
}
bool EnginePlayerLockReady() {
    const auto *c = world.control;
    return c && c->size >= offsetof(MmlEngineControl, motion) && c->lock_player;
}
namespace {
void wake(void *v, const MmlEngineCars &l) {
    write(v, l.vehFlags, (read<unsigned>(v, l.vehFlags) | 1u) & ~2u);
    write(v, world.control->still_timer, 0u);
    write(v, world.control->rest_timer, 0u);
}
MmlMod *lockOwner = nullptr;
void *locked = nullptr;
}
int PlayerLock(MmlMod *owner, int on) {
    if (!EnginePlayerLockReady() || GetCurrentThreadId() != MainThread()) return 0;
    void *me = player();
    if (!me || !attempt([&] { world.control->lock_player(me, on != 0); })) return 0;
    lockOwner = on ? owner : nullptr;
    locked = on ? me : nullptr;
    return 1;
}
int VehicleWake(void *car) {
    return EngineVehicleStepReady() && withCar(car, [](void *v, const auto &l) { wake(v, l); return true; });
}
namespace {
bool supportAvailable;
struct Support { MmlMod *mod; MmlVehicleSupportFn fn; void *user; } support;
struct Query { Support provider; void *car; unsigned mask; };
void askSupport(void *p) {
    auto &q = *static_cast<Query *>(p);
    q.mask = q.provider.fn(q.car, q.provider.user);
}
bool askingSupport;
}
bool EngineVehicleSupportReady() { return supportAvailable && EngineCarsReady(); }
void EngineEnableSupport() { supportAvailable = true; }
int VehicleSupportHook(MmlMod *mod, MmlVehicleSupportFn fn, void *user) {
    if (!EngineVehicleSupportReady() || GetCurrentThreadId() != MainThread()) return 0;
    if (!fn) {
        if (support.mod == mod) support = {};
        return 1;
    }
    if (support.fn && support.mod != mod)
        Log(MML_LOG_WARN, ModIdOf(mod), "vehicle_support_hook: replaces %s's", ModIdOf(support.mod));
    support = {mod, fn, user};
    return 1;
}
unsigned EngineCarSupport(void *car, unsigned checks) {
    if (!support.fn || !car || !(checks & 6u) || askingSupport ||
        GetCurrentThreadId() != MainThread() || !ModAlive(support.mod) || !ready()) return 0;
    Query q{support, car, 0};
    askingSupport = true;
    const bool success = ModCall(q.provider.mod, askSupport, &q, "its vehicle support query");
    askingSupport = false;
    return success && support.mod == q.provider.mod && support.fn == q.provider.fn &&
           support.user == q.provider.user ? q.mask : 0;
}

int VehicleHook(MmlMod *mod, MmlVehicleFn fn, void *user) {
    if (!EngineVehicleStepReady() || GetCurrentThreadId() != MainThread()) return 0;
    return RegisterVehicleHook(mod, fn, user);
}
int VehicleKinds(MmlMod *mod, unsigned kinds) {
    if (!EngineVehicleStepReady() || GetCurrentThreadId() != MainThread() ||
        (kinds & ~MML_VEHICLES_CARS) || (g_vhook.fn && g_vhook.mod != mod)) return 0;
    g_kinds = kinds;
    return 1;
}
void ControlActorGone(void *a) {
    GearboxActorGone(a);
    g_kinematic.erase(a);
    g_moves.erase(a);
    if (locked == a) { locked = nullptr; lockOwner = nullptr; }
}
void ControlMissionClose() {
    GearboxMissionClose();
    g_kinematic.clear();
    solving = driverCar = nullptr;
    g_moves.clear();
    locked = nullptr;
    lockOwner = nullptr;
}
void ControlModGone(MmlMod *m) {
    if (m && support.mod == m) support = {};
    ControlKinematicModGone(m);
    DropVehicleHook(m);
    if (lockOwner == m && m) {
        if (locked && locked == player()) PlayerLock(m, 0);
        lockOwner = nullptr;
        locked = nullptr;
    }
}
int EngineVehicleStep(void *vehicle, float seconds) {
    ++g_steps;
    if (!vehicle || !StepWanted(MML_VEHICLE_CAR) || !EngineVehicleStepReady() ||
        !std::isfinite(seconds) || seconds <= 0) return 0;
    void *car = static_cast<unsigned char *>(vehicle) - world.cars->vehicle;
    if (!g_vhook.fn && g_moves.find(car) == g_moves.end()) return 0;
    const auto &l = *world.cars;
    const auto &ctl = *world.control;
    auto *v = static_cast<unsigned char *>(vehicle);
    MmlVehicleStep s{};
    s.size = sizeof s;
    s.car = car;
    s.dt = seconds;
    s.kind = MML_VEHICLE_CAR;
    MmlVehicleBody initial{};
    FrameOffset shift{};
    void *frame = nullptr;
    auto *a = reinterpret_cast<float *>(v + ctl.matrix);
    auto *previous = reinterpret_cast<float *>(v + ctl.previous);
    if (!attempt([&] {
        // This is the live C_Vehicle::Engine call, not a pointer from a mod.
        if (world.type(car) != MML_ACTOR_CAR) return;
        auto *game = world.game();
        auto *me = game ? world.player(game) : nullptr;
        s.player = me && world.vehicle(me) == car;
        readBody(v, l, s.body);
        initial = s.body;
        shift = FrameShift(a, s.body);
        frame = world.frame(car);
    }) || !frame || !StepTaken(&s)) return 0;
    bool accepted = false;
    if (!attempt([&] {
        // Build both transforms locally so an unavailable model leaves the
        // original step untouched. placeFrame updates the native model.
        float next[32], prior[32];
        std::memcpy(next, a, sizeof next);
        const auto pose = CarPose(s.body, shift, next, prior);
        if (!placeFrame(frame, &pose.position, &pose.rotation, nullptr)) return;
        writeBody(v, l, s.body);
        std::memcpy(previous, prior, sizeof prior);
        std::memcpy(a, next, sizeof next);
        // Engine records forward, up and right separately from its matrices.
        write(v, ctl.start_pose, initial.pos);
        write(v, ctl.start_pose + 12, initial.axes[0]);
        write(v, ctl.start_pose + 24, initial.axes[2]);
        write(v, ctl.start_pose + 36, initial.axes[1]);
        write(v, ctl.still_position, s.body.pos);
        write(v, l.vehStep, seconds);
        wake(v, l);
        accepted = true;
    }) || !accepted) return 0;
    ++g_skipped;
    return 1;
}

bool EngineCarMethod(const std::string &method, const std::string &params, std::string *reply, bool *ok) {
    if (method != "car" && method != "vehicle.body" && method != "vehicle.move" &&
        method != "control.state" && method != "player.lock") return false;
    using namespace engine;
    *ok = false;
    auto fail = [&](const char *why) { *reply = method + ": " + why; return true; };
    try {
        const auto p = Json::parse(params);
        if (method == "control.state") {
            *reply = Json{{"lock_known", EnginePlayerLockReady()}, {"locked", locked != nullptr},
                          {"locked_by", lockOwner ? ModIdOf(lockOwner) : locked ? "bridge" : ""},
                          {"vehicle_hook", g_vhook.fn ? ModIdOf(g_vhook.mod) : "none"},
                          {"engine", EngineVehicleStepReady() ? "native" : "unavailable"},
                          {"steps", g_steps}, {"skipped", g_skipped}, {"faults", g_vfaults},
                          {"moving", g_moves.size()}, {"airplanes", false}}.dump();
            *ok = true;
            return true;
        }
        if (method == "player.lock") {
            if (!PlayerLock(nullptr, p.value("on", true))) return fail("no current player or control binding");
            *reply = Json{{"locked", locked != nullptr}}.dump();
            *ok = true;
            return true;
        }
        const auto name = p.value("car", "car");
        const bool current = name.empty() || name == "car";
        void *car = resolve({{"actor", current ? "car" : name}});
        if (method == "vehicle.move") {
            if (!EngineVehicleStepReady()) return fail("vehicle steps unavailable");
            Move move{};
            auto parse = [&](const char *key, V3 &v) {
                if (!p.contains(key)) return true;
                MmlVec3 xyz{};
                if (!p.at(key).is_array() || !point(p.at(key), xyz)) return false;
                v = {xyz.x, xyz.y, xyz.z};
                return std::isfinite(Len(v));
            };
            if (!parse("velocity", move.velocity) || !parse("turn", move.turn)) return fail("invalid vector");
            int ms = std::clamp(p.value("ms", 1000), 0, 600000);
            if (!withCar(car, [&](void *v, const auto &l) { if (ms) wake(v, l); return true; }))
                return fail("no current car");
            move.until = GetTickCount() + static_cast<DWORD>(ms);
            if (ms) g_moves[car] = move;
            else g_moves.erase(car);
            *reply = Json{{"car", hex(car)}, {"kind", "car"}, {"ms", ms}, {"moving", g_moves.size()}}.dump();
            *ok = true;
            return true;
        }
        MmlVehicleBody b{};
        if (!VehicleBody(car, &b, nullptr)) return fail("no current car");
        auto vec = [](const float *a) { return Json::array({a[0], a[1], a[2]}); };
        Json out;
        if (method == "vehicle.body") {
            auto take = [&](const char *key, float *to) {
                if (!p.contains(key)) return true;
                const auto &a = p.at(key);
                if (!a.is_array() || a.size() != 3) return false;
                for (int i = 0; i < 3; ++i) to[i] = a[i].get<float>();
                return true;
            };
            if (!take("pos", b.pos) || !take("velocity", b.velocity) || !take("turn", b.turn))
                return fail("expected three components");
            if ((p.contains("pos") || p.contains("velocity") || p.contains("turn")) && !VehicleBody(car, &b, &b))
                return fail("not written");
            out = {{"kind", "car"}, {"pos", vec(b.pos)}, {"velocity", vec(b.velocity)}, {"turn", vec(b.turn)},
                   {"forward", vec(b.axes[0])}, {"right", vec(b.axes[1])}, {"up", vec(b.axes[2])}};
        } else {
            MmlCarDriveState d{};
            d.size = sizeof d;
            MmlCarDynamics dyn{};
            dyn.size = sizeof dyn;
            if (!CarDriveState(car, &d) || !CarDynamics(car, &dyn)) return fail("invalid driveline");
            struct Wheel {
                void *ptr, *frame;
                unsigned flags;
                float load, force, compression, length, stiffness;
                char name[256];
                MmlWheelContact sample;
            } wheels[32]{};
            char model[256]{};
            int count = 0;
            unsigned flags = 0;
            float steer = 0, step = 0, maxStep = 0, axes[16]{};
            bool driven = false, direct = false, placed = false;
            auto label = [](void *f, char (&dst)[256]) {
                if (f) if (const char *s = world.name(f)) strncpy_s(dst, s, _TRUNCATE);
            };
            if (!withCar(car, [&](void *v, const auto &l) {
                auto *me = player();
                driven = me && world.vehicle(me) == car;
                void *frame = world.frame(car);
                label(frame, model);
                placed = matrix(frame, axes) != 0;
                steer = read<float>(v, l.vehSteerLinearity);
                direct = read<unsigned char>(v, l.vehDirect) != 0;
                flags = read<unsigned>(v, l.vehFlags);
                step = read<float>(v, l.vehStep);
                maxStep = read<float>(v, l.vehStepMax);
                count = wheelCount(v, l);
                for (int i = 0; i < count; ++i) {
                    auto &s = wheels[i];
                    auto *w = s.ptr = wheelAt(v, l, i);
                    if (!w) continue;
                    s.frame = read<void *>(w, l.wheelFrame);
                    label(s.frame, s.name);
                    s.flags = read<unsigned>(w, l.wheelFlags);
                    s.load = read<float>(w, l.wheelLoad);
                    s.force = read<float>(w, l.wheelSpring);
                    s.compression = read<float>(w, l.wheelCompression);
                    s.length = read<float>(w, l.wheelLength);
                    s.stiffness = read<float>(w, l.wheelStiffness);
                    s.sample = contact(w, l);
                }
                return true;
            })) return fail("invalid vehicle");
            auto bits = [](unsigned value) {
                char buf[12];
                std::snprintf(buf, sizeof buf, "0x%08X", value);
                return std::string(buf);
            };
            out = {{"car", hex(car)}, {"which", current ? driven ? "driven" : "last" : "given"}, {"model", model},
                   {"pos", vec(b.pos)}, {"velocity", vec(b.velocity)}, {"mass", dyn.mass}, {"speed", d.speed},
                   {"speed_kmh", d.speed * 3.6f}, {"speed_mph", d.speed * 2.2369363f},
                   {"steering", d.steer_max > 1e-4f ? d.steer_angle / d.steer_max : 0.0f}, {"steer_angle", d.steer_angle},
                   {"steer_wanted", d.steer_wanted}, {"steer_max", d.steer_max}, {"steer_linearity", steer}, {"steer_direct", direct},
                   {"gear", d.gear}, {"gear_effective", d.gear_effective}, {"gear_max", d.gear_max}, {"clutch", d.clutch},
                   {"engine_on", d.engine_on != 0}, {"rpm", d.rpm}, {"rpm_max", d.rpm_max}, {"fuel", d.fuel}, {"fuel_tank", d.fuel_tank},
                   {"engine_health", d.engine_health}, {"damage", 1.0f - d.engine_health}};
            if (placed) out["axes"] = {vec(axes), vec(axes + 4), vec(axes + 8)};
            out["body"] = {{"awake", (flags & 1) != 0}, {"calm", (flags & 2) != 0}, {"flags", bits(flags)},
                           {"step_s", step}, {"substep_max_s", maxStep}, {"angular_velocity", vec(b.turn)},
                           {"forward", vec(b.axes[0])}, {"right", vec(b.axes[1])}, {"up", vec(b.axes[2])}};
            out["wheels"] = Json::array();
            for (int i = 0; i < count; ++i) {
                const auto &s = wheels[i];
                if (!s.ptr) continue;
                const auto &c = s.sample;
                out["wheels"].push_back({{"wheel", hex(s.ptr)}, {"frame", s.name}, {"frame_address", hex(s.frame)},
                    {"on_ground", (c.flags & MML_WHEEL_GROUNDED) != 0}, {"load_n", s.load}, {"force_n", s.force},
                    {"compression_m", s.compression}, {"free_length_m", s.length}, {"stiffness", s.stiffness}, {"flags", bits(s.flags)},
                    {"material", c.material}, {"point", {c.point.x, c.point.y, c.point.z}}, {"normal", {c.normal.x, c.normal.y, c.normal.z}}});
            }
        }
        *reply = out.dump(-1, ' ', false, Json::error_handler_t::replace);
        *ok = true;
    } catch (const std::exception &) { return fail("invalid arguments"); }
    return true;
}
} // namespace host

void __cdecl mml_engine_bind_support(void) {
    if (!host::MainThread()) host::EngineEnableSupport();
}
unsigned __cdecl mml_engine_car_support(void *car, unsigned checks) {
    return host::EngineCarSupport(car, checks);
}

int __cdecl mml_engine_kinematic(void *human, int jump) {
    return host::SuppressMovement(human, jump);
}
