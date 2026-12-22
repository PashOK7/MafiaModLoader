#pragma once
#include "hf1.h"

namespace hf1::pacing {
using Timer = unsigned (*)(void *, unsigned, unsigned);
using Display = void (*)(void *);

void start(const PacingSites &sites);
void stop();
void reset();
unsigned step(unsigned loop, void *graph, unsigned limit, Timer native, bool safe, bool race = false);
unsigned credits(void *graph, Timer native);
unsigned duration(unsigned loop, unsigned milliseconds);
unsigned previousDuration();
unsigned worldDuration();
float fraction();
struct Tape;
bool scale(unsigned before, Tape &tape);
float sourceFraction();
double seconds(unsigned milliseconds);
bool present(unsigned loop, void *graph, Display native);
} // namespace hf1::pacing
