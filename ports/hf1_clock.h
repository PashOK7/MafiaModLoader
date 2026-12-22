#pragma once
#include <cstdint>

// Private ABI to tools/race_rust/frame_clock. All clock inputs use the same
// monotonic nanoseconds. Only the original integer API receives whole ms.
namespace hf1::pacing {
struct Clock {
    uint64_t stamp, deadline, period;
    uint32_t elapsed, carry, whole;
};
struct Rates {
    uint64_t start, frames, steps;
    float fps, ticks;
};
struct SpeedKey {
    uint32_t time;
    int32_t position;
    float rate;
};
struct Tape {
    SpeedKey from, to;
    uint32_t real, previous, current, step, fraction;
};
static_assert(sizeof(SpeedKey) == 12 && sizeof(Tape) == 44);
static_assert(sizeof(Clock) == 40 && sizeof(Rates) == 32);
extern "C" {
void mml_clock_start(Clock *, uint64_t now, uint32_t cap, uint32_t firstMs);
void mml_clock_step(Clock *, uint64_t now, uint32_t maxMs, uint32_t fixtureNs);
uint32_t mml_scaled_interval(const Clock *, Tape *);
void mml_clock_display(Rates *, uint64_t now, uint64_t frames, uint64_t steps);
}
} // namespace hf1::pacing
