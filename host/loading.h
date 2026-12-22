#pragma once
#include "mml/mml.h"
#include <chrono>
#include <iterator>

// One service per host. Only the game thread enters it. Engine code reads
// plain values, never calls a mod or retains a pointer into mod storage.
namespace host::loading {
inline constexpr MmlLoadingPolicy defaults{
    sizeof(MmlLoadingPolicy), 0, 0, 24.f, 40.f, 2200, 1250, 3200, 1250, 3000, 900, 350
};

struct Service {
    uint32_t supported = 0;
    void (*snapshot)(MmlLoadingState &) = nullptr;
    int (*read)(const char *, uint32_t, void *, uint32_t, uint32_t *) = nullptr;
    const char *(*model)(uint32_t, MmlLoadingModel &) = nullptr;
    int (*prioritize)(const char *) = nullptr;
    MmlLoadingPolicy policy = defaults;
    MmlMod *owner[13]{};
    static_assert(MML_LOAD_HIDE_PROGRESS == (1u << (sizeof(owner) / sizeof(*owner) - 1)));

    uint32_t owned(MmlMod *mod) const {
        uint32_t result = 0;
        for (unsigned i = 0; i < std::size(owner); ++i)
            if (owner[i] == mod) result |= 1u << i;
        return result;
    }
    bool replace(MmlMod *mod, const MmlLoadingPolicy *request) {
        if (!mod || (request && request->size < sizeof(*request))) return false;
        const auto p = request ? *request : defaults;
        auto radius = [](float n) { return !n || (n >= 1 && n <= 1024); };
        auto budget = [](uint32_t n) { return !n || (n >= 100 && n <= 8000); };
        if ((p.mask & ~supported) || (p.disabled & ~p.mask) ||
            !radius(p.near_m) || !radius(p.step_m) ||
            !budget(p.block_us) || !budget(p.light_us) || !budget(p.model_menu_us) ||
            !budget(p.model_play_us) || !budget(p.stock_start_us) ||
            !budget(p.stock_menu_us) || !budget(p.stock_play_us)) return false;
        auto &q = policy;
        const auto was = owned(mod);
        if (p.mask & q.mask & ~was) return false;
        const auto change = was | p.mask;
        for (unsigned i = 0; i < std::size(owner); ++i)
            if (change & (1u << i)) owner[i] = p.mask & (1u << i) ? mod : nullptr;
        q.mask = (q.mask & ~was) | p.mask;
        q.disabled = (q.disabled & ~was) | p.disabled;
        auto set = [&](uint32_t group, auto field) {
            if (change & group) q.*field = (p.mask & group) && p.*field ? p.*field : defaults.*field;
        };
        set(MML_LOAD_BLOCKS, &MmlLoadingPolicy::near_m);
        set(MML_LOAD_BLOCKS, &MmlLoadingPolicy::step_m);
        set(MML_LOAD_BLOCKS, &MmlLoadingPolicy::block_us);
        set(MML_LOAD_LIGHTMAPS, &MmlLoadingPolicy::light_us);
        set(MML_LOAD_MODELS, &MmlLoadingPolicy::model_menu_us);
        set(MML_LOAD_MODELS, &MmlLoadingPolicy::model_play_us);
        set(MML_LOAD_STOCK, &MmlLoadingPolicy::stock_start_us);
        set(MML_LOAD_STOCK, &MmlLoadingPolicy::stock_menu_us);
        set(MML_LOAD_STOCK, &MmlLoadingPolicy::stock_play_us);
        return true;
    }
    void release(MmlMod *mod) {
        if (policy.mask) replace(mod, nullptr);
    }
    int state(MmlMod *mod, MmlLoadingState *out) const {
        if (!snapshot || !out || out->size < sizeof(*out)) return 0;
        MmlLoadingState s{};
        s.size = sizeof s;
        s.supported = supported;
        s.owned = owned(mod);
        s.claimed = policy.mask;
        s.policy = policy;
        snapshot(s);
        *out = s;
        return 1;
    }
};
inline Service service;

struct BlockStream {
    using Clock = std::chrono::steady_clock;
    float nearRadius = defaults.near_m, growth = defaults.step_m;
    std::chrono::microseconds slice{defaults.block_us};
    Clock::time_point start{};
    unsigned batches = 0, pending = 0, initial = 0, accepted = 0, scheduled = 0;
    bool running = false, inScan = false, seen = false;

    void begin(bool shown, Clock::time_point now) {
        inScan = true;
        start = now;
        scheduled = pending = 0;
        seen = false;
        if (shown) ++batches;
    }
    template<class InRange>
    bool allow(float nativeRadius, bool shown, Clock::time_point now, InRange range) {
        seen = true;
        // Never shrink the native deactivation radius. This is called
        // only for inactive blocks which passed the inner radius test.
        const float radius = nearRadius + growth * batches;
        if ((shown && scheduled && now - start >= slice) ||
            (radius < nativeRadius && !range(radius))) {
            ++pending;
            return false;
        }
        ++scheduled;
        return true;
    }
    bool end(bool shown) {
        inScan = false;
        if (shown) accepted += scheduled;
        else initial += scheduled;
        if (shown || seen) running = pending != 0;
        return !running;
    }
};
} // namespace host::loading
