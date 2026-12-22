// Hf1 x64. Keep one game input sample, vehicle update, sound pass,
// fuel payment, rest check and SDK override. Resolve rapid automatic
// gear changes inside the native drive section of C_Vehicle::Tick.
#include "hf1_time.h"
#include <windows.h>
#include <cstddef>
#include <cstring>

namespace hf1::motion {
namespace {
using Bytes = unsigned char;
using Throttle = bool (*)(void *, float, bool);
using Brake = bool (*)(void *, float);
using Steer = void (*)(void *, float);
Throttle setPower{};
Brake setBrake{};
Steer steer{};

template<typename T>
T read(const Bytes *p) {
    T value;
    std::memcpy(&value, p, sizeof value);
    return value;
}

struct Drive {
    float seconds, speed, gravity, brake, parking, throttle, idle, inertia, moment, boost;
    unsigned flags;
    float mass;
    float stiffness[16];
};
static_assert(sizeof(Drive) == 112);
struct Steering {
    float seconds, speed, top, slow, fast, backSlow, backFast, angle, command, limit;
    unsigned analog;
    float target, centre;
};
static_assert(sizeof(Steering) == 52 && offsetof(Steering, analog) == 40);
struct Pedals {
    float gas, brake, power, pressure;
    int gear;
};
Pedals controls;
struct alignas(16) Plan {
    float operands[4][4]; // XMM2, XMM7, XMM9, XMM14 live into e99c2
    float step;
    void *stack;
    Pedals input;
    float seconds;
    double distance;
    unsigned parts, done;
    bool called, owned;
    float command, limit, target;
    bool turning;
};
static_assert(offsetof(Plan, step) == 64);
Plan plan;
} // namespace

extern "C" {
unsigned mml_drive_parts(const Drive *);
unsigned mml_steering(Steering *);
extern void *Hf1TickTeb;
extern float Hf1TimeSeconds;
void *Hf1DrivePending{}, *Hf1DriveNow{};
void *Hf1SteerUsed{};

#define GATE(name) void Hf1Gate##name(); void *Hf1Old##name{}, *Hf1Next##name{}
GATE(DriverPedals);
GATE(DriveStart);
GATE(DriveEnd);
GATE(SteerFinal);
#undef GATE

bool Hf1DriverPedals(Bytes *v, float brake, float gas) {
    const bool ok = setBrake(v, brake);
    Hf1DrivePending = nullptr;
    if (ok && !Hf1DriveNow && Hf1TimeSeconds > 0.f && gas >= 0.f && gas <= 1.f &&
        brake >= 0.f && brake <= 1.f && !(read<unsigned>(v + 0xc0) & ~2u)) {
        // Remember both raw pedals, before the automatic gearbox maps
        // them to pressure and torque. Later overrides invalidate them.
        controls = {gas, brake, read<float>(v + 0x474), read<float>(v + 0x6a0), read<int>(v + 0x644)};
        Hf1DrivePending = v;
    }
    return ok;
}

Plan *Hf1DriveStart(Bytes *v, float seconds, void *stack) {
    Hf1DrivePending = nullptr;
    // At ea74d the stock code wakes an unlocked vehicle immediately
    // if SetPower exceeded idle. Include that very first interval
    // without setting AWAKE ourselves or advancing a sleeping engine.
    const unsigned flags = read<unsigned>(v + 0x1d0);
    if (Hf1DriveNow || !v[0xe60] || !v[0x33c] || Hf1TimeSeconds != seconds ||
        (flags & 0x10000000u) || (!(flags & 1) && !(controls.power > read<float>(v + 0x28))) ||
        (read<unsigned>(v + 0xc0) & ~2u) ||
        controls.gear != read<int>(v + 0x644) || controls.power != read<float>(v + 0x474) ||
        controls.pressure != read<float>(v + 0x6a0)) return nullptr;
    Drive d{seconds, read<float>(v + 0x684), read<float>(v + 0x574), controls.pressure,
            read<float>(v + 0x504), controls.power, read<float>(v + 0x6d4),
            read<float>(v + 0x4ec), read<float>(v + 0x6b8), read<float>(v + 0x48),
            read<unsigned>(v + 0x6d0), read<float>(v + 0x6dc), {}};
    const unsigned count = read<unsigned>(v + 0x5ac);
    auto **wheels = read<Bytes **>(v + 0xe70);
    if (!wheels || count == 0 || count > 16) return nullptr;
    for (unsigned i = 0; i != count; ++i) {
        if (!wheels[i]) return nullptr;
        d.stiffness[i] = read<float>(wheels[i] + 0x94);
    }
    const unsigned parts = mml_drive_parts(&d);
    const auto target = read<float>(v + 0x70c);
    const bool turning = !read<unsigned>(v + 0xc0) && (target != 0.f || read<float>(v + 0x710) != 0.f);
    if (parts <= 1 && !turning) return nullptr;
    plan = {};
    plan.input = controls;
    plan.turning = turning;
    plan.command = plan.target = target;
    plan.limit = read<float>(v + 0x6f8);
    plan.stack = stack;
    plan.step = seconds / static_cast<float>(parts);
    plan.parts = parts;
    plan.seconds = seconds;
    Hf1DriveNow = v;
    return &plan;
}

Plan *Hf1DriveEnd(Bytes *v, void *stack) {
    if (plan.stack != stack) return nullptr;
    if (!plan.called || plan.owned || plan.parts == 1) {
        Hf1DriveNow = nullptr;
        return nullptr;
    }
    plan.distance += read<float>(v + 0x69c);
    ++plan.done;
    if (plan.done >= plan.parts) {
        const float total = static_cast<float>(plan.distance);
        std::memcpy(v + 0x69c, &total, sizeof total);
        std::memcpy(v + 0x5b0, &plan.seconds, sizeof plan.seconds);
        Hf1DriveNow = nullptr;
        return nullptr;
    }

    auto &c = plan.input;
    const int gear = read<int>(v + 0x644);
    if ((gear < 0) != (c.gear < 0) && v[0x5b4] && v[0xe60]) {
        // MotorRot has completed a direction change. Remap the
        // held actions immediately via the two native setters.
        setPower(v, c.gas, true);
        setBrake(v, c.brake);
    }
    c.gear = gear;
    v[0x1d0] &= 0xfd; // Tick clears AT_REST before evaluating the drive
    return &plan;
}
} // extern "C"

namespace {
void advanceSteering(Bytes *v, float seconds) {
    if (!plan.turning || read<unsigned>(v + 0xc0) || read<float>(v + 0x70c) != plan.target) return;
    Steering s{seconds, read<float>(v + 0x684), read<float>(v + 0x458),
               read<float>(v + 0x6f0), read<float>(v + 0x6f4), read<float>(v + 0x700),
               read<float>(v + 0x708), read<float>(v + 0x710), plan.command, plan.limit,
               v[0x580], 0.f, 0.f};
    if (!mml_steering(&s)) return;
    // Keep SetSteer's analog shaping. The native actuator still
    // computes the angle, left/right differential and local rotations.
    if (s.centre > 0.f) {
        const float neutral = 0.f;
        std::memcpy(v + 0x70c, &neutral, sizeof neutral);
        steer(v, s.centre);
    }
    plan.target = s.target;
    std::memcpy(v + 0x70c, &s.target, sizeof s.target);
    if (seconds > s.centre) steer(v, seconds - s.centre);
    Hf1SteerUsed = v;
}
} // namespace

bool vehicleStep(void *vehicle, float seconds, int (*overrideStep)(void *, float)) {
    if (Hf1DriveNow != vehicle || !vehicle || Hf1TickTeb != NtCurrentTeb() || seconds != plan.step)
        return overrideStep(vehicle, seconds) != 0;
    if (!plan.called) {
        plan.called = true;
        plan.owned = overrideStep(vehicle, plan.seconds) != 0;
    }
    if (!plan.owned) advanceSteering(static_cast<Bytes *>(vehicle), seconds);
    return plan.owned;
}

bool installDrive(const DriveSites &s) {
    setPower = reinterpret_cast<Throttle>(s.throttle);
    setBrake = reinterpret_cast<Brake>(s.brake);
    steer = reinterpret_cast<Steer>(s.steer);
#define HOOK(site, bytes, name) splice(site, bytes, Hf1Gate##name, Hf1Old##name, Hf1Next##name)
    return HOOK(s.control, 5, DriverPedals) && HOOK(s.start, 8, DriveStart) && HOOK(s.end, 7, DriveEnd) &&
           HOOK(s.steerCall, 5, SteerFinal);
#undef HOOK
}
void resetDrive() {
    Hf1DrivePending = Hf1DriveNow = Hf1SteerUsed = nullptr;
}
} // namespace hf1::motion
