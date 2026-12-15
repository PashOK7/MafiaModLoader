// Control handed to mods (mml.h player_lock, vehicle_hook, vehicle_body; key_capture and action_capture are
// input.cpp's; docs/MODDING.md "Control").
//
// The player's own control: C_player::LockControls(bool), what the scripts' PLAYER_LOCKCONTROLS calls (then
// C_human::Do_Breath, as it does: a person who stood mid-step is set to stand). Locked, he stands where he is and the
// game's walking, shooting and driving leave him alone; the controls are still read (action_held), so a mod moves him
// itself (a skateboard, a ladder). The loader keeps who locked: the lock is let go at that mod's unload and when the
// mission closes.
//
// A car's physics: C_Vehicle::Engine (game_build.h vehicleEngine, thiscall(vehicle, float dt, f1, f2), ret 0xC), the
// step every car makes each frame, cut into Move's substeps. One mod's function (vehicle_hook) is told of each car's
// step with its body (position, the axes, the velocities); returning 1 the game's step is skipped and the body the
// mod wrote is the car's (the game stores the step's time, as Engine does; the model frame follows the body as it
// follows Move's). A plane, a hovercraft, a boat: the game's car with a mod's flight. vehicle_body reads and writes a
// car's body at any time.
//
// Another kind of vehicle: the game's airplane (C_airplane, actor type 0x16; game_build.h planeAI, planeUpdate). It
// has no rigid body: its AI flies a route (its place moved along its facing at its speed, its rotation turned between
// the route's nodes), its Update puts the model frame there and, while it flies, its six collision proxies. A mod that
// asked for airplanes (vehicle_kinds) is told of each AI step as of a car's; returning 1 the route's flight is left
// out (the AI runs with its flight state 0: the propellers, the sounds' fades and the damage gauge go on), the body
// it wrote is the plane's (place, rotation, the speed |velocity| and the facing its direction, which the propellers'
// blur and the next flight read), and the Update that follows moves the collision with it (its flight state 1 for
// that call when the plane was idle). Given back, the AI steers to its route from where the plane is.
//
// The bridge's own driver (vehicle.move): a car or an airplane moved by a constant velocity and turn for some ms, the
// game's physics or flight left out meanwhile (a mod's hook goes first): what an agent tests a vehicle's surroundings
// with, or flies the plane to a place.
//
// Bridge methods (game thread): player.lock {on}, vehicle.body {car, pos, velocity, turn, forward, up},
// vehicle.move {car, velocity, turn, ms}, control.state.
#include "host.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include "json.hpp"
#include "mml/game/game_build.h"
#include "mml/game/game.h"

using json = nlohmann::json;

namespace host {
namespace {

const game::ExeBuild &E() { return game::Exe(); }
bool LockKnown() { return game::g_exe && E().playerLockControls && E().humanDoBreath; }
bool BodyKnown() { return game::g_exe && E().vehicle && E().vehPos && E().vehAxes && E().vehVelocity && E().vehTurn && E().vehMatrix && E().vehMatrixPrev; }

template <class F> DWORD Guarded(F &f) {
    __try { f(); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); }
}

using LockFn = void(__fastcall *)(void *player, void *edx, bool lock);   // thiscall, ret 4
using BreathFn = void(__fastcall *)(void *human, void *edx);
using EngineFn = void(__fastcall *)(void *vehicle, void *edx, float dt, float f1, float f2);   // thiscall, ret 0xC

MmlMod *g_lockedBy;
bool g_locked, g_lockedByBridge;
void *g_lockedPlayer;

using HumanMoveFn = void(__fastcall *)(void *, void *, unsigned);
using HumanJumpFn = bool(__fastcall *)(void *, void *);
HumanMoveFn oHumanMove;
HumanJumpFn oHumanJump;
struct KinematicControl { MmlMod *owner; ULONGLONG sectorUpdate = 0; };
std::unordered_map<void *, KinematicControl> g_kinematic;

bool KinematicOnFoot(void *human) {
    MmlActorState state{sizeof state};
    if (!ActorState(human, &state) || !state.alive || !state.frame ||
        (state.kind != MML_ACTOR_PLAYER && state.kind != MML_ACTOR_HUMAN)) return false;
    void *vehicle = nullptr;
    return MemRead(reinterpret_cast<uintptr_t>(human) + game::kHumanVehicle, &vehicle, sizeof vehicle) && !vehicle;
}

void __fastcall MoveKinematic(void *human, void *edx, unsigned ms) {
    if (g_kinematic.find(human) == g_kinematic.end() || game::at<void *>(human, game::kHumanVehicle)) {
        oHumanMove(human, edx, ms);
        return;
    }
    game::at<float>(human, game::kHumanFallSpeed) = 0;
    int &state = game::at<int>(human, E().humanMoveState);
    if (state == game::kHumanStateAir) state = 1;
}

bool __fastcall JumpKinematic(void *human, void *edx) {
    if (g_kinematic.find(human) != g_kinematic.end() && !game::at<void *>(human, game::kHumanVehicle)) return false;
    return oHumanJump(human, edx);
}

bool EnsureKinematicHooks() {
    if (oHumanMove && oHumanJump) return true;
    const auto &e = E();
    if (!e.humanMoveState || !e.actorSetPos || !e.frameSetPos || !e.sceneMoved) return false;
    constexpr uint8_t move[] = {0x83,0xEC,0x60,0x8B,0x44,0x24,0x64,0x56};
    constexpr uint8_t jump[] = {0x83,0xEC,0x08,0x56,0x8B,0xF1};
    uint8_t actualMove[sizeof move], actualJump[sizeof jump];
    if (!MemRead(e.humanMove, actualMove, sizeof actualMove) || memcmp(move, actualMove, sizeof move) ||
        !MemRead(e.humanJump, actualJump, sizeof actualJump) || memcmp(jump, actualJump, sizeof jump)) return false;
    std::string err;
    auto *moveHook = reinterpret_cast<void *>(&MoveKinematic);
    if (HookAdd(nullptr, e.humanMove, moveHook, reinterpret_cast<void **>(&oHumanMove), &err) &&
        HookAdd(nullptr, e.humanJump, reinterpret_cast<void *>(&JumpKinematic), reinterpret_cast<void **>(&oHumanJump), &err)) return true;
    if (oHumanMove) HookRemoveLink(nullptr, e.humanMove, moveHook);
    oHumanMove = nullptr;
    HWARN("kinematic motion: %s", err.c_str());
    return false;
}

struct VHook { MmlMod *mod; MmlVehicleFn fn; void *user; };
VHook g_vhook;
EngineFn oEngine;
bool g_engineHooked;
std::string g_engineWhy = "not asked for";
unsigned g_steps, g_skipped, g_vfaults;

using CarUsableFn = bool(__fastcall *)(void *car, void *edx, unsigned checks);
CarUsableFn oCarUsable;
struct SupportHook { MmlMod *mod; MmlVehicleSupportFn fn; void *user; };
SupportHook g_support;
unsigned g_supportCalls, g_supportFaults;
struct SupportCall { SupportHook hook; void *car; uint32_t mask; };
void CallSupport(void *data) {
    auto *call = static_cast<SupportCall *>(data);
    call->mask = call->hook.fn(call->car, call->hook.user);
}

bool WithWheelSupport(void *car, void *edx, unsigned checks, uint32_t mask) {
    if (!mask) return oCarUsable(car, edx, checks);
    game::Car vehicle(car);
    const int count = std::clamp(vehicle.WheelCount(), 0, 32);
    uint32_t *changed[32]{}, previous[32]{};
    unsigned written = 0;
    // The native query only reads wheel flags. Restore the added bits even if another hook faults.
    __try {
        for (int i = 0; i < count; ++i) {
            if (!(mask & (1u << i))) continue;
            void *wheel = vehicle.Wheel(i);
            if (!wheel) continue;
            auto &flags = game::at<uint32_t>(wheel, game::kWheelFlags);
            if (flags & 0x40000000u) continue; // A detached wheel cannot support the car.
            changed[written] = &flags;
            previous[written++] = flags & game::kWheelOnGround;
            flags |= game::kWheelOnGround;
        }
        return oCarUsable(car, edx, checks);
    } __finally {
        for (unsigned i = 0; i < written; ++i)
            *changed[i] = (*changed[i] & ~game::kWheelOnGround) | previous[i];
    }
}

bool __fastcall hkCarUsable(void *car, void *edx, unsigned checks) {
    uint32_t mask = 0;
    if ((checks & 6) && g_support.fn && ModAlive(g_support.mod)) {
        SupportCall call{g_support, car, 0};
        ++g_supportCalls;
        if (ModCall(call.hook.mod, CallSupport, &call, "its vehicle support query")) mask = call.mask;
        else ++g_supportFaults;
    }
    return WithWheelSupport(car, edx, checks, mask);
}

bool EnsureSupportHook() {
    if (oCarUsable) return true;
    if (!game::g_exe || !E().carIsUsable || !BodyKnown()) return false;
    constexpr uint8_t expected[] = {0x53,0x8A,0x5C,0x24,0x08,0x55,0x56,0xF6,0xC3,0x01,0x0F,0x84,0xA0,0,0,0};
    uint8_t bytes[sizeof expected];
    if (!MemRead(E().carIsUsable, bytes, sizeof bytes) || memcmp(bytes, expected, sizeof bytes)) return false;
    std::string error;
    if (!HookAdd(nullptr, E().carIsUsable, reinterpret_cast<void *>(&hkCarUsable),
                 reinterpret_cast<void **>(&oCarUsable), &error)) {
        HWARN("vehicle support: native usability query not hooked (%s)", error.c_str());
        return false;
    }
    return true;
}

bool PlaneKnown() { return game::g_exe && E().planeAI && E().planeUpdate; }

// The vehicle's kind (MML_VEHICLE_CAR, MML_VEHICLE_AIRPLANE), 0: not a vehicle the loader drives.
int KindOf(void *actor) {
    int t = 0;
    auto f = [&] { t = actor ? game::at<int>(actor, game::kActorType) : 0; };
    Guarded(f);
    return t == game::kActorTypeCar || (t == game::kActorTypeAirplane && PlaneKnown()) ? t : 0;
}

// The airplanes whose last step a mod or the bridge made: the velocity and turn written then (the plane keeps only a
// speed along its facing); the next Update moves its collision.
struct Flown { V3 velocity, turn; };
std::unordered_map<void *, Flown> g_flown;

void ReadPlane(void *plane, MmlVehicleBody *b) {
    V3 p = game::at<V3>(plane, game::kActorPos);
    float m[16];
    QuatMatrix(game::at<Q>(plane, game::kPlaneRot), m);
    const V3 rows[3] = {{m[8], m[9], m[10]}, {m[0], m[1], m[2]}, {m[4], m[5], m[6]}};   // forward, right, up
    V3 vel = game::at<V3>(plane, game::kActorFacing) * game::at<float>(plane, game::kPlaneSpeed), w{0, 0, 0};
    auto it = g_flown.find(plane);
    if (it != g_flown.end()) { vel = it->second.velocity; w = it->second.turn; }
    b->pos[0] = p.x; b->pos[1] = p.y; b->pos[2] = p.z;
    b->velocity[0] = vel.x; b->velocity[1] = vel.y; b->velocity[2] = vel.z;
    b->turn[0] = w.x; b->turn[1] = w.y; b->turn[2] = w.z;
    for (int i = 0; i < 3; i++) { b->axes[i][0] = rows[i].x; b->axes[i][1] = rows[i].y; b->axes[i][2] = rows[i].z; }
}
void WritePlane(void *plane, const MmlVehicleBody *b) {
    V3 fwd = Norm({b->axes[0][0], b->axes[0][1], b->axes[0][2]}, {0, 0, 1}), up = Norm({b->axes[2][0], b->axes[2][1], b->axes[2][2]});
    M3 r{{Norm(Cross(up, fwd), {1, 0, 0}), up, fwd}};
    r.r[1] = Cross(r.r[2], r.r[0]);   // (right, up, forward made square: the frame takes a rotation)
    V3 vel{b->velocity[0], b->velocity[1], b->velocity[2]};
    float speed = Len(vel);
    game::at<V3>(plane, game::kActorPos) = {b->pos[0], b->pos[1], b->pos[2]};
    game::at<Q>(plane, game::kPlaneRot) = QuatOf(r);
    game::at<float>(plane, game::kPlaneSpeed) = speed;
    game::at<V3>(plane, game::kActorFacing) = speed > 0.01f ? vel * (1.0f / speed) : fwd;
    g_flown[plane] = Flown{vel, {b->turn[0], b->turn[1], b->turn[2]}};
}

void ReadBody(void *car, MmlVehicleBody *b) {
    if (game::at<int>(car, game::kActorType) == game::kActorTypeAirplane) { ReadPlane(car, b); return; }
    const game::ExeBuild &x = E();
    uint8_t *v = static_cast<uint8_t *>(car) + x.vehicle;
    V3 p = game::at<V3>(v, x.vehPos), vel = game::at<V3>(v, x.vehVelocity), w = game::at<V3>(v, x.vehTurn);
    const V3 *ax = &game::at<V3>(v, x.vehAxes);
    b->pos[0] = p.x; b->pos[1] = p.y; b->pos[2] = p.z;
    b->velocity[0] = vel.x; b->velocity[1] = vel.y; b->velocity[2] = vel.z;
    b->turn[0] = w.x; b->turn[1] = w.y; b->turn[2] = w.z;
    for (int i = 0; i < 3; i++) { b->axes[i][0] = ax[i].x; b->axes[i][1] = ax[i].y; b->axes[i][2] = ax[i].z; }
}
void WriteBody(void *car, const MmlVehicleBody *b) {
    if (game::at<int>(car, game::kActorType) == game::kActorTypeAirplane) { WritePlane(car, b); return; }
    const game::ExeBuild &x = E();
    uint8_t *v = static_cast<uint8_t *>(car) + x.vehicle;
    game::at<V3>(v, x.vehPos) = {b->pos[0], b->pos[1], b->pos[2]};
    game::at<V3>(v, x.vehVelocity) = {b->velocity[0], b->velocity[1], b->velocity[2]};
    game::at<V3>(v, x.vehTurn) = {b->turn[0], b->turn[1], b->turn[2]};
    V3 *ax = &game::at<V3>(v, x.vehAxes);
    for (int i = 0; i < 3; i++) ax[i] = {b->axes[i][0], b->axes[i][1], b->axes[i][2]};
}
bool Finite(const MmlVehicleBody &b) {
    const float *f = b.pos;
    for (int i = 0; i < 3; i++) if (!std::isfinite(b.pos[i]) || !std::isfinite(b.velocity[i]) || !std::isfinite(b.turn[i])) return false;
    for (int i = 0; i < 3; i++) for (int k = 0; k < 3; k++) if (!std::isfinite(b.axes[i][k])) return false;
    (void)f;
    return true;
}

// The body's matrices (game_build.h vehMatrix: A, the body now, = the model frame's world matrix: rows right, up,
// forward, the frame's place; +0x40 its inverse; vehMatrixPrev and +0x40 the step before's: Engine copies A into B
// first; 1.2 C_Vehicle +0xCE8 and +0xDE8, 1.0 +0xD64 and +0x68) and the
// model frame itself, which Move places (its local position and rotation, then its world matrix) each substep: a
// step a mod made does the same. The frame's place is the body's position plus the frame's offset from it in the
// body's axes, kept from before the step.
constexpr int kMatInv = 0x40;   // (each matrix's inverse after it)
using SetPosFn = void(__fastcall *)(void *frame, void *edx, const V3 *pos);
using UpdateFn = int(__stdcall *)(void *frame);

struct FrameOffset { V3 local; bool ok; };
FrameOffset OffsetOf(void *car, const MmlVehicleBody &b) {
    FrameOffset o{{0, 0, 0}, false};
    uint8_t *v = static_cast<uint8_t *>(car) + E().vehicle;
    const float *a = &game::at<float>(v, E().vehMatrix);
    V3 d{a[12] - b.pos[0], a[13] - b.pos[1], a[14] - b.pos[2]};
    V3 fwd{b.axes[0][0], b.axes[0][1], b.axes[0][2]}, right{b.axes[1][0], b.axes[1][1], b.axes[1][2]}, up{b.axes[2][0], b.axes[2][1], b.axes[2][2]};
    o.local = {Dot(d, right), Dot(d, up), Dot(d, fwd)};
    o.ok = Len(o.local) < 10.0f;
    return o;
}
void PlaceFrame(void *car, const MmlVehicleBody &b, const FrameOffset &o) {
    uint8_t *v = static_cast<uint8_t *>(car) + E().vehicle;
    V3 fwd = Norm({b.axes[0][0], b.axes[0][1], b.axes[0][2]}, {0, 0, 1}), right = Norm({b.axes[1][0], b.axes[1][1], b.axes[1][2]}, {1, 0, 0}),
       up = Norm({b.axes[2][0], b.axes[2][1], b.axes[2][2]});
    V3 p = V3{b.pos[0], b.pos[1], b.pos[2]} + (o.ok ? right * o.local.x + up * o.local.y + fwd * o.local.z : V3{0, 0, 0});
    float *a = &game::at<float>(v, E().vehMatrix), *ai = &game::at<float>(v, E().vehMatrix + kMatInv);
    memcpy(&game::at<float>(v, E().vehMatrixPrev), a, 64);
    memcpy(&game::at<float>(v, E().vehMatrixPrev + kMatInv), ai, 64);
    const V3 rows[3] = {right, up, fwd};
    for (int i = 0; i < 3; i++) { a[i * 4] = rows[i].x; a[i * 4 + 1] = rows[i].y; a[i * 4 + 2] = rows[i].z; a[i * 4 + 3] = 0; }
    a[12] = p.x; a[13] = p.y; a[14] = p.z; a[15] = 1;
    const float r[3][3] = {{right.x, right.y, right.z}, {up.x, up.y, up.z}, {fwd.x, fwd.y, fwd.z}};
    for (int i = 0; i < 3; i++) { ai[i * 4] = r[0][i]; ai[i * 4 + 1] = r[1][i]; ai[i * 4 + 2] = r[2][i]; ai[i * 4 + 3] = 0; }   // (the transpose)
    ai[12] = -Dot(p, right); ai[13] = -Dot(p, up); ai[14] = -Dot(p, fwd); ai[15] = 1;
    void *frame = game::at<void *>(car, game::kActorFrame);
    if (!frame) return;
    game::SetLocalRotation(frame, QuatOf(M3{{right, up, fwd}}));
    reinterpret_cast<SetPosFn>(E().frameSetPos)(frame, nullptr, &p);
    reinterpret_cast<UpdateFn>((*reinterpret_cast<void ***>(frame))[0x18 / 4])(frame);
}

struct StepCall { MmlVehicleStep *s; int r; };
void CallStep(void *p) {
    auto *c = static_cast<StepCall *>(p);
    c->r = g_vhook.fn(c->s, g_vhook.user);
}

// The bridge's driver (vehicle.move): a constant velocity and turn until a time.
struct Move { V3 velocity, turn; DWORD until; };
std::unordered_map<void *, Move> g_moves;
unsigned g_kinds = MML_VEHICLES_CARS;   // which vehicles the hook's mod is told of (vehicle_kinds)

// A step of `dt` made by the bridge's driver: the place moved, the axes turned (Rodrigues' rotation), kept square.
void MoveStep(const Move &m, float dt, MmlVehicleBody *b) {
    const float *vel = &m.velocity.x, *w = &m.turn.x;
    for (int i = 0; i < 3; i++) { b->pos[i] += vel[i] * dt; b->velocity[i] = vel[i]; b->turn[i] = w[i]; }
    float a = Len(m.turn) * dt;
    V3 ax[3] = {{b->axes[0][0], b->axes[0][1], b->axes[0][2]}, {b->axes[1][0], b->axes[1][1], b->axes[1][2]}, {b->axes[2][0], b->axes[2][1], b->axes[2][2]}};
    if (a > 1e-7f) {
        V3 k = m.turn * (1.0f / Len(m.turn));
        float c = std::cos(a), sn = std::sin(a);
        for (V3 &v : ax) v = v * c + Cross(k, v) * sn + k * (Dot(k, v) * (1 - c));
    }
    V3 fwd = Norm(ax[0], {0, 0, 1}), right = Norm(Cross(ax[2], fwd), {1, 0, 0}), up = Cross(fwd, right);
    const V3 rows[3] = {fwd, right, up};
    for (int i = 0; i < 3; i++) { b->axes[i][0] = rows[i].x; b->axes[i][1] = rows[i].y; b->axes[i][2] = rows[i].z; }
}

// One vehicle's step offered: the mod's hook (when it is told of this kind), then the bridge's driver. True: taken,
// s->body is where the vehicle is after it.
unsigned KindBit(int kind) { return kind == MML_VEHICLE_AIRPLANE ? MML_VEHICLES_AIRPLANES : MML_VEHICLES_CARS; }
bool StepTaken(MmlVehicleStep *s) {
    if (g_vhook.fn && (g_kinds & KindBit(s->kind)) && ModAlive(g_vhook.mod)) {
        StepCall c{s, 0};
        if (!ModCall(g_vhook.mod, CallStep, &c, "its vehicle hook")) g_vfaults++;
        else if (c.r && Finite(s->body)) return true;
    }
    auto it = g_moves.find(s->car);
    if (it == g_moves.end()) return false;
    if (static_cast<int>(GetTickCount() - it->second.until) >= 0) { g_moves.erase(it); return false; }
    MoveStep(it->second, s->dt, &s->body);
    return true;
}
bool StepWanted(int kind) { return (g_vhook.fn && (g_kinds & KindBit(kind))) || !g_moves.empty(); }

// A car woken as Tick wakes one (C_Vehicle::Tick when +0xC60 is set): awake, not calm, its rest counters (both
// builds: +4 the ms within 0.15 m of the place at +8, flags +4 the ms calm; 4000 and 1000 ms put it to sleep) started
// again. A car asleep (the awake flag clear) returns from Tick at its rest test, before Engine: no step of it is
// offered until something wakes it.
void WakeVehicle(void *vehicle) {
    uint32_t &fl = game::at<uint32_t>(vehicle, E().vehicleFlags);
    fl = (fl | game::kVehAwake) & ~game::kVehCalm;
    game::at<int>(vehicle, 4) = 0;
    game::at<int>(vehicle, E().vehicleFlags + 4) = 0;
}

void __fastcall hkEngine(void *vehicle, void *edx, float dt, float f1, float f2) {
    g_steps++;
    if (StepWanted(MML_VEHICLE_CAR)) {
        void *car = static_cast<uint8_t *>(vehicle) - E().vehicle;
        MmlVehicleStep s{};
        s.size = sizeof s;
        s.car = car;
        s.dt = dt;
        s.player = car == game::PlayerCar();
        s.kind = MML_VEHICLE_CAR;
        bool read = false;
        FrameOffset off{};
        auto r = [&] { ReadBody(car, &s.body); off = OffsetOf(car, s.body); read = true; };
        Guarded(r);
        if (read) {
            if (StepTaken(&s)) {
                auto w = [&] {
                    WriteBody(car, &s.body);
                    PlaceFrame(car, s.body, off);
                    // (kept awake: a car the mod held still would be let sleep by Tick, and a sleeping car stays
                    // where it is when the game's physics takes it back: seen floating until a pedal woke it)
                    WakeVehicle(vehicle);
                    game::at<V3>(vehicle, 8) = {s.body.pos[0], s.body.pos[1], s.body.pos[2]};
                    game::at<float>(vehicle, E().vehicleStepTime) = dt;   // (as Engine stores it: the ramps read it)
                };
                if (!Guarded(w)) { g_skipped++; return; }
            }
        }
    }
    oEngine(vehicle, edx, dt, f1, f2);
}

// The airplane's AI and Update (thiscall(plane, unsigned ms), ret 4).
using PlaneFn = char(__fastcall *)(void *plane, void *edx, unsigned ms);
PlaneFn oPlaneAI, oPlaneUpdate;
bool g_planeHooked;
std::string g_planeWhy = "not asked for";
unsigned g_planeSteps, g_planeSkipped;

char __fastcall hkPlaneAI(void *plane, void *edx, unsigned ms) {
    g_planeSteps++;
    if (StepWanted(MML_VEHICLE_AIRPLANE)) {
        MmlVehicleStep s{};
        s.size = sizeof s;
        s.car = plane;
        s.dt = ms * 0.001f;
        s.kind = MML_VEHICLE_AIRPLANE;
        bool read = false;
        auto r = [&] { ReadPlane(plane, &s.body); read = true; };
        Guarded(r);
        if (read && StepTaken(&s)) {
            int &state = game::at<int>(plane, game::kPlaneState);
            int was = state;
            auto w = [&] { WritePlane(plane, &s.body); };
            if (!Guarded(w)) {
                g_planeSkipped++;
                state = 0;   // (the route's flight left out; the propellers, the sounds and the gauge go on)
                char ret = oPlaneAI(plane, edx, ms);
                state = was;
                return ret;
            }
        }
    }
    g_flown.erase(plane);   // (the game flies it: its body is the route's again)
    return oPlaneAI(plane, edx, ms);
}

char __fastcall hkPlaneUpdate(void *plane, void *edx, unsigned ms) {
    if (g_flown.empty() || !g_flown.count(plane)) return oPlaneUpdate(plane, edx, ms);
    int &state = game::at<int>(plane, game::kPlaneState);
    int was = state;
    if (!state) state = 1;   // (the collision proxies follow only a flying plane)
    char ret = oPlaneUpdate(plane, edx, ms);
    state = was;
    return ret;
}

bool EnsurePlaneHooks(std::string *err) {
    if (g_planeHooked) return true;
    if (!PlaneKnown()) { *err = g_planeWhy = "this build's airplane is not known"; return false; }
    if (!HookAdd(nullptr, E().planeAI, reinterpret_cast<void *>(&hkPlaneAI), reinterpret_cast<void **>(&oPlaneAI), err) ||
        !HookAdd(nullptr, E().planeUpdate, reinterpret_cast<void *>(&hkPlaneUpdate), reinterpret_cast<void **>(&oPlaneUpdate), err)) {
        g_planeWhy = *err;
        return false;
    }
    g_planeHooked = true;
    g_planeWhy = "hooked";
    return true;
}

bool EnsureEngineHook(std::string *err) {
    if (g_engineHooked) return true;
    if (!BodyKnown() || !E().vehicleEngine || !E().vehicleStepTime) { *err = g_engineWhy = "this build's vehicle step is not known"; return false; }
    if (!HookAdd(nullptr, E().vehicleEngine, reinterpret_cast<void *>(&hkEngine), reinterpret_cast<void **>(&oEngine), err)) {
        g_engineWhy = *err;
        return false;
    }
    g_engineHooked = true;
    g_engineWhy = "hooked";
    return true;
}

bool SetLock(bool on) {
    void *pl = game::g_exe ? game::Player() : nullptr;
    if (!pl || !LockKnown()) return false;
    auto f = [&] {
        reinterpret_cast<LockFn>(E().playerLockControls)(pl, nullptr, on);
        reinterpret_cast<BreathFn>(E().humanDoBreath)(pl, nullptr);
    };
    if (Guarded(f)) return false;
    g_locked = on;
    g_lockedPlayer = on ? pl : nullptr;
    return true;
}

} // namespace

int PlayerLock(MmlMod *mod, int on) {
    if (!LockKnown()) return 0;
    if (!SetLock(on != 0)) return 0;
    g_lockedBy = on ? mod : nullptr;
    g_lockedByBridge = on && !mod;
    return 1;
}

int VehicleHook(MmlMod *mod, MmlVehicleFn fn, void *user) {
    if (!fn) { if (g_vhook.mod == mod) { g_vhook = VHook{}; g_kinds = MML_VEHICLES_CARS; } return 1; }
    std::string err;
    if (!EnsureEngineHook(&err)) { Log(MML_LOG_WARN, ModIdOf(mod), "vehicle_hook: %s", err.c_str()); return 0; }
    if (g_vhook.fn && g_vhook.mod != mod) {
        Log(MML_LOG_WARN, ModIdOf(mod), "vehicle_hook: replaces %s's", ModIdOf(g_vhook.mod));
        g_kinds = MML_VEHICLES_CARS;
    }
    g_vhook = VHook{mod, fn, user};
    return 1;
}

int VehicleKinds(MmlMod *mod, unsigned kinds) {
    std::string err;
    if (g_vhook.fn && g_vhook.mod != mod) { Log(MML_LOG_WARN, ModIdOf(mod), "vehicle_kinds: the vehicle hook is %s's", ModIdOf(g_vhook.mod)); return 0; }
    if ((kinds & MML_VEHICLES_AIRPLANES) && !EnsurePlaneHooks(&err)) { Log(MML_LOG_WARN, ModIdOf(mod), "vehicle_kinds: %s", err.c_str()); return 0; }
    g_kinds = kinds & (MML_VEHICLES_CARS | MML_VEHICLES_AIRPLANES);
    return 1;
}

int VehicleBody(void *car, MmlVehicleBody *read, const MmlVehicleBody *write) {
    int kind = KindOf(car);
    if (!kind || (kind == MML_VEHICLE_CAR && !BodyKnown())) return 0;
    if (write && !Finite(*write)) return 0;
    auto f = [&] {
        if (write) WriteBody(car, write);
        if (read) ReadBody(car, read);
    };
    return Guarded(f) ? 0 : 1;
}

int CarDynamics(void *car, MmlCarDynamics *state) {
    if (!game::g_exe || !car || !state) return 0;
    __try {
        if (state->size < sizeof *state || KindOf(car) != MML_VEHICLE_CAR || !BodyKnown()) return 0;
        const game::Car body(car);
        const auto center = body.v<MmlVec3>(game::Exe().vehCentre);
        const auto v = body.Velocity(), w = body.AngularVelocity();
        *state = {sizeof *state, center, {v.x, v.y, v.z}, {-w.x, -w.y, -w.z}, body.v<float>(game::Exe().vehMass)};
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// Restored wheels can retain a valid grip row and load with an invalid
// surface cache (0 "Neplatny" or -1). Use the row selected by Move then.
int WheelGroundMaterial(void *wheel) {
    if (!wheel || !game::g_exe) return -1;
    __try {
        const auto flags = game::at<uint32_t>(wheel, game::kWheelFlags);
        if (!(flags & game::kWheelOnGround) || (flags & MML_TIRE_DETACHED)) return -1;
        const int material = game::at<int>(wheel, 0xB4);
        if (material > 0 && material <= 255) return material;
        const int type = game::at<int>(wheel, 0xAC), row = game::at<int>(wheel, 0xB0);
        if (type <= 0 || row < 0 || !E().tyreTypes) return -1;
        const auto *types = reinterpret_cast<const uintptr_t *>(E().tyreTypes);
        if (!types[0] || types[1] < types[0] || static_cast<unsigned>(type) >= (types[1] - types[0]) / 40)
            return -1;
        const auto *rows = *reinterpret_cast<const uintptr_t *const *>(types[0] + 40u * type + 0x24);
        if (!rows || !rows[1] || rows[2] < rows[1] || static_cast<unsigned>(row) >= (rows[2] - rows[1]) / 92)
            return -1;
        const unsigned id = *reinterpret_cast<const unsigned *>(rows[1] + 92u * row);
        return id > 0 && id <= 255 ? static_cast<int>(id) : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

int CarWheelContact(void *car, int wheel, MmlWheelContact *out) {
    if (GetCurrentThreadId() != MainThread() || !game::g_exe || !car || wheel < 0 || !out) return 0;
    __try {
        if (out->size < sizeof *out || KindOf(car) != MML_VEHICLE_CAR ||
            !E().vehWheels || !E().vehWheelCount) return 0;
        const game::Car body(car);
        if (body.WheelCount() > 32) return 0;
        void *native = body.Wheel(wheel);
        if (!native) return 0;
        const auto flags = game::at<uint32_t>(native, game::kWheelFlags);
        MmlWheelContact sample{};
        sample.size = sizeof sample;
        sample.material = -1;
        if (flags & game::kWheelTouched) sample.flags |= MML_WHEEL_TOUCHED;
        if (flags & 0x40000000u) sample.flags |= MML_WHEEL_DETACHED;
        if ((flags & game::kWheelOnGround) && !(sample.flags & MML_WHEEL_DETACHED)) {
            // S_wheel fields shared by both retail solvers (knowledge/notes/vehicle_physics.md).
            sample.flags |= MML_WHEEL_GROUNDED;
            sample.material = WheelGroundMaterial(native);
            sample.point = game::at<MmlVec3>(native, 0x28);
            sample.normal = game::at<MmlVec3>(native, 0x40);
            sample.velocity = game::at<MmlVec3>(native, 0x4C);
            sample.rolling = game::at<MmlVec3>(native, 0x58);
            sample.tire_force = game::at<MmlVec3>(native, 0x7C);
            sample.suspension_force = game::at<float>(native, game::kWheelForce);
            sample.slip_sine = game::at<float>(native, 0x108);
        }
        *out = sample;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int CarAddVelocity(void *car, const MmlVec3 *linear, const MmlVec3 *angular) {
    if (!game::g_exe || !car || (!linear && !angular)) return 0;
    __try {
        if (KindOf(car) != MML_VEHICLE_CAR || !BodyKnown()) return 0;
        const game::Car body(car);
        auto &nativeV = body.v<V3>(game::Exe().vehVelocity);
        auto &nativeW = body.v<V3>(game::Exe().vehTurn);
        const V3 v = linear ? nativeV + V3{linear->x, linear->y, linear->z} : nativeV;
        const V3 w = angular ? nativeW - V3{angular->x, angular->y, angular->z} : nativeW;
        if (!std::isfinite(Dot(v, v)) || !std::isfinite(Dot(w, w))) return 0;
        nativeV = v;
        nativeW = w;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int CarWheelIndex(void *car, void *visual) {
    if (!game::g_exe || !car || !visual) return -1;
    __try {
        if (KindOf(car) != MML_VEHICLE_CAR) return -1;
        const game::Car native(car);
        const int count = std::clamp(native.WheelCount(), 0, 32);
        for (int i = 0; i < count; ++i) {
            void *wheel = native.Wheel(i);
            if (wheel && game::at<void *>(wheel, game::kWheelFrame) == visual) return i;
        }
        return -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

int VehicleSupportHook(MmlMod *mod, MmlVehicleSupportFn fn, void *user) {
    if (!fn) {
        if (g_support.mod == mod) g_support = {};
        return 1;
    }
    if (!EnsureSupportHook()) return 0;
    if (g_support.fn && g_support.mod != mod)
        Log(MML_LOG_WARN, ModIdOf(mod), "vehicle_support_hook: replaces %s's", ModIdOf(g_support.mod));
    g_support = {mod, fn, user};
    return 1;
}

void ControlModGone(MmlMod *mod) {
    ControlKinematicModGone(mod);
    if (g_support.mod == mod) g_support = {};
    if (g_vhook.mod == mod) { g_vhook = VHook{}; g_kinds = MML_VEHICLES_CARS; }
    if (mod && g_lockedBy == mod && g_locked) { SetLock(false); g_lockedBy = nullptr; }
}
void ControlMissionClose() {   // (the player goes with the mission: the next one's starts free)
    g_kinematic.clear();
    g_flown.clear();   // (its actors go with it)
    g_moves.clear();
    g_locked = false;
    g_lockedBy = nullptr;
    g_lockedByBridge = false;
    g_lockedPlayer = nullptr;
}

int HumanKinematic(MmlMod *mod, void *human, bool enabled) {
    if (GetCurrentThreadId() != MainThread() || !mod || !human) return 0;
    auto found = g_kinematic.find(human);
    if (found != g_kinematic.end() && found->second.owner != mod) return 0;
    if (!enabled) { g_kinematic.erase(human); return 1; }
    if (!KinematicOnFoot(human) || !EnsureKinematicHooks()) return 0;
    g_kinematic.try_emplace(human, KinematicControl{mod});
    return 1;
}

int HumanKinematicMove(MmlMod *mod, void *human, const MmlVec3 *world) {
    if (GetCurrentThreadId() != MainThread() || !world || !std::isfinite(world->x) ||
        !std::isfinite(world->y) || !std::isfinite(world->z)) return 0;
    auto found = g_kinematic.find(human);
    if (found == g_kinematic.end() || found->second.owner != mod || !KinematicOnFoot(human)) return 0;
    using ActorPosition = void(__fastcall *)(void *, void *, float, float, float);
    using FramePosition = void(__fastcall *)(void *, void *, const V3 *);
    using SceneMoved = void(__fastcall *)(void *, void *, void *);
    const auto &e = E();
    const ULONGLONG now = GetTickCount64();
    const bool updateSector = now - found->second.sectorUpdate >= 500;
    if (updateSector) found->second.sectorUpdate = now;
    bool moved = false;
    auto place = [&] {
        void *frame = game::at<void *>(human, game::kActorFrame);
        const V3 pos = game::ToParentPoint(frame, {world->x, world->y, world->z});
        if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return;
        reinterpret_cast<ActorPosition>(e.actorSetPos)(human, nullptr, pos.x, pos.y, pos.z);
        reinterpret_cast<FramePosition>(e.frameSetPos)(frame, nullptr, &pos);
        moved = FrameRefresh(frame, false) != 0;
        if (moved && updateSector) if (void *mission = game::Mission())
            if (void *scene = game::at<void *>(mission, game::kMissionScene))
                reinterpret_cast<SceneMoved>(e.sceneMoved)(scene, nullptr, frame);
    };
    return !Guarded(place) && moved;
}

void ControlActorGone(void *actor) { g_kinematic.erase(actor); }

void ControlKinematicModGone(MmlMod *mod) {
    for (auto it = g_kinematic.begin(); it != g_kinematic.end();) {
        if (it->second.owner == mod) it = g_kinematic.erase(it);
        else ++it;
    }
}

bool ControlMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (method == "vehicle.trace") return CarTraceMethod(paramsJson, reply, ok);
    if (method != "player.lock" && method != "vehicle.body" && method != "vehicle.move" && method != "control.state") return false;
    *ok = false;
    json p = json::parse(paramsJson.empty() ? "null" : paramsJson, nullptr, false);
    if (!p.is_object()) p = json::object();
    auto dump = [](const json &j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); };
    auto v3 = [](const float *v) { return json::array({std::round(v[0] * 1000) / 1000, std::round(v[1] * 1000) / 1000, std::round(v[2] * 1000) / 1000}); };
    try {
        if (method == "control.state") {
            *reply = dump({{"lock_known", LockKnown()}, {"locked", g_locked}, {"locked_by", g_lockedBy ? ModIdOf(g_lockedBy) : g_lockedByBridge ? "bridge" : ""},
                           {"vehicle_hook", g_vhook.fn ? ModIdOf(g_vhook.mod) : "none"}, {"engine", g_engineWhy}, {"steps", g_steps},
                           {"skipped", g_skipped}, {"faults", g_vfaults}, {"airplanes", (g_kinds & MML_VEHICLES_AIRPLANES) != 0},
                           {"airplane", g_planeWhy}, {"airplane_steps", g_planeSteps}, {"airplane_skipped", g_planeSkipped},
                           {"flown", g_flown.size()}, {"moving", g_moves.size()},
                           {"wheel_support", g_support.fn ? ModIdOf(g_support.mod) : "none"},
                           {"support_queries", g_supportCalls}, {"support_faults", g_supportFaults}});
        } else if (method == "player.lock") {
            if (!LockKnown()) { *reply = "player.lock: not known for this build"; return true; }
            if (!game::Player()) { *reply = "player.lock: no player (no mission)"; return true; }
            if (!PlayerLock(nullptr, p.value("on", true) ? 1 : 0)) { *reply = "player.lock: it faulted"; return true; }
            *reply = dump({{"locked", g_locked}});
        } else if (method == "vehicle.move") {
            void *car = nullptr;
            std::string err;
            if (!ParseActor(p.value("car", "car"), &car, &err)) { *reply = "vehicle.move: car: " + err; return true; }
            int kind = KindOf(car);
            if (!kind) { *reply = "vehicle.move: not a car or an airplane"; return true; }
            if (kind == MML_VEHICLE_CAR ? !EnsureEngineHook(&err) : !EnsurePlaneHooks(&err)) { *reply = "vehicle.move: " + err; return true; }
            auto v = [&](const char *k) {
                V3 o{0, 0, 0};
                if (p.contains(k) && p[k].is_array() && p[k].size() == 3) o = {p[k][0].get<float>(), p[k][1].get<float>(), p[k][2].get<float>()};
                return o;
            };
            int ms = std::clamp(p.value("ms", 1000), 0, 600000);
            Move m{v("velocity"), v("turn"), GetTickCount() + static_cast<DWORD>(ms)};
            if (!std::isfinite(Len(m.velocity)) || !std::isfinite(Len(m.turn))) { *reply = "vehicle.move: not finite"; return true; }
            if (ms == 0) g_moves.erase(car);
            else g_moves[car] = m;
            // a parked car is asleep: woken, or its steps never come (the move was kept and nothing moved)
            auto wake = [&] { WakeVehicle(static_cast<uint8_t *>(car) + E().vehicle); };
            if (ms && kind == MML_VEHICLE_CAR && Guarded(wake) != 0) { *reply = "vehicle.move: the car's flags faulted"; return true; }
            char at[16];
            snprintf(at, sizeof at, "0x%X", static_cast<unsigned>(reinterpret_cast<uintptr_t>(car)));
            *reply = dump({{"car", at}, {"kind", kind == MML_VEHICLE_CAR ? "car" : "airplane"}, {"ms", ms},
                           {"moving", g_moves.size()}});
        } else {   // vehicle.body
            void *car = nullptr;
            std::string err;
            if (!ParseActor(p.value("car", "car"), &car, &err)) { *reply = "vehicle.body: car: " + err; return true; }
            MmlVehicleBody b{};
            if (!VehicleBody(car, &b, nullptr)) { *reply = "vehicle.body: not a car or an airplane (or not known for this build)"; return true; }
            auto take = [&](const char *k, float *dst) {
                if (p.contains(k) && p[k].is_array() && p[k].size() == 3) for (int i = 0; i < 3; i++) dst[i] = p[k][i].get<float>();
            };
            bool write = p.contains("pos") || p.contains("velocity") || p.contains("turn");
            take("pos", b.pos);
            take("velocity", b.velocity);
            take("turn", b.turn);
            if (write && !VehicleBody(car, &b, &b)) { *reply = "vehicle.body: not written"; return true; }
            *reply = dump({{"kind", KindOf(car) == MML_VEHICLE_CAR ? "car" : "airplane"}, {"pos", v3(b.pos)}, {"velocity", v3(b.velocity)},
                           {"turn", v3(b.turn)}, {"forward", v3(b.axes[0])}, {"right", v3(b.axes[1])}, {"up", v3(b.axes[2])}});
        }
        *ok = true;
    } catch (const json::exception &e) {
        *reply = e.what();
    }
    return true;
}

} // namespace host
