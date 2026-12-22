#pragma once

#include <cstdint>
#include <dxgiformat.h>

namespace fsr {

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
    uint32_t width, height, preset, reserved;
};

struct Ready {
    uint64_t id, backend;
    uint32_t width, height, phaseCount, status;
    char provider[96];
};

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
