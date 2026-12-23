// Deterministic driver, including native failures that are difficult to
// arrange on demand in a live car. Built for both game pointer widths.
#include "host.h"
#include <algorithm>
#include <array>
#include <cstdlib>

namespace {
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "gearbox line %d: %s\n", __LINE__, #expr); std::exit(1); } } while (0)
int player, other, first, second;
auto *a = reinterpret_cast<MmlMod *>(&first);
auto *b = reinterpret_cast<MmlMod *>(&second);
struct Transmission {
    int selected = 1, engaged = 1;
    unsigned char automatic = 1;
    float limit = .75f;
};
struct Car { int model; Transmission v; } car{};
int seat, driveCalls, selectCalls, pedalCalls;
bool broken, unsafeSpeed, gone, pass, fault, failReentry;
bool revokeDuringCollect, revokeDuringInput;
int nativeMode, nativeUp;
float nativePedal = .75f;
std::array<float, 60> held{}, pressed{};

#ifdef _WIN64
void Input(void *actor, unsigned ms, float *h, float *p) {
#else
void __fastcall Input(void *actor, void *, unsigned ms, float *h, float *p) {
#endif
    CHECK(actor && ms == 17 && h == held.data() && p == pressed.data());
    ++driveCalls;
    nativeMode = p[57] > 0;
    nativeUp = p[45] || p[46] || p[47] || p[48];
    CHECK(p[49] == 1 && h[55] == .25f && h[56] == .5f);
    car.v.limit = nativePedal;
    if (revokeDuringInput) host::GearboxModGone(a);
}
void Drive(void *driver = &player) {
    auto before = pressed;
    int previous = driveCalls;
    host::GearboxDrive(driver, 17, held.data(), pressed.data(), reinterpret_cast<host::NativeDrive>(&Input));
    CHECK(driveCalls == previous + 1 && pressed == before);
}
int Select(void *v, int gear) {
    CHECK(v == &car.v && gear >= -1 && gear <= 4 && !car.v.automatic);
    ++selectCalls;
    if (unsafeSpeed) return 0;
    if (!broken) car.v.selected = gear;
    return 1;
}
int Pedal(void *v, float coupling) {
    CHECK(v == &car.v && coupling >= 0 && coupling <= 1);
    ++pedalCalls;
    car.v.limit = coupling * coupling;
    return 1;
}
int Provide(void *target, uint32_t ms, const MmlGearboxState *s, MmlGearboxControl *c, void *u) {
    CHECK(target == &car && ms == 17 && s->size == sizeof *s && s->drive.gear_max == 4 && u == &second);
    CHECK(c->size == sizeof *c && !c->flags);
    failReentry = !host::GearboxProvider(b, 0, nullptr, nullptr);
    if (revokeDuringCollect) host::GearboxModGone(a);
    c->flags = MML_GEARBOX_GEAR;
    c->gear = 2;
    return !pass;
}
MmlGearboxState State() {
    MmlGearboxState s{sizeof s};
    CHECK(host::GearboxState(&car, &s));
    return s;
}
}

namespace host {
DWORD MainThread() { return GetCurrentThreadId(); }
void Log(MmlLogLevel, const char *, const char *, ...) {}
void *HumanPlayer() { return &player; }
int MissionState() { return MML_MISSION_RUNNING; }
void *RoadSeatOf(void *who, int *out) { *out = seat; return who == &player && !gone ? &car : nullptr; }
bool ParseActor(const std::string &, void **, std::string *) { return false; }
const char *ModIdOf(const MmlMod *) { return "test"; }
bool ModCall(MmlMod *owner, void (*fn)(void *), void *user, const char *) {
    CHECK(owner == b);
    if (fault) { GearboxModGone(owner); return false; }
    fn(user);
    return true;
}
bool HookAdd(MmlMod *, uintptr_t, void *, void **, std::string *) { std::abort(); }
GearboxNative GearboxAdapter() {
    return {reinterpret_cast<void *>(&Input), offsetof(Car, v), offsetof(Transmission, automatic),
        offsetof(Transmission, limit), Select, Pedal};
}
int CarDriveState(void *target, MmlCarDriveState *state) {
    CHECK(!gone && target == &car && state && state->size == sizeof *state);
    state->gear = car.v.selected;
    state->gear_effective = car.v.engaged;
    state->gear_max = 4;
    return 1;
}
}

int main() {
    using namespace host;
    pressed.fill(1);
    held[55] = .25f;
    held[56] = .5f;
    GearboxRouted(reinterpret_cast<void *>(&Input));
    CHECK(GearboxInstall());
    Drive();
    CHECK(nativeMode && nativeUp && car.v.automatic && !selectCalls && !pedalCalls);
    MmlGearboxControl c{sizeof c, MML_GEARBOX_GEAR | MML_GEARBOX_CLUTCH, 3, .5f};
    CHECK(GearboxSet(a, &car, 5, &c));
    Drive(&other);
    CHECK(!selectCalls && !pedalCalls && car.v.automatic);
    Drive();
    auto s = State();
    CHECK(!nativeMode && !nativeUp && !s.automatic && s.target == 3 && s.result == MML_GEARBOX_ACCEPTED);
    CHECK(s.drive.gear == 3 && s.drive.gear_effective == 1 && s.pedal == .5f && s.clutch_limit == .25f);
    car.v.engaged = 3;
    Drive();
    CHECK(selectCalls == 1 && State().drive.gear_effective == 3);
    for (auto bad : {MmlGearboxControl{0, 1, 0, 0}, {sizeof c, 0, 0, 0}, {sizeof c, 1, -2, 0},
                     {sizeof c, 1, 5, 0}, {sizeof c, 6, 0, 0}, {sizeof c, 8, 0, 2}, {sizeof c, 16, 0, 0}})
        CHECK(!GearboxSet(a, &car, 5, &bad));
    CHECK(!GearboxSet(a, &other, 5, &c));
    Drive();
    CHECK(State().target == 3);
    c.gear = 0;
    CHECK(GearboxSet(a, &car, 5, &c));
    Drive();
    CHECK(State().drive.gear == 0);
    c.gear = 4;
    CHECK(GearboxSet(a, &car, 5, &c));
    broken = true;
    Drive();
    CHECK(State().result == MML_GEARBOX_REFUSED && !car.v.selected);
    broken = false;
    unsafeSpeed = true;
    Drive();
    CHECK(State().result == MML_GEARBOX_REFUSED && !car.v.selected);
    unsafeSpeed = false;
    Drive();
    CHECK(State().result == MML_GEARBOX_ACCEPTED && car.v.selected == 4);
    CHECK(GearboxProvider(b, 5, Provide, &second));
    Drive();
    CHECK(failReentry && State().target == 4); // earlier registration won
    CHECK(GearboxProvider(b, 6, Provide, &second));
    Drive();
    CHECK(State().target == 2 && car.v.limit == .25f); // independent clutch
    pass = true;
    Drive();
    CHECK(State().target == 4);
    pass = false;
    Drive();
    CHECK(State().target == 2);
    fault = true;
    Drive();
    CHECK(State().target == 4);
    fault = false;
    GearboxModGone(a);
    CHECK(State().flags == 0 && car.v.automatic && car.v.limit == .75f);
    Drive();
    CHECK(nativeMode && nativeUp && car.v.selected == 4);
    c.flags = MML_GEARBOX_MANUAL;
    CHECK(GearboxSet(a, &car, 0, &c));
    Drive();
    CHECK(!nativeMode && nativeUp && !car.v.automatic);
    seat = 1;
    GearboxTick();
    CHECK(!GearboxSet(a, &car, 0, &c) && car.v.automatic);
    seat = 0;
    Drive();
    CHECK(!State().flags);
    CHECK(GearboxProvider(b, 1, Provide, &second));
    Drive();
    CHECK(State().target == 2);
    GearboxMissionClose();
    CHECK(car.v.automatic);
    Drive();
    CHECK(State().target == 2);
    gone = true;
    GearboxActorGone(&car);
    GearboxModGone(b);
    gone = false;
    car.v.automatic = 1;
    Drive();
    CHECK(State().flags == 0 && car.v.automatic);
    c.flags = MML_GEARBOX_AUTOMATIC | MML_GEARBOX_CLUTCH;
    car.v.automatic = 0;
    CHECK(GearboxSet(a, &car, 0, &c));
    Drive();
    CHECK(car.v.automatic && car.v.limit == .25f);
    car.v.limit = .2f; // another native writer has taken over
    CHECK(GearboxSet(a, nullptr, 0, nullptr));
    CHECK(!car.v.automatic && car.v.limit == .2f);
    // A fault can release a different mod through a nested game callback.
    // Already collected controls must not outlive their owner, even for one tick.
    car.v.automatic = 1;
    c = {sizeof c, MML_GEARBOX_GEAR | MML_GEARBOX_CLUTCH, 3, .5f};
    CHECK(GearboxSet(a, &car, 5, &c));
    CHECK(GearboxProvider(b, 1, Provide, &second));
    pass = revokeDuringCollect = true;
    const auto selects = selectCalls, pedals = pedalCalls;
    Drive();
    CHECK(nativeMode && nativeUp && car.v.automatic && car.v.limit == nativePedal);
    CHECK(!State().flags && selectCalls == selects && pedalCalls == pedals);
    pass = revokeDuringCollect = false;
    GearboxModGone(b);
    CHECK(GearboxSet(a, &car, 5, &c));
    Drive();
    CHECK(!car.v.automatic && car.v.limit == .25f && pedalCalls == pedals + 1);
    revokeDuringInput = true;
    Drive();
    CHECK(!State().flags && car.v.automatic && car.v.limit == nativePedal && pedalCalls == pedals + 1);
    std::puts("Gearbox OK");
}
