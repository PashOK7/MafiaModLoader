#pragma once
#include "mml/mml.h"

namespace host {
struct PortCost { double sample, mean; };
struct PortHistory {
    float samples[600];
    uint32_t next, count, total, dirty;
    MmlFrameStats cache;
};
static_assert(sizeof(PortHistory) == 2452 && sizeof(PortCost) == 16);
extern "C" void mml_cost_tick(PortCost *);
extern "C" void mml_stats_push(PortHistory *, double seconds);
extern "C" void mml_stats_read(PortHistory *, const PortCost *, const PortCost *, const PortCost *, MmlFrameStats *);
PortCost &EngineOwnerCost(const MmlMod *owner);
void EngineOwnerCostsTick();
} // namespace host
