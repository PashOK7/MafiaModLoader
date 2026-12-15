#pragma once

#include <stdint.h>

namespace game {
constexpr uint32_t kContactStreamVersion = 2;
constexpr int kContactStreamWheels = 16;

struct WheelContactState {
    float hub[3], ground[3], support[3], normal[3], velocity[3], rolling[3];
    float travel[3], spring[2], roughness[5];
    uint32_t flags;
};

struct CarContactState {
    uint32_t car;
    float position[3], centre[3], velocity[3], turn[3], axes[9];
    float speed, rps, steer, step, clutch, launch_latch;
    int32_t gear, effective_gear;
    uint32_t gearbox_flags, wheel_count;
    WheelContactState wheels[kContactStreamWheels];
};

// Local\MmlContact-<process id>. Each payload has one writer and an even
// sequence outside writes. An input can target only the immediately preceding
// state. A new mapping stays inactive until its body and version are ready.
struct ContactStream {
    uint32_t version;
    volatile long active, state_sequence, input_sequence;
    int32_t for_state;
    float steering;
    // Applied during the mission tick, published with its resulting state.
    uint32_t pending_applied;
    float pending_steering;
    uint32_t applied;
    float last_steering;
    int64_t state_qpc;
    CarContactState state;
    float accelerator, pending_accelerator, last_accelerator;
};
} // namespace game
