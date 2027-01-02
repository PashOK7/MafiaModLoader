#pragma once

#include <cstdint>
#include <cstddef>
#include <dxgiformat.h>

namespace fsr {

// The all-ones value signifies device removal, including after an event
// wakes. A stale completion event by itself never proves ownership.
constexpr bool completed(uint64_t current, uint64_t expected) {
    return current != UINT64_MAX && current >= expected;
}

enum Texture { Color, Depth, Motion, Output, TextureCount };
constexpr const char *names[] = {"color", "depth", "motion", "output"};
constexpr DXGI_FORMAT formats[] = {
    DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT,
    DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT,
};
constexpr const char *inputFence = "input";
constexpr const char *outputFence = "result";

struct Setup {
    uint64_t id;
    uint32_t width, height, preset, version; // formerly reserved, zero lets the SDK select
};

struct Ready {
    uint64_t id, backend;
    uint32_t width, height, phaseCount, status;
    char provider[96];
};

inline unsigned versionChoice(double value) {
    return value == 3 ? 3u : value == 4 ? 4u : 0u;
}

// AMD supplies display names and opaque IDs in one device-specific query.
// Match only the requested major version of numeric provider names. Never
// cache IDs between devices or assume a particular enumeration order.
inline bool matchesVersion(const char *name, unsigned major) {
    return (major == 3 || major == 4) && name && name[0] == char('0' + major) &&
           name[1] == '.' && name[2] >= '0' && name[2] <= '9';
}

inline uint64_t providerId(unsigned major, const uint64_t *ids, const char *const *labels, size_t count) {
    for (size_t i = 0; i < count; ++i)
        if (ids[i] && matchesVersion(labels[i], major)) return ids[i];
    return 0;
}

inline bool usable(const Ready &ready, const Setup &setup) {
    return !ready.status && ready.id == setup.id && ready.backend &&
           ready.width && ready.height && ready.phaseCount &&
           ready.width <= setup.width && ready.height <= setup.height &&
           (!setup.version || matchesVersion(ready.provider, setup.version));
}

struct Frame {
    uint64_t id, setup, backend;
    float jitterX, jitterY, deltaMs, sharpness;
    float nearZ, farZ, fovY;
    uint32_t reset;
};

struct Result {
    uint64_t id, setup;
    uint32_t status, submitUs; // formerly reserved, zero for earlier workers
};

static_assert(sizeof(Setup) == 24 && sizeof(Ready) == 128);
static_assert(sizeof(Frame) == 56 && sizeof(Result) == 24);
}
