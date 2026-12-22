// Hf1 x64. C_Vehicle::Move owns the solve and the game still chooses
// the material, tyre, profile and contact geometry for each wheel.
#include "hf1_time.h"
#include "../host/pacing.h"
#include <windows.h>
#include <MinHook.h>
#include <intrin.h>
#include <cstring>

namespace hf1::motion {
namespace {
using Bytes = unsigned char;
struct Profile {
    uint64_t car, wheel, model, tick;
    float flat, width, value, height, position, radius, travel;
    int32_t material;
};
struct Edge {
    uint64_t car, wheel, model, tick;
    int32_t material;
    float tail, end, limit, boundary;
};
struct Draw {
    uint64_t wheel;
    uint32_t state;
};
struct Support {
    float point[3], normal[3], centre[3], up[3], velocity[3], rotation[3];
    float rise, dt, native;
};
static_assert(sizeof(Profile) == 64 && sizeof(Edge) == 56 && sizeof(Draw) == 16 &&
              sizeof(Support) == 84 && offsetof(Support, rise) == 72);
struct Wheel { Bytes *ptr; unsigned flags; float original, surface, rise; int32_t material; };
struct Solve { Bytes *car; unsigned count; float dt; Wheel *wheel; };
Solve active{};
Edge edges[4096]{};
Draw draws[4096]{};
RoadSites sites{};
bool smoothRoad{};
unsigned seed{};
int (*consume)(){};
void *(*wheelTest)(Bytes *, void *, float, const void *, bool){};

template<typename T>
T read(const Bytes *p) {
    T value;
    std::memcpy(&value, p, sizeof value);
    return value;
}

Profile profile(const Bytes *v, const Bytes *w, unsigned flags) {
    Profile p{};
    p.car = reinterpret_cast<uintptr_t>(v);
    p.wheel = reinterpret_cast<uintptr_t>(w);
    p.model = read<uintptr_t>(v + 0x418);
    p.tick = host::pacing::service.sample.steps;
    std::memcpy(&p.flat, w + 0x1d0, 5 * sizeof(float));
    p.radius = read<float>(w + ((flags & MML_TIRE_PUNCTURED) ? 0x11c : 0x118));
    p.travel = read<float>(v + 0x69c);
    p.material = read<int32_t>(w + 0xc0);
    return p;
}
} // namespace

extern "C" {
extern void *Hf1TickTeb;
void *Hf1WheelTeb{};
float mml_road_point(Edge *, const Profile *, float *);
void mml_road_boundary(Edge *, const Profile *, float);
float mml_road_restart(Edge *, const Profile *);
float mml_road_velocity(const Support *);
unsigned mml_road_draw(Draw *, uint64_t, unsigned, unsigned);

float Hf1WheelVelocity(const Bytes *v, const Bytes *w, unsigned index, float native, float length) {
    if (active.car != v || index >= active.count || active.wheel[index].ptr != w || !(length > 0.f) ||
        !(read<unsigned>(w + 0x12c) & MML_TIRE_GROUNDED)) return native;
    // The local contact constraint assumes a stationary surface. Follow
    // the same moving-header test as the native bridge code at e4276.
    auto *surface = read<const Bytes *>(w + 0x130);
    if (!surface || (read<unsigned>(surface) & 0x10000)) return native;
    Support s;
    std::memcpy(s.point, w + 0x34, sizeof s.point);
    std::memcpy(s.normal, w + 0x4c, sizeof s.normal);
    std::memcpy(s.centre, v + 0x468, sizeof s.centre);
    std::memcpy(s.up, v + 0xe90, sizeof s.up);
    std::memcpy(s.velocity, v + 0x21ec, sizeof s.velocity);
    std::memcpy(s.rotation, v + 0x4f0, sizeof s.rotation);
    s.rise = active.wheel[index].rise;
    s.dt = active.dt;
    s.native = native;
    return mml_road_velocity(&s);
}

float Hf1RoadRestart(const Bytes *v, const Bytes *w) {
    auto p = profile(v, w, read<unsigned>(w + 0x12c));
    return mml_road_restart(edges, &p);
}
unsigned Hf1RoadRoll(const Bytes *wheel, unsigned index) {
    // Diagnostic runs still consume the original CRT draw.
    consume();
    return mml_road_draw(draws, reinterpret_cast<uintptr_t>(wheel), index, seed);
}

#define GATE(name) void Hf1Gate##name(); void *Hf1Old##name{}, *Hf1Next##name{}
GATE(WheelVelocity);
GATE(RoadOwn);
GATE(RoadMaterial);
GATE(RoadSeedX);
GATE(RoadSeedY);
GATE(RoadSeedZ);
GATE(RoadMatX);
GATE(RoadMatY);
GATE(RoadMatZ);
#undef GATE
}

namespace {
void *onWheels(Bytes *v, void *out, float dt, const void *gravity, bool settle) {
    const auto caller = _ReturnAddress();
    if (!settle || NtCurrentTeb() != Hf1TickTeb || (caller != sites.launch && caller != sites.rolling))
        return wheelTest(v, out, dt, gravity, settle);

    const unsigned count = read<unsigned>(v + 0x5ac);
    auto table = read<Bytes **>(v + 0xe70);
    if (!table || !count || count > MML_TELEMETRY_WHEELS) return wheelTest(v, out, dt, gravity, settle);
    const bool sample = !smoothRoad && read<float>(v + 0x30) != 0.f;
    Wheel saved[MML_TELEMETRY_WHEELS];
    for (unsigned i = 0; i != count; ++i) {
        auto *w = table[i];
        auto &slot = saved[i];
        slot.ptr = w;
        slot.rise = 0.f;
        slot.flags = read<unsigned>(w + 0x12c);
        if (!sample || (slot.flags & MML_TIRE_DETACHED)) continue;
        auto p = profile(v, w, slot.flags);
        slot.original = p.value;
        slot.material = p.material;
        slot.surface = mml_road_point(edges, &p, &slot.rise);
        std::memcpy(w + 0x1d8, &slot.surface, sizeof(float));
    }

    const auto old = active;
    const auto thread = Hf1WheelTeb;
    active = {v, count, dt, saved};
    Hf1WheelTeb = NtCurrentTeb();
    auto *result = wheelTest(v, out, dt, gravity, settle);
    Hf1WheelTeb = thread;
    active = old;
    if (table != read<Bytes **>(v + 0xe70) || count != read<unsigned>(v + 0x5ac)) return result;
    for (unsigned i = 0; i != count; ++i) {
        auto *w = table[i];
        const auto &slot = saved[i];
        if (w != slot.ptr || (slot.flags & MML_TIRE_DETACHED)) continue;
        // Only the contact queries see the rolling height. Keep the
        // engine's stored profile intact, including material resets.
        if (!sample || read<float>(w + 0x1d8) != slot.surface) continue;
        std::memcpy(w + 0x1d8, &slot.original, sizeof(float));
        if (read<int32_t>(w + 0xc0) != slot.material) {
            auto p = profile(v, w, read<unsigned>(w + 0x12c));
            mml_road_boundary(edges, &p, slot.surface);
        }
    }
    return result;
}

bool fixture(const RoadSites &s) {
    wchar_t text[12]{};
    const auto length = GetEnvironmentVariableW(L"MML_HF1_ROUGHNESS_SEED", text, 12);
    if (!length) return true;
    if (length > 10 || !s.draw[0]) return false;
    uint64_t n = 0;
    for (unsigned i = 0; i < length; ++i) {
        if (text[i] < L'0' || text[i] > L'9') return false;
        n = n * 10 + (text[i] - L'0');
    }
    if (n > UINT32_MAX) return false;
    seed = static_cast<unsigned>(n);
    auto *pc = static_cast<Bytes *>(s.draw[0]) + 6;
    consume = read<decltype(consume)>(pc + read<int32_t>(pc - 4));
#define ROLL(i, name) splice(s.draw[i], 6, Hf1Gate##name, Hf1Old##name, Hf1Next##name)
    return consume && ROLL(0, RoadSeedX) && ROLL(1, RoadSeedY) && ROLL(2, RoadSeedZ) &&
           ROLL(3, RoadMatX) && ROLL(4, RoadMatY) && ROLL(5, RoadMatZ);
#undef ROLL
}
} // namespace

bool installRoad(const RoadSites &s, bool diagnostics, bool smooth) {
    sites = s;
    smoothRoad = smooth;
    if (diagnostics) {
        if (!smooth && !fixture(s)) return false;
        wchar_t control[2]{};
        if (GetEnvironmentVariableW(L"MML_HF1_ROAD_CONTROL", control, 2) == 1 && *control == L'1') return true;
    }
    if (!smooth && (!splice(s.own, 7, Hf1GateRoadOwn, Hf1OldRoadOwn, Hf1NextRoadOwn) ||
                    !splice(s.material, 7, Hf1GateRoadMaterial, Hf1OldRoadMaterial, Hf1NextRoadMaterial)))
        return false;
    return splice(s.rate, 5, Hf1GateWheelVelocity, Hf1OldWheelVelocity, Hf1NextWheelVelocity) &&
           MH_CreateHook(s.wheels, reinterpret_cast<void *>(onWheels), reinterpret_cast<void **>(&wheelTest)) == MH_OK &&
           MH_QueueEnableHook(s.wheels) == MH_OK;
}

void resetRoad() {
    std::memset(edges, 0, sizeof edges);
}
} // namespace hf1::motion
