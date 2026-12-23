#include "hf1_time.h"
#include "hf1_pacing.h"
#include "hf1_clock.h"
#include "../host/pacing.h"
#include <windows.h>
#include <MinHook.h>
#include <intrin.h>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace hf1::motion {
struct Sweep {
    float radii[3], centers[3][3], direction[3];
};
static_assert(sizeof(Sweep) == 0x3c && offsetof(Sweep, direction) == 0x30);
struct Travel {
    float move[3], fall, ground;
    unsigned surface;
    float dt;
    unsigned action;
    float position[3], residual[3], attempt[3];
    unsigned contact;
    float normal[3];
    unsigned ran;
    uint64_t actor, model, frame;
};
struct History {
    uint64_t actor, model, frame;
    float position[3], residual[3];
};
struct Tank {
    uint64_t vehicle, frame;
    double exact;
};
static_assert(sizeof(Tank) == 24);
struct Pedal {
    uint64_t vehicle, model, frame;
    double elapsed, cursor;
    float limit, command;
};
static_assert(sizeof(Pedal) == 48);
struct BodyRates {
    float linear[3], angular[3];
};
static_assert(sizeof(BodyRates) == 24);
struct Chassis {
    uint64_t vehicle, model, frame;
    double before[3], after[3];
};
struct Motion {
    uint64_t vehicle, model, frame;
    float position[3], pivot[3], step[3];
    unsigned retry;
};
static_assert(sizeof(Chassis) == 72 && sizeof(Motion) == 64);
static_assert(sizeof(Travel) == 112 && sizeof(History) == 48 &&
              offsetof(Travel, actor) == 88 && offsetof(Travel, surface) == 20);
struct Menu {
    float position[6], velocity[6], goal[6], angle, amplitude;
};
struct Precision {
    double position[6], velocity[6], angle, amplitude;
};
static_assert(sizeof(Menu) == 80 && sizeof(Precision) == 112);

struct Wait {
    uint64_t program, code, frame;
    unsigned pc, expected, fraction;
    float age;
};
static_assert(sizeof(Wait) == 40 && offsetof(Wait, frame) == 16 &&
              offsetof(Wait, fraction) == 32 && offsetof(Wait, age) == 36);
static Wait waits[2048]{};
extern "C" unsigned mml_wait_step(Wait *, uint64_t, uint64_t, uint64_t, unsigned, unsigned, unsigned);

struct FragmentHistory {
    uint64_t frame, tick;
    double position[3], velocity[3];
    float written[3];
};
struct Fragment {
    uint64_t frame, tick;
    double dt;
    float native, gravity[3], start[3], velocity[3], movement[3], mass;
};
static_assert(sizeof(FragmentHistory) == 80 && sizeof(Fragment) == 80 &&
              offsetof(Fragment, native) == 24 && offsetof(Fragment, movement) == 64 &&
              offsetof(Fragment, mass) == 76);
static FragmentHistory fragments[2048]{};
extern "C" void mml_fragment_step(FragmentHistory *, Fragment *);

struct RigidHistory {
    uint64_t actor, model, stamp, poseStamp;
    double position[3], velocity[3];
    unsigned remaining, delay;
};
struct RigidBody {
    uint64_t actor, model, tick;
    float position[3], velocity[3], force[3], invMass, drag, seconds;
};
static_assert(sizeof(RigidHistory) == 88 && sizeof(RigidBody) == 72 &&
              offsetof(RigidBody, invMass) == 60 && offsetof(RigidHistory, remaining) == 80);
static RigidHistory bodies[256]{};
extern "C" unsigned mml_rigid_delay(RigidHistory *, uint64_t, uint64_t, uint64_t, unsigned, unsigned);
extern "C" bool mml_rigid_arc(RigidHistory *, RigidBody *);

struct Decisions {
    uint64_t draws, hits;
    double ms, expected;
};
using Random = unsigned (*)(int);
static_assert(sizeof(Decisions) == 32);
static Random randomInt{};
static Decisions decisions[9]{};
static bool traceDecisions{};

void finishTrials(void (*log)(const char *)) {
    if (!traceDecisions) return;
    finishFollowing(log);
    constexpr const char *names[]{"panic", "scream", "crouch", "stumble", "idle", "look", "search", "back", "horn"};
    for (unsigned i = 0; i != 9; ++i) {
        auto &c = decisions[i];
        if (c.draws && log) {
            char msg[196]{};
            std::snprintf(msg, sizeof msg, "trial %s %llu draws %llu hits %.3f ms eligible %.6f expected",
                          names[i], c.draws, c.hits, c.ms, c.expected);
            log(msg);
        }
        c = {};
    }
}

extern "C" {
unsigned mml_rotation(const float *, float *, unsigned);
float mml_fuel_step(Tank *, uint64_t vehicle, uint64_t frame, float amount, float delta);
float mml_pedal_step(Pedal *, uint64_t vehicle, uint64_t model, uint64_t frame, float prior, double interval,
                     float limit, float command);
float mml_pedal_mean(Pedal *, uint64_t vehicle, uint64_t model, uint64_t frame, float endpoint, float dt);
float mml_drive_step(BodyRates *, const BodyRates *, const BodyRates *, float dt);
void *Hf1SolveTeb{};
void mml_chassis_step(Chassis *, Motion *, const float *matrix);
unsigned mml_menu_step(Menu *, Precision *, unsigned);
float mml_sweep_short(Sweep *, float, unsigned, unsigned, float);
unsigned mml_stride_mean(float, float, float, unsigned, const float *, float *);
void mml_travel_begin(Travel *, const History *);
void mml_travel_finish(const Travel *, History *, const float *);
void mml_pedestrian_step(Travel *, History *, unsigned);
void mml_travel_contact(Travel *, const float *, const float *, const float *);
void *Hf1RampActor{}, *Hf1StrideTeb{}, *Hf1TravelTeb{};
unsigned Hf1Rising{};
float Hf1RampBegin{}, Hf1Stride[3]{};
Travel *Hf1Travel{};
void *Hf1TickTeb{}, *Hf1ContactTeb{};
void *Hf1RigidTeb{};
unsigned Hf1TimeWhole{};
float Hf1TimeSeconds{}, Hf1Skin{};
float Hf1TimeMs{};
double Hf1TimePrecise{};
float Hf1TimeCarry{};
float Hf1RealCarry{};
double Hf1RecordCarry{};
void *Hf1RecordTeb{};
float Hf1PreviousRate{};
void *Hf1ScriptTeb{};
unsigned Hf1ScriptWhole{};
float Hf1ScriptMs{};
unsigned Hf1ScriptNs{};
Wait *Hf1WaitActive{};
void *Hf1FireOwner{};
unsigned short Hf1FireItem{};
void *Hf1AnimationTeb{}, *Hf1AnimationSet{};
void *Hf1FallingTeb{};
float Hf1Landing{};

unsigned mml_ai_trial(int, unsigned, unsigned, double, Random, Decisions *);
unsigned Hf1Trial(int n, unsigned value, unsigned site) {
    const bool equal = site <= 3 || site == 7;
    return mml_ai_trial(n, value, equal, Hf1TimePrecise, randomInt, traceDecisions ? decisions + site : nullptr);
}

#define GATE(name) void Hf1Gate##name(); void *Hf1Old##name{}, *Hf1Next##name{}
GATE(Walk);
GATE(Stride);
GATE(Travel);
GATE(AirProbe);
GATE(Drive);
GATE(Body);
GATE(FlatTest);
GATE(ManualBrake);
GATE(AutoBrake);
GATE(ReverseBrake);
GATE(ParkingBrake);
GATE(ClutchSelect);
GATE(Displacement);
GATE(Fuel);
GATE(FuelLeak);
GATE(Chassis);
GATE(ChassisHit);
GATE(TurnAngle);
GATE(SlowDown);
GATE(SpeedUp);
GATE(Turn);
GATE(TurnLimit);
GATE(Recoil);
GATE(Alpha);
GATE(PlayerRate);
GATE(CameraTime);
GATE(CameraLook);
GATE(RecordEye);
GATE(RecordTarget);
GATE(CurveEye);
GATE(CurveTarget);
GATE(CurveDelta);
GATE(RecordHuman);
GATE(RecordBlend);
GATE(RecordTrack);
GATE(RecordActor);
GATE(RecordVehicle);
GATE(RecordSpeed);
GATE(RecordProp);
GATE(RecordHumanStart);
GATE(RecordActorStart);
GATE(RecordVehicleStart);
GATE(RecordPropStart);
GATE(ScriptInterval);
GATE(BlockEntry);
GATE(BlockCommand);
GATE(BlockReturn);
GATE(BlockDelay);
GATE(BlockFade);
GATE(BlockVolume);
GATE(Projectile);
GATE(ShotRank);
GATE(Scatter);
GATE(TrialPanic);
GATE(TrialScream);
GATE(TrialCrouch);
GATE(TrialStumble);
GATE(TrialIdle);
GATE(TrialLook);
GATE(TrialSearch);
GATE(TrialBack);
GATE(TrialHorn);
GATE(PedTime);
GATE(PedStep);
GATE(PedFade);
GATE(PedFall);
GATE(DebrisTime);
GATE(GlassTime);
GATE(DebrisMove);
GATE(GlassMove);
GATE(BodyRun);
GATE(BodyTime);
GATE(BodyShow);
GATE(BodyRest);
GATE(RigidTime);
GATE(RigidDelay);
GATE(PedDrop);
GATE(FireEnd);
GATE(FireRestart);
GATE(FireFoot);
GATE(FireCar);
GATE(WeatherRain);
GATE(WeatherAlpha);
GATE(WeatherWind);
GATE(WeatherSway);
GATE(AnimBlend);
GATE(AnimTransition);
GATE(Track);
GATE(Previous);
GATE(Rest);
GATE(Left);
GATE(AnimPosition);
GATE(AnimRotation);
GATE(AnimScale);
GATE(Legs);
GATE(BodySlide);
GATE(Head);
GATE(LocalLegs);
GATE(LocalBody);
GATE(LocalHead);
#undef GATE
}

namespace {
using Rotation = float *(*)(const float *, float *);
Rotation rotation;
uintptr_t (*sweep)(void *, Sweep *);
uintptr_t (*inOwner)(void *, void *, Sweep *);
struct Context {
    bool tick;
    float seconds;
    unsigned whole;
    void *actor;
    unsigned action;
};
thread_local Context context;
History history[2048]{};
Tank tanks[1024]{};
Pedal pedals[2][1024]{};
BodyRates beginRates{};
Chassis chassis[1024]{};
struct ScriptInterval {
    void *thread = Hf1ScriptTeb;
    unsigned whole = Hf1ScriptWhole;
    unsigned ns = Hf1ScriptNs;
    float ms = Hf1ScriptMs;
    ScriptInterval(unsigned integer, unsigned duration) {
        Hf1ScriptWhole = integer;
        Hf1ScriptMs = static_cast<float>(duration * 1.e-6);
        Hf1ScriptNs = duration;
        Hf1ScriptTeb = duration ? NtCurrentTeb() : nullptr;
    }
    ~ScriptInterval() {
        Hf1ScriptTeb = thread;
        Hf1ScriptWhole = whole;
        Hf1ScriptMs = ms;
        Hf1ScriptNs = ns;
    }
};

// Keep the incoming frame whole for GETTICKTIME. Only the two blocking
// opcodes receive the whole part of their own elapsed interval. The
// interpreter still evaluates its native operands and advances its PC.
extern "C" unsigned Hf1BeginWait(unsigned char *program, unsigned budget) {
    const auto id = reinterpret_cast<uintptr_t>(program);
    uint64_t code;
    unsigned pc, age;
    std::memcpy(&code, program + 0x18, sizeof code);
    std::memcpy(&pc, program + 0x30, sizeof pc);
    std::memcpy(&age, program + 0x38, sizeof age);
    const auto frame = host::pacing::service.sample.steps;
    const auto key = ((id >> 4) ^ (id >> 15)) & 2047;
    auto *slot = &waits[key];
    for (unsigned i = 0; i != 8; ++i) {
        auto *e = &waits[(key + i) & 2047];
        if (e->program == id) { slot = e; break; }
        if (e->frame < slot->frame) slot = e;
    }
    Hf1WaitActive = slot;
    return mml_wait_step(slot, id, code, frame, pc, age, budget);
}

// Both Tick paths store the frame at +0 and the gravity-updated
// velocity at +8. They own the subsequent contact, bounce and removal.
extern "C" void Hf1FragmentStep(unsigned char *item, const float *gravity, float *delta, float native) {
    Fragment f{};
    std::memcpy(&f.frame, item, sizeof f.frame);
    f.tick = host::pacing::service.sample.steps;
    f.dt = Hf1TimePrecise * .001;
    f.native = native;
    std::memcpy(f.gravity, gravity, sizeof f.gravity);
    std::memcpy(f.start, reinterpret_cast<const void *>(f.frame + 0x90), sizeof f.start);
    std::memcpy(f.velocity, item + 8, sizeof f.velocity);
    mml_fragment_step(fragments, &f);
    std::memcpy(item + 8, f.velocity, sizeof f.velocity);
    std::memcpy(delta, f.movement, sizeof f.movement);
}

void (*physicalMove)(unsigned char *, float, float *);
const void *boxMotion{}, *wheelMotion{};

void onPhysicalMove(unsigned char *actor, float seconds, float *delta) {
    // Both first calls pass their local displacement. A retry already
    // includes a contact impulse and must keep the original solver's step.
    const void *from = _ReturnAddress();
    if (Hf1TickTeb != NtCurrentTeb() || !(seconds > 0 && seconds <= .083f) ||
        (from != boxMotion && from != wheelMotion)) return physicalMove(actor, seconds, delta);
    if (from == wheelMotion) {
        float spring;
        std::memcpy(&spring, actor + 0x35c, sizeof spring);
        if (!(spring <= 0)) return physicalMove(actor, seconds, delta);
    }

    Fragment f{};
    std::memcpy(&f.mass, actor + 0x258, sizeof f.mass);
    if (!(f.mass > 0 && std::isfinite(f.mass))) return physicalMove(actor, seconds, delta);
    std::memcpy(&f.frame, actor + 0x88, sizeof f.frame);
    f.frame |= 1; // Separate the body's state from fragments using the same model.
    f.tick = host::pacing::service.sample.steps;
    f.dt = seconds;
    f.native = seconds / f.mass;
    std::memcpy(f.gravity, actor + 0x290, sizeof f.gravity);
    std::memcpy(f.start, actor + 0x30, sizeof f.start);
    std::memcpy(f.velocity, actor + 0x268, sizeof f.velocity);
    mml_fragment_step(fragments, &f);
    std::memcpy(actor + 0x268, f.velocity, sizeof f.velocity);
    // MoveWheel also uses this local step to determine contact reach.
    std::memcpy(delta, f.movement, sizeof f.movement);
    physicalMove(actor, seconds, delta);
}

void (*rigidAI)(unsigned char *, unsigned);
void (*rigidStep)(unsigned char *, float);
const void *normalStep{};

void onRigidAI(unsigned char *actor, unsigned ms) {
    if (Hf1TickTeb != NtCurrentTeb()) return rigidAI(actor, ms);
    auto *old = Hf1RigidTeb;
    Hf1RigidTeb = ms == context.whole ? Hf1TickTeb : nullptr;
    rigidAI(actor, ms);
    Hf1RigidTeb = old;
}

extern "C" unsigned Hf1RigidDelay(const unsigned char *actor) {
    unsigned delay;
    std::memcpy(&delay, actor + 0x140, sizeof delay);
    if (!delay || delay > 5) return delay ? delay - 1 : 0;
    uint64_t model;
    std::memcpy(&model, actor + 0x88, sizeof model);
    // The engine splits at 60 ms and tests eligibility once per pass.
    const auto ns = static_cast<unsigned>(std::llround(Hf1TimePrecise * 1.e6));
    return mml_rigid_delay(bodies, reinterpret_cast<uintptr_t>(actor), model,
                           host::pacing::service.sample.steps, delay, context.seconds > .06f ? ns : 2 * ns);
}

void onRigidStep(unsigned char *actor, float seconds) {
    const bool free = Hf1RigidTeb == NtCurrentTeb() && _ReturnAddress() == normalStep && !actor[0x3e4];
    rigidStep(actor, seconds);
    if (!free) return;
    unsigned indices[2];
    std::memcpy(indices, actor + 0xa8, sizeof indices);
    if (indices[0] > 2 || indices[1] > 2 || indices[0] == indices[1]) return;
    const auto *current = actor + indices[0] * 0xc8;
    auto *candidate = actor + indices[1] * 0xc8;
    RigidBody b{};
    b.actor = reinterpret_cast<uintptr_t>(actor);
    b.tick = host::pacing::service.sample.steps;
    b.seconds = seconds;
    std::memcpy(&b.model, actor + 0x88, sizeof b.model);
    std::memcpy(&b.invMass, actor + 0x14c, sizeof b.invMass);
    std::memcpy(&b.drag, actor + 0x3c4, sizeof b.drag);
    std::memcpy(b.position, current + 0x16c, sizeof b.position);
    std::memcpy(b.velocity, current + 0x1b8, sizeof b.velocity);
    std::memcpy(b.force, current + 0x1d0, sizeof b.force);
    if (!mml_rigid_arc(bodies, &b)) return;
    // Keep the native angular update, sweep and any shorter collision retry.
    std::memcpy(candidate + 0x16c, b.position, sizeof b.position);
    std::memcpy(candidate + 0x1b8, b.velocity, sizeof b.velocity);
}

AnimationSites animation{};
thread_local void *modelSet;
void (*modelTick)(void *, int);
void (*setTick)(void *, int);

void onModelTick(void *model, int ms) {
    if (!context.tick || static_cast<unsigned>(ms) != context.whole || !Hf1TimeCarry)
        return modelTick(model, ms);
    // Tick(0) also means "apply the pose now" in the game. Only mark an
    // elapsed-time call. Explicit pose, seek and bone writes stay exact.
    const void *from = _ReturnAddress();
    void *previous = modelSet;
    modelSet = nullptr;
    for (auto *p : animation.caller) {
        if (p != from) continue;
        std::memcpy(&modelSet, static_cast<unsigned char *>(model) + 0x198, sizeof modelSet);
        break;
    }
    modelTick(model, ms);
    modelSet = previous;
}

void onSetTick(void *set, int ms) {
    if (!context.tick || static_cast<unsigned>(ms) != context.whole || !Hf1TimeCarry ||
        (set != modelSet && _ReturnAddress() != animation.scene)) return setTick(set, ms);
    auto *bytes = static_cast<unsigned char *>(set);
    if (!ms && !bytes[8]) {
        // A live track with no whole milliseconds still has a new sample.
        // Keep note keys, loop boundaries and callbacks on native time.
        unsigned i = 0;
        while (i != 8 && !bytes[0x18 + i * 0x20]) ++i;
        if (i == 8) return setTick(set, ms);
        bytes[8] = 1;
    }
    const auto previous = Hf1AnimationSet;
    const auto previousThread = Hf1AnimationTeb;
    Hf1AnimationSet = set;
    Hf1AnimationTeb = NtCurrentTeb();
    setTick(set, ms);
    Hf1AnimationTeb = previousThread;
    Hf1AnimationSet = previous;
}
// C_recorder::ScaleTime and Tick bracket the entire mission update.
// Validate the pairing. An explicit seek or a new scene between the
// two calls must not borrow the outgoing scene's fractional position.
struct Playback {
    void *recorder;
    uint64_t frame;
    unsigned real, scaled;
};
thread_local Playback playback{};
struct Curve {
    double point[3];
    float xyz[3], lens[2];
};
static_assert(sizeof(Curve) == 48);
struct Curves {
    Curve eye{}, target{};
    const float *from{}, *at{};
};
thread_local Curves *curves;
extern "C" void mml_camera_curve(const float *, const float *, float, const float *, const float *, Curve *);
extern "C" void mml_camera_direction(const float *, const float *, const Curve *, const Curve *, float *);

extern "C" void Hf1EyeCurve(float *out, const float *a, const float *b, float s) {
    auto &c = *curves;
    mml_camera_curve(a, b, s, a + 9, b + 9, &c.eye);
    std::memcpy(out, c.eye.xyz, sizeof c.eye.xyz);
    std::memcpy(out + 9, c.eye.lens, sizeof c.eye.lens);
    c.from = out;
}
extern "C" void Hf1TargetCurve(float *out, const float *a, const float *b, float s) {
    auto &c = *curves;
    mml_camera_curve(a, b, s, nullptr, nullptr, &c.target);
    std::memcpy(out, c.target.xyz, sizeof c.target.xyz);
    c.at = out;
}
extern "C" void Hf1CurveDelta(const float *eye, const float *target, float *delta) {
    const auto &c = *curves;
    mml_camera_direction(eye, target, eye == c.from ? &c.eye : nullptr,
                         target == c.at ? &c.target : nullptr, delta);
}
void (*recorderTick)(void *, unsigned);
void onRecord(void *recorder, unsigned ms) {
    const Playback p = playback;
    playback = {};
    const unsigned ns = pacing::duration(MML_PACE_GAME, ms);
    if (!ns || p.recorder != recorder || p.frame != host::pacing::service.sample.steps)
        return recorderTick(recorder, ms);
    unsigned times[2];
    std::memcpy(times, static_cast<unsigned char *>(recorder) + 0x1a0, sizeof times);
    if (times[0] != p.real || times[1] != p.scaled) return recorderTick(recorder, ms);

    const auto saved = context;
    const auto whole = Hf1TimeWhole;
    const auto delta = Hf1TimeMs;
    const auto carry = Hf1TimeCarry;
    const auto real = Hf1RealCarry;
    const auto precise = Hf1RecordCarry;
    const auto previous = Hf1RecordTeb;
    const auto outer = curves;
    Curves native{};
    curves = &native;
    context = {true, static_cast<float>(ns * 1.e-9), ms};
    Hf1TimeWhole = ms;
    Hf1TimeMs = ns * 1.e-6f;
    Hf1RealCarry = pacing::sourceFraction();
    Hf1RecordCarry = Hf1TimeCarry = pacing::fraction();
    Hf1RecordTeb = NtCurrentTeb();
    recorderTick(recorder, ms);
    Hf1RecordTeb = previous;
    curves = outer;
    Hf1RecordCarry = precise;
    Hf1RealCarry = real;
    Hf1TimeCarry = carry;
    Hf1TimeMs = delta;
    Hf1TimeWhole = whole;
    context = saved;
}
void (*recorderScale)(void *, unsigned *);
void onScale(void *recorder, unsigned *interval) {
    playback = {};
    auto *bytes = static_cast<unsigned char *>(recorder);
    auto word = [&](size_t offset) {
        unsigned value;
        std::memcpy(&value, bytes + offset, 4);
        return value;
    };
    if (!pacing::duration(MML_PACE_GAME, *interval) || word(0x158) == 4)
        return recorderScale(recorder, interval);
    auto active = [&] {
        playback = {recorder, host::pacing::service.sample.steps, word(0x1a0), word(0x1a4)};
    };
    if (!bytes[0x1ad] || !word(0xa8)) {
        recorderScale(recorder, interval);
        return active();
    }
    const unsigned before = *interval, count = word(0xa8);
    const unsigned char *keys = nullptr;
    std::memcpy(&keys, bytes + 0xa0, sizeof keys);
    if (!keys || word(0xac) >= count) return recorderScale(recorder, interval);
    auto key = [&] {
        pacing::SpeedKey k;
        const unsigned i = word(0xac);
        std::memcpy(&k, keys + size_t(i) * sizeof k, sizeof k);
        // The native cursor uses a strict comparison on whole time.
        // A fraction at a key boundary is already on the new slope.
        if (i + 1 < count) {
            pacing::SpeedKey adjacent;
            std::memcpy(&adjacent, keys + (size_t(i) + 1) * sizeof k, sizeof k);
            if (adjacent.time == word(0x1a0)) return adjacent;
        }
        return k;
    };
    pacing::Tape t{};
    t.from = key();
    t.previous = word(0x1a4);
    recorderScale(recorder, interval);
    if (word(0xac) >= count) return;
    t.to = key();
    t.real = word(0x1a0);
    t.current = word(0x1a4);
    t.step = *interval;
    if (pacing::scale(before, t)) {
        std::memcpy(bytes + 0x1a4, &t.current, sizeof t.current);
        *interval = t.step;
        active();
    }
}
MenuMotion camera{};
void (*cameraTick)(unsigned);
Precision precision{};
unsigned cameraGeneration{};

void onCamera(unsigned ms) {
    const unsigned ns = pacing::duration(MML_PACE_MENU, ms);
    auto generation = host::pacing::service.sample.generation;
    if (!ns || cameraGeneration != generation) precision = {};
    cameraGeneration = generation;
    if (!ns) return cameraTick(ms);
    auto &c = camera;
    Menu m{};
    m.angle = *c.angle;
    m.amplitude = *c.scale;
    std::memcpy(m.position, c.eye, 12);
    std::memcpy(m.position + 3, c.target, 12);
    std::memcpy(m.velocity, c.speed, 12);
    std::memcpy(m.velocity + 3, c.targetSpeed, 12);
    std::memcpy(m.goal, c.goal, 12);
    std::memcpy(m.goal + 3, c.targetGoal, 12);
    if (!mml_menu_step(&m, &precision, ns)) return cameraTick(ms);
    *c.angle = m.angle;
    *c.scale = m.amplitude;
    std::memcpy(c.eye, m.position, 12);
    std::memcpy(c.target, m.position + 3, 12);
    // The single native call builds and applies the circular offset and
    // direction from the integrated values. Its last six speed stores are
    // the original per-frame recurrence, replaced with the exact result.
    cameraTick(0);
    std::memcpy(c.speed, m.velocity, 12);
    std::memcpy(c.targetSpeed, m.velocity + 3, 12);
}

template<typename T>
bool add(void *site, T detour, T *trampoline) {
    return MH_CreateHook(site, reinterpret_cast<void *>(detour), reinterpret_cast<void **>(trampoline)) == MH_OK &&
           MH_QueueEnableHook(site) == MH_OK;
}

float *onRotation(const float *q, float *out) {
    if (context.tick && std::abs(q[0]) >= 1.f) {
        float matrix[16]{};
        if (mml_rotation(q, matrix, 0)) {
            ++host::pacing::service.sample.small_rotations;
            std::memcpy(out, matrix, sizeof matrix);
            return out;
        }
    }
    return rotation(q, out);
}

bool checkMatrix(Rotation fn) {
    const float n = std::sqrt(.95f);
    const float q[] = {.9f/n, .1f/n, -.2f/n, .3f/n};
    float a[16]{}, b[16]{};
    if (fn(q, a) != a || !mml_rotation(q, b, 1)) return false;
    for (unsigned i = 0; i != 16; ++i)
        if (!(std::abs(a[i] - b[i]) < 1.e-6f)) return false;
    return true;
}

// The reviewed TestMoveColl functions allocate a fresh descriptor on their
// own stack. Only its output fields are consumed after TestPanak returns.
// The six interior sites load the release distance in the selected normal.
template<typename F>
uintptr_t collide(Sweep *p, bool local, F next) {
    if (!context.tick) return next();
    const float dt = context.seconds;
    const auto previous = Hf1ContactTeb;
    const auto skin = Hf1Skin;
    float fall = 0.f;
    if (context.actor) std::memcpy(&fall, static_cast<unsigned char *>(context.actor) + 0x4e0, sizeof fall);
    Hf1Skin = mml_sweep_short(p, dt, context.action, local, fall);
    Hf1ContactTeb = Hf1Skin > 0 ? NtCurrentTeb() : nullptr;
    auto hit = next();
    if (hit && Hf1TravelTeb == NtCurrentTeb() && Hf1Travel && Hf1Travel->ran) {
        auto *bytes = reinterpret_cast<const unsigned char *>(p);
        unsigned pass = 0;
        if (!local) std::memcpy(&pass, bytes + 0x88, sizeof pass);
        if (pass == 1) {
            float normal[3];
            std::memcpy(normal, bytes + 0x50, sizeof normal);
            mml_travel_contact(Hf1Travel, p->centers[0], p->direction, normal);
        } else {
            Hf1Travel->contact = 2;
        }
    }
    Hf1ContactTeb = previous;
    Hf1Skin = skin;
    return hit;
}
uintptr_t onSweep(void *world, Sweep *p) {
    return collide(p, false, [=]{ return sweep(world, p); });
}
uintptr_t onOwner(void *world, void *objects, Sweep *p) {
    return collide(p, true, [=]{ return inOwner(world, objects, p); });
}
} // namespace

extern "C" void Hf1WalkerAdd(unsigned char *element, float x, float y, float z) {
    Travel state{{x,y,z}};
    state.actor = reinterpret_cast<uintptr_t>(element);
    state.frame = host::pacing::service.sample.steps;
    std::memcpy(&state.model, element + 0x50, sizeof state.model);
    std::memcpy(state.position, element + 0x1c, sizeof state.position);
    mml_pedestrian_step(&state, history, pacing::previousDuration());
    std::memcpy(element + 0x1c, state.position, sizeof state.position);
}

extern "C" float Hf1PedalStep(const unsigned char *vehicle, unsigned parking, float command) {
    // The released handbrake takes a separate path that zeroes both
    // fields. An idle service pedal cannot accumulate time in sleep.
    if (!parking && command == 0.f) return 0.f;
    uint64_t model;
    float prior, limit;
    std::memcpy(&model, vehicle + 0x418, sizeof model);
    std::memcpy(&prior, vehicle + (parking ? 0x488 : 0x49c), sizeof prior);
    std::memcpy(&limit, vehicle + (parking ? 0x484 : 0x498), sizeof limit);
    if (parking) std::memcpy(&command, vehicle + 0x480, sizeof command);
    return mml_pedal_step(pedals[parking], reinterpret_cast<uintptr_t>(vehicle), model,
                          host::pacing::service.sample.steps, prior, Hf1TimePrecise * .001, limit, command);
}

static BodyRates bodyRates(const unsigned char *vehicle) {
    BodyRates rates;
    std::memcpy(rates.linear, vehicle + 0x21ec, sizeof rates.linear);
    std::memcpy(rates.angular, vehicle + 0x4f0, sizeof rates.angular);
    return rates;
}

extern "C" float Hf1Displacement(const unsigned char *vehicle, BodyRates *delta, float dt) {
    const auto end = bodyRates(vehicle);
    return mml_drive_step(delta, &beginRates, &end, dt);
}

bool integrate(void *v, float dt, float drag, float front, float rear, float f, float r, Solver next) {
    if (Hf1TickTeb != NtCurrentTeb()) return next(v, dt, drag, front, rear, f, r);
    // The telemetry at Move entry keeps the commanded end points.
    // Give only the force solve the mean input for this substep.
    auto *vehicle = static_cast<unsigned char *>(v);
    const auto key = reinterpret_cast<uintptr_t>(v);
    const auto frame = host::pacing::service.sample.steps;
    uint64_t model;
    std::memcpy(&model, vehicle + 0x418, sizeof model);
    struct Input {
        unsigned char *field;
        float command, mean;
        ~Input() {
            if (mean != command && !std::memcmp(field, &mean, sizeof mean))
                std::memcpy(field, &command, sizeof command);
        }
    };
    Input inputs[]{{vehicle + 0x6a0}, {vehicle + 0x504}};
    for (unsigned i = 0; i != 2; ++i) {
        auto &a = inputs[i];
        std::memcpy(&a.command, a.field, sizeof a.command);
        a.mean = a.command > 0.f ? mml_pedal_mean(pedals[i], key, model, frame, a.command, dt) : a.command;
        if (a.mean != a.command) std::memcpy(a.field, &a.mean, sizeof a.mean);
    }
    const auto old = beginRates;
    const auto thread = Hf1SolveTeb;
    beginRates = bodyRates(vehicle);
    Hf1SolveTeb = NtCurrentTeb();
    const bool result = next(v, dt, drag, front, rear, f, r);
    Hf1SolveTeb = thread;
    beginRates = old;
    return result;
}

extern "C" float Hf1FuelStep(const void *vehicle, float amount, float delta) {
    return mml_fuel_step(tanks, reinterpret_cast<uintptr_t>(vehicle),
                         host::pacing::service.sample.steps, amount, delta);
}

extern "C" float *Hf1ChassisStep(float *pos, const float *matrix, const unsigned char *vehicle,
                                 const float *displacement, unsigned retry) {
    Motion m{};
    m.vehicle = reinterpret_cast<uintptr_t>(vehicle);
    std::memcpy(&m.model, vehicle + 0x418, sizeof m.model);
    m.frame = host::pacing::service.sample.steps;
    std::memcpy(m.position, pos, sizeof m.position);
    std::memcpy(m.pivot, vehicle + 0x468, sizeof m.pivot);
    std::memcpy(m.step, displacement, sizeof m.step);
    m.retry = retry;
    mml_chassis_step(chassis, &m, matrix);
    std::memcpy(pos, m.position, sizeof m.position);
    return pos;
}

bool splice(MotionBlock block, void (*detour)(), void *&original, void *&resume) {
    if (!block) return false;
    resume = block.resume;
    return MH_CreateHook(block.first, reinterpret_cast<void *>(detour), &original) == MH_OK &&
           MH_QueueEnableHook(block.first) == MH_OK;
}

bool splice(void *site, unsigned bytes, void (*detour)(), void *&original, void *&resume) {
    if (!site) return false;
    return splice({site, static_cast<unsigned char *>(site) + bytes}, detour, original, resume);
}

bool install(const MotionSites &s) {
    if (!s.complete() || !checkMatrix(reinterpret_cast<Rotation>(s.rotation))) return false;
    camera = s.menu;
    precision = {};
    animation = s.animation;
    const auto &a = s.animation;
    const auto &r = s.record;
    const auto &trials = s.trials;
    const auto &f = s.fragments;
    boxMotion = f.boxMotion;
    wheelMotion = f.wheelMotion;
    normalStep = s.rigid.normal;
    randomInt = reinterpret_cast<Random>(trials.random);
    traceDecisions = GetEnvironmentVariableW(L"MML_HF1_STATE", nullptr, 0) != 0;
#define SPLICE(site, bytes, name) splice(site, bytes, Hf1Gate##name, Hf1Old##name, Hf1Next##name)
#define BLOCK(site, name) splice(site, Hf1Gate##name, Hf1Old##name, Hf1Next##name)
    // Controlled A/B runs only. Leave the vehicle and material settings alone.
    wchar_t flat[2]{};
    const bool smooth = traceDecisions && GetEnvironmentVariableW(L"MML_HF1_SMOOTH_ROAD", flat, 2) == 1 &&
                        *flat == L'1';
    if (smooth && !SPLICE(s.roughness, 5, FlatTest)) return false;
    if (!installRoad(s.road, traceDecisions, smooth) || !installDrive(s.drive) ||
        !installFollowing(s.following)) return false;
    return add(camera.camera, onCamera, &cameraTick) && add(s.rotation, onRotation, &rotation) &&
           add(s.scale, onScale, &recorderScale) && add(r.tick, onRecord, &recorderTick) &&
           SPLICE(r.eye, 5, RecordEye) && SPLICE(r.target, 5, RecordTarget) &&
           BLOCK(r.eyePoint, CurveEye) && BLOCK(r.atPoint, CurveTarget) &&
           SPLICE(r.direction, 20, CurveDelta) &&
           SPLICE(r.human, 5, RecordHuman) && SPLICE(r.blend, 8, RecordBlend) &&
           SPLICE(r.track, 10, RecordTrack) && SPLICE(r.actor, 5, RecordActor) &&
           SPLICE(r.vehicle, 5, RecordVehicle) && SPLICE(r.speed, 10, RecordSpeed) &&
           SPLICE(r.prop, 5, RecordProp) &&
           SPLICE(r.humanStart, 9, RecordHumanStart) && SPLICE(r.actorStart, 9, RecordActorStart) &&
           BLOCK(r.vehicleStart, RecordVehicleStart) && BLOCK(r.propStart, RecordPropStart) &&
           add(a.model, onModelTick, &modelTick) && add(a.set, onSetTick, &setTick) &&
           SPLICE(a.blend, 5, AnimBlend) && SPLICE(a.transition, 5, AnimTransition) &&
           SPLICE(a.weight, 8, Track) && SPLICE(a.previous, 6, Previous) &&
           SPLICE(a.rest, 6, Rest) && SPLICE(a.left, 6, Left) &&
           SPLICE(a.position, 5, AnimPosition) && SPLICE(a.rotation, 5, AnimRotation) &&
           SPLICE(a.scale, 5, AnimScale) &&
           add(s.sweep, onSweep, &sweep) && add(s.inOwner, onOwner, &inOwner) &&
           SPLICE(s.movement, 9, Walk) && SPLICE(s.vehicle, 9, Drive) &&
           SPLICE(s.stride, 5, Stride) && SPLICE(s.travel, 26, Travel) &&
           SPLICE(s.airProbe, 5, AirProbe) &&
           SPLICE(s.vehicleUpdate, 9, Body) &&
           SPLICE(s.manualBrake, 16, ManualBrake) && SPLICE(s.autoBrake, 16, AutoBrake) &&
           SPLICE(s.reverseBrake, 16, ReverseBrake) && SPLICE(s.parkingBrake, 16, ParkingBrake) &&
           SPLICE(s.clutchSelect, 8, ClutchSelect) &&
           BLOCK(s.displacement, Displacement) &&
           SPLICE(s.fuel, 9, Fuel) && SPLICE(s.fuelLeak, 24, FuelLeak) &&
           SPLICE(s.chassis, 57, Chassis) && SPLICE(s.chassisHit, 57, ChassisHit) &&
           SPLICE(s.turnAngle, 5, TurnAngle) &&
           SPLICE(s.decelerate, 5, SlowDown) && SPLICE(s.accelerate, 5, SpeedUp) &&
           SPLICE(s.turn, 5, Turn) && SPLICE(s.turnLimit, 5, TurnLimit) &&
           SPLICE(s.recoil, 5, Recoil) && SPLICE(s.alpha, 5, Alpha) &&
           SPLICE(s.playerRate, 25, PlayerRate) &&
           SPLICE(s.scriptInterval, 5, ScriptInterval) &&
           SPLICE(s.blockEntry, 5, BlockEntry) && SPLICE(s.blockCommand, 5, BlockCommand) &&
           SPLICE(s.blockReturn, 9, BlockReturn) &&
           SPLICE(s.blockDelay, 9, BlockDelay) &&
           SPLICE(s.blockFade, 6, BlockFade) &&
           SPLICE(s.blockVolume, 5, BlockVolume) &&
           installShots(s.shot) && SPLICE(s.projectile, 54, Projectile) &&
           SPLICE(s.shot.rank, 8, ShotRank) &&
           BLOCK(s.shot.spring, Scatter) &&
           SPLICE(trials.panic, 5, TrialPanic) && SPLICE(trials.scream, 5, TrialScream) &&
           SPLICE(trials.crouch, 5, TrialCrouch) && SPLICE(trials.stumble, 5, TrialStumble) &&
           SPLICE(trials.idle, 5, TrialIdle) && SPLICE(trials.look, 5, TrialLook) &&
           SPLICE(trials.search, 5, TrialSearch) && SPLICE(trials.back, 5, TrialBack) &&
           SPLICE(trials.horn, 6, TrialHorn) &&
           SPLICE(s.pedTime, 5, PedTime) && SPLICE(s.pedFade, 5, PedFade) &&
           SPLICE(s.pedFall, 5, PedFall) && SPLICE(s.pedDrop, 16, PedDrop) &&
           SPLICE(f.debrisTime, 5, DebrisTime) && SPLICE(f.glassTime, 5, GlassTime) &&
           SPLICE(f.debrisMove, 31, DebrisMove) && SPLICE(f.glassMove, 55, GlassMove) &&
           SPLICE(f.bodyRun, 5, BodyRun) && SPLICE(f.bodyTime, 5, BodyTime) &&
           SPLICE(f.bodyShow, 9, BodyShow) && SPLICE(f.bodyRest, 5, BodyRest) &&
           add(f.bodyMove, onPhysicalMove, &physicalMove) &&
           add(s.rigid.ai, onRigidAI, &rigidAI) && add(s.rigid.step, onRigidStep, &rigidStep) &&
           SPLICE(s.rigid.time, 5, RigidTime) && SPLICE(s.rigid.delay, 18, RigidDelay) &&
           SPLICE(s.pedStep, 42, PedStep) &&
           SPLICE(s.fireEnd, 7, FireEnd) && SPLICE(s.fireRestart, 7, FireRestart) &&
           SPLICE(s.fireFoot, 7, FireFoot) && SPLICE(s.fireCar, 11, FireCar) &&
           SPLICE(s.weather.rain, 5, WeatherRain) && SPLICE(s.weather.alpha, 9, WeatherAlpha) &&
           SPLICE(s.weather.wind, 5, WeatherWind) && BLOCK(s.weather.sway, WeatherSway) &&
           SPLICE(s.cameraTime, 5, CameraTime) && SPLICE(s.cameraLook, 5, CameraLook) &&
           SPLICE(s.contact[0], 8, Legs) && SPLICE(s.contact[1], 8, BodySlide) &&
           SPLICE(s.contact[2], 8, Head) && SPLICE(s.contact[3], 8, LocalLegs) &&
           SPLICE(s.contact[4], 8, LocalBody) && SPLICE(s.contact[5], 8, LocalHead);
#undef BLOCK
#undef SPLICE
}

void scripts(int ms, double seconds, void (*next)(int)) {
    // SDK programs run after the game's own actors. Their whole counter
    // can differ by one because the SDK rounds the accumulated clock.
    if (!host::pacing::service.sample.active) return next(ms);
    const auto reported = host::pacing::service.sample.duration_ns;
    const auto ns = seconds * 1.e9;
    ScriptInterval interval(ms, std::abs(ns - reported) < 8. ? reported :
                                static_cast<unsigned>(std::llround(ns)));
    next(ms);
}

void tick(void *mission, int ms, void (*next)(void *, int)) {
    const auto ns = pacing::duration(MML_PACE_GAME, ms);
    if (!ns && !context.tick) return next(mission, ms);
    const auto saved = context;
    const auto previous = Hf1TickTeb;
    const auto oldMs = Hf1TimePrecise;
    const auto oldCarry = Hf1TimeCarry;
    const auto oldRate = Hf1PreviousRate;
    if (!previous) resetDrive();
    Hf1FireOwner = nullptr;
    Hf1RampActor = nullptr;
    context = {ns != 0, static_cast<float>(ns * 1.e-9), static_cast<unsigned>(ms)};
    Hf1TimeWhole = context.whole;
    Hf1TimeSeconds = context.seconds;
    Hf1TimePrecise = ns * 1.e-6;
    Hf1TimeMs = static_cast<float>(Hf1TimePrecise);
    Hf1TimeCarry = ns ? pacing::fraction() : 0.f;
    // C_game samples the last completed displacement before ticking
    // actors. Use that interval even when the next frame is a hitch.
    const auto prior = pacing::previousDuration();
    if (!prior) {
        resetShots();
        resetRoad();
        resetFollowing();
        std::memset(waits, 0, sizeof waits);
        std::memset(fragments, 0, sizeof fragments);
        std::memset(bodies, 0, sizeof bodies);
        std::memset(pedals, 0, sizeof pedals);
        std::memset(tanks, 0, sizeof tanks);
        std::memset(chassis, 0, sizeof chassis);
    }
    Hf1PreviousRate = ns ? static_cast<float>(1.e9 / (prior ? prior : ns)) : 0.f;
    Hf1TickTeb = ns ? NtCurrentTeb() : nullptr;
    ScriptInterval interval(context.whole, ns);
    next(mission, ms);
    Hf1TickTeb = previous;
    Hf1TimeWhole = saved.whole;
    Hf1TimeSeconds = saved.seconds;
    Hf1TimePrecise = oldMs;
    Hf1TimeMs = static_cast<float>(oldMs);
    Hf1TimeCarry = oldCarry;
    Hf1PreviousRate = oldRate;
    context = saved;
}

void move(void *actor, unsigned ms, void (*next)(void *, unsigned)) {
    if (!context.tick) return next(actor, ms);
    const auto saved = context;
    const auto previous = Hf1FallingTeb;
    const auto stride = Hf1StrideTeb;
    const auto travel = Hf1TravelTeb;
    auto *outer = Hf1Travel;
    const auto ramp = Hf1RampActor;
    Hf1RampActor = Hf1StrideTeb = Hf1TravelTeb = nullptr;
    auto *bytes = static_cast<const unsigned char *>(actor);
    Travel state{};
    const float landing = Hf1Landing;
    Hf1FallingTeb = nullptr;
    if (context.whole == ms) {
        unsigned action;
        std::memcpy(&action, bytes + 0x4d0, sizeof action);
        context.actor = actor;
        context.action = action;
        if (action == MML_HUMAN_STATE_MOVE || action == MML_HUMAN_STATE_AIR ||
            action == MML_HUMAN_STATE_RUN_JUMP) {
            if (ramp == actor) {
                float end, last[3];
                std::memcpy(&end, bytes + 0x504, sizeof end);
                std::memcpy(last, bytes + 0x4f8, sizeof last);
                if (mml_stride_mean(Hf1RampBegin, end, context.seconds, Hf1Rising, last, Hf1Stride))
                    Hf1StrideTeb = NtCurrentTeb();
            }
            state.dt = context.seconds;
            state.action = action;
            state.actor = reinterpret_cast<uintptr_t>(actor);
            state.frame = host::pacing::service.sample.steps;
            std::memcpy(&state.model, bytes + 0x88, sizeof state.model);
            std::memcpy(state.position, bytes + 0x30, sizeof state.position);
            if (pacing::previousDuration() && state.model) mml_travel_begin(&state, history);
            Hf1Travel = &state;
            Hf1TravelTeb = NtCurrentTeb();
        }
        if (action == MML_HUMAN_STATE_AIR && context.seconds < .016f) {
            Hf1Landing = context.seconds * (.01f / .016f);
            Hf1FallingTeb = NtCurrentTeb();
        }
        ++host::pacing::service.sample.actor_steps;
    } else {
        context.tick = false; // explicitly requested, independent model query
    }
    next(actor, ms);
    if (state.ran && state.model) {
        float actual[3];
        std::memcpy(actual, bytes + 0x30, sizeof actual);
        mml_travel_finish(&state, history, actual);
    }
    Hf1TravelTeb = travel;
    Hf1Travel = outer;
    Hf1StrideTeb = stride;
    Hf1FallingTeb = previous;
    Hf1Landing = landing;
    context = saved;
}
} // namespace hf1::motion
