// Hf1 x64. Keep the original camera's steering, look input, sphere
// tests, normalization, limits and final calls into LS3D. Only the
// time-dependent filters operate on these native samples.
#include "hf1_time.h"
#include "../host/pacing.h"
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace hf1::motion {
namespace {
using Bytes = unsigned char;
struct History {
    double last[3], input[3];
    uint64_t actor, tick;
    unsigned mode, channel;
};
struct Sample {
    uint64_t actor, tick;
    unsigned mode, channel;
    float old[3], input[3], seconds, filter, speed, stability;
    unsigned changed;
    float height;
};
static_assert(sizeof(History) == 72 && sizeof(Sample) == 72 && offsetof(Sample, height) == 68);
FollowingSites sites{};
History history[7]{};
unsigned calls[7]{};

template<class T> T read(const Bytes *p) {
    T value;
    std::memcpy(&value, p, sizeof value);
    return value;
}
} // namespace

extern "C" {
unsigned mml_camera_follow(History *, const Sample *, float *);
extern float Hf1TimeMs;

#define GATE(name) void Hf1Gate##name(); void *Hf1Old##name{}, *Hf1Next##name{}
GATE(FootView);
GATE(BehindView);
GATE(AroundView);
GATE(VelocityView);
GATE(CabinView);
GATE(BehindPitch);
GATE(VelocityPitch);
#undef GATE

// Work holds two aligned scratch triples at offsets 0 and 16.
// The assembly restores the unmodified registers on a native fallback.
int Hf1Follow(const Bytes *camera, unsigned site, float *work, float seconds) {
    if (seconds != Hf1TimeMs / 1000.f || !(seconds > 0.f)) return 0;
    const auto *actor = read<const Bytes *>(camera + (site ? 0x18 : 0x10));
    const auto *p = read<const float *>(camera + 0x30);
    if (!actor || (!p && site != 4)) return 0;
    Sample s{};
    s.actor = reinterpret_cast<uintptr_t>(actor);
    s.tick = host::pacing::service.sample.steps;
    s.mode = read<unsigned>(camera + 0x20);
    s.seconds = seconds;
    s.changed = camera[0x80];
    if (site && site != 4) {
        s.speed = read<float>(actor + 0x71c);
        s.stability = *sites.stability;
        s.height = p[0];
    }
    auto apply = [&](unsigned channel, const float *old, const float *input, float setting, float *output) {
        s.channel = channel;
        s.filter = setting;
        std::memcpy(s.old, old, sizeof s.old);
        std::memcpy(s.input, input, sizeof s.input);
        return mml_camera_follow(history + channel, &s, output) != 0;
    };
    if (site == 0) {
        const float distance[]{*sites.distance, 0.f, 0.f}, one[]{1.f, 0.f, 0.f};
        float result[3];
        if (!apply(0, sites.position, work, p[8], work) ||
            !apply(1, sites.direction, work+4, p[9], work+4) ||
            !apply(2, distance, one, p[9], result)) return 0;
        work[3] = result[0];
    } else if (site <= 3) {
        if (!apply(3, sites.position, work, p[8], work+4) ||
            !apply(4, sites.direction, work, p[9], work)) return 0;
        // The game reads these arrays again before the next view.
        std::memcpy(sites.direction, work, sizeof s.old);
        std::memcpy(sites.position, work+4, sizeof s.old);
    } else if (site == 4) {
        if (!apply(6, sites.tilt, work, 0.f, work)) return 0;
    } else {
        const float prior[]{work[3], 0.f, 0.f};
        if (!apply(5, prior, work, p[9], work)) return 0;
    }
    ++calls[site];
    return 1;
}
} // extern "C"

bool installFollowing(const FollowingSites &s) {
    sites = s;
#define HOOK(site, size, name) splice(s.site, size, Hf1Gate##name, Hf1Old##name, Hf1Next##name)
    return HOOK(foot, 0x2028dc-0x202793, FootView) &&
           HOOK(behind, 0x1fee3c-0x1fed20, BehindView) &&
           HOOK(around, 0x1ff56f-0x1ff4df, AroundView) &&
           HOOK(velocity, 0x1ffe15-0x1ffcfc, VelocityView) &&
           HOOK(cabin, 0x20054d-0x2004e9, CabinView) &&
           HOOK(pitch, 0x1feb77-0x1feb46, BehindPitch) &&
           HOOK(velocityPitch, 0x1ff9ca-0x1ff9a0, VelocityPitch);
#undef HOOK
}

void resetFollowing() {
    std::memset(history, 0, sizeof history);
}

void finishFollowing(void (*log)(const char *)) {
    if (log && (calls[0] || calls[1] || calls[2] || calls[3] || calls[4])) {
        char line[180];
        std::snprintf(line, sizeof line, "following foot=%u behind=%u around=%u velocity=%u cabin=%u pitch=%u/%u",
                      calls[0], calls[1], calls[2], calls[3], calls[4], calls[5], calls[6]);
        log(line);
    }
    std::memset(calls, 0, sizeof calls);
}
} // namespace hf1::motion
