#include "hf1_time.h"
#include "../host/pacing.h"
#include <windows.h>
#include <MinHook.h>
#include <intrin.h>
#include <cmath>
#include <cfloat>
#include <cstring>

namespace hf1::motion {
namespace {
struct Flight {
    uint64_t key, tick;
    double position[3];
    float origin[3], direction[3];
};
struct Line {
    float from[3], delta[3];
    unsigned rest[10];
    float t;
    unsigned flags;
    float normal[3];
};
static_assert(sizeof(Flight) == 64 && offsetof(Line, t) == 0x40 && offsetof(Line, normal) == 0x48);
Flight flights[512]{};
ShotSites locations{};
struct Ray {
    float origin[3];
    uint64_t step;
    bool testing;
    bool retried, visited;
    bool sdkCast, sdkPart;
};
thread_local Ray ray;

void *(*dynamicLine)(void *, const float *, const float *, float *, float *, unsigned);
bool (*box)(void *, const float *, const float *, Line *);
int (*bone)(void *, const float *, const float *, float);
void (*lean)(void *, unsigned);
void (*scatterHit)(void *, void *, const Line *);
} // namespace

extern "C" {
void mml_flight_step(Flight *, const void *shot, uint64_t tick, double ms, float *to);
unsigned mml_box_continuation(const float *, const float *, const float *, const float *,
                              const float *, const float *, float *);
extern void *Hf1TickTeb;
extern unsigned Hf1TimeWhole;
extern double Hf1TimePrecise;
void *Hf1BoneTeb{};
float Hf1BoneLength{};
void *Hf1ScatterTeb{};
unsigned mml_lean_hit(const float *, const float *, const float *, const float *, float *);

void Hf1ShotStep(const void *shot, float *next) {
    std::memcpy(ray.origin, shot, sizeof ray.origin);
    ray.step = host::pacing::service.sample.steps;
    ray.visited = false;
    mml_flight_step(flights, shot, ray.step, Hf1TimePrecise, next);
}
}

namespace {
bool current() {
    return Hf1TickTeb == NtCurrentTeb() && ray.step == host::pacing::service.sample.steps;
}

void *onDynamic(void *world, const float *from, const float *dir, float *pos, float *normal, unsigned flags) {
    const bool saved = ray.testing;
    ray.testing = (ray.sdkCast || _ReturnAddress() == locations.trace) && current();
    ray.sdkCast = false;
    ray.retried = ray.visited;
    if (ray.testing) ray.visited = true;
    auto *result = dynamicLine(world, from, dir, pos, normal, flags);
    ray.testing = saved;
    return result;
}

bool onBox(void *world, const float *low, const float *high, Line *line) {
    if (ray.testing && line->t > 0) {
        const void *site = _ReturnAddress();
        if (site == locations.aabb || site == locations.obb) {
            const float *inverse = nullptr;
            if (site == locations.obb) {
                // Both corners are members of the same dynamic object.
                // The caller already used this inverse on both endpoints.
                const auto *bounds = reinterpret_cast<const unsigned char *>(low);
                std::memcpy(&inverse, bounds + (0x58 - 0x34), sizeof inverse);
            }
            if (mml_box_continuation(low, high, line->from, line->delta, ray.origin, inverse, line->normal)) {
                line->t = 0;
                return true;
            }
        }
    }
    return box(world, low, high, line);
}

void onLean(void *actor, unsigned ms) {
    auto *old = Hf1ScatterTeb;
    Hf1ScatterTeb = ms == Hf1TimeWhole ? Hf1TickTeb : nullptr;
    lean(actor, ms);
    Hf1ScatterTeb = old;
}

void onScatterHit(void *actor, void *object, const Line *line) {
    if (!ray.testing || _ReturnAddress() != locations.line) return scatterHit(actor, object, line);
    // A rejected narrow-phase hit asks the grid about this same ray
    // again, excluding another volume. It is still the same impulse.
    if (ray.retried) return;
    float sphere[4];
    std::memcpy(sphere, static_cast<const unsigned char *>(object) + 0x20, sizeof sphere);
    Line sample{};
    if (mml_lean_hit(sphere, ray.origin, line->from, line->delta, sample.delta))
        scatterHit(actor, object, &sample);
}

int onBone(void *skeleton, const float *from, const float *dir, float length2) {
    const bool playerShot = ray.sdkPart || _ReturnAddress() == locations.body;
    ray.sdkPart = false;
    if (!playerShot || !current() || !(length2 > 0))
        return bone(skeleton, from, dir, length2);
    // In this call the native plane intersection returns a fraction
    // of dir. A melee query to the same skeleton passes another bound.
    Hf1BoneLength = std::sqrt(length2);
    Hf1BoneTeb = NtCurrentTeb();
    const int part = bone(skeleton, from, dir, FLT_MAX);
    Hf1BoneTeb = nullptr;
    return part;
}
} // namespace

// SDK adapters call the original entry address even with the pacing client
// disabled. Consume the marker at entry, before a nested grid query can see it.
void *castBullet(BulletRay native, void *grid, const float *from, const float *delta,
                 float *point, float *normal, unsigned flags) {
    ray.sdkCast = true;
    __try { return native(grid, from, delta, point, normal, flags); }
    __finally { ray.sdkCast = false; }
}
int testBullet(BulletPart native, void *skeleton, const float *from, const float *delta, float length2) {
    float a[3], b[3];
    std::memcpy(a, from, sizeof a);
    std::memcpy(b, delta, sizeof b);
    ray.sdkPart = true;
    __try { return native(skeleton, a, b, length2); }
    __finally { ray.sdkPart = false; }
}

bool installShots(const ShotSites &s) {
    locations = s;
    auto hook = [](void *site, auto fn, auto &original) {
        return MH_CreateHook(site, reinterpret_cast<void *>(fn), reinterpret_cast<void **>(&original)) == MH_OK &&
               MH_QueueEnableHook(site) == MH_OK;
    };
    return hook(s.dynamic, onDynamic, dynamicLine) && hook(s.box, onBox, box) && hook(s.skeleton, onBone, bone) &&
           hook(s.scatter, onLean, lean) && hook(s.hit, onScatterHit, scatterHit);
}

void resetShots() {
    std::memset(flights, 0, sizeof flights);
    ray = {};
}
} // namespace hf1::motion
