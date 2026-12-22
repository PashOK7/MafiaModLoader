#pragma once
#include "mml/mml.h"

namespace host::pacing {
// All readers and writers are on the game thread. A frame hook must
// recheck the generation after invoking user code, including Present.
struct Service {
    MmlPacingState sample{};
    MmlMod *owner = nullptr;

    void start(uint32_t supported) {
        *this = {};
        sample.size = sizeof sample;
        sample.supported = supported;
        sample.policy.size = sizeof sample.policy;
    }
    void release(MmlMod *mod) {
        if (!mod || owner != mod) return;
        owner = nullptr;
        sample.policy = {sizeof(MmlPacingPolicy)};
        ++sample.generation;
    }
    bool replace(MmlMod *mod, const MmlPacingPolicy *p) {
        if (!mod || !sample.supported) return false;
        if (!p) { release(mod); return true; }
        if ((owner && owner != mod) || p->size < sizeof *p || !p->loops ||
            (p->loops & ~sample.supported) || p->reserved ||
            (p->max_fps && (p->max_fps < 20 || p->max_fps > 10000))) return false;
        if (owner == mod && sample.policy.loops == p->loops && sample.policy.max_fps == p->max_fps)
            return true;
        owner = mod;
        sample.policy = {sizeof *p, p->loops, p->max_fps, 0};
        ++sample.generation;
        return true;
    }
    bool state(MmlMod *mod, MmlPacingState *out) const {
        if (!mod || !sample.supported || !out || out->size < sizeof *out) return false;
        *out = sample;
        out->owned = mod == owner;
        return true;
    }
};
inline Service service;
} // namespace host::pacing
