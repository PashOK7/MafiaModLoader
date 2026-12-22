// Hf1's city cache already owns every placement and its visibility.
// Defer only native activation. Each scan starts from the actual camera,
// so a changed mission, a destroyed prop or a teleport needs no queue.
#pragma once
#include "../host/loading.h"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>

namespace hf1::loading {
// The native parser owns the handle. Only OpenBin's private scene2
// file or LS3DF's single active 4DS loader can borrow a complete
// immutable entry. Keep the original parsing and boundary checks.
struct SceneCursor {
    const unsigned char *data = nullptr;
    uint32_t handle = UINT32_MAX, size = 0, position = 0;
    bool bind(uint32_t h, const unsigned char *p, uint32_t n) noexcept {
        if (data || h == UINT32_MAX || !p || n < 6 || n > (128u << 20) ||
            p[0] != 0x53 || p[1] != 0x4c) return false;
        uint32_t expected;
        std::memcpy(&expected, p + 2, 4);
        if (expected != n) return false;
        *this = {p, h, n, 0};
        return true;
    }
    bool bindModel(uint32_t h, const unsigned char *p, uint32_t n) noexcept {
        if (data || h == UINT32_MAX || !p || n < 18 || n > (128u << 20) ||
            std::memcmp(p, "4DS\0\x1d\0", 6)) return false;
        *this = {p, h, n, 0};
        return true;
    }
    bool owns(uint32_t h) const noexcept { return handle == h && data; }
    const unsigned char *take(uint32_t bytes) noexcept {
        if (!data || !bytes || bytes > size - position) return nullptr;
        auto *p = data + position;
        position += bytes;
        return p;
    }
    bool seek(int32_t distance, int method) noexcept {
        if (!data) return false;
        if (method == 1) return distance == 0; // FILE_CURRENT, GetPos
        if (method != 0 || uint32_t(distance) > size) return false;
        position = uint32_t(distance); // FILE_BEGIN, Descend
        return true;
    }
};

// LS3DF's two lists are mutable even within DeleteSound (SetOn may run
// between the probes). Search the live array every time. The x64 STL can
// compare several pointers at once, including in an unaligned array.
inline void *const *sectorSlot(void *const *items, unsigned count, void *sound) noexcept {
    if (!count) return nullptr;
    auto *end = items + count;
    auto *p = std::find(items, end, sound);
    return p == end ? nullptr : p;
}

// The wheel owns the ring. An empty ring means marks are disabled.
// The final element stays spare until Slaif has a successor to use.
// The vehicle and the vector may both disappear between two calls.
struct SkidPair {
    void *first = nullptr, *line = nullptr, *second = nullptr, *join = nullptr;
    unsigned char laying = 0, starting = 0, joined = 0, pad[5]{};
};
static_assert(sizeof(SkidPair) == 0x28 && offsetof(SkidPair, joined) == 0x22);
struct SkidRing {
    SkidPair *begin, *end, *limit;
    unsigned count() const {
        return begin && begin <= end && end <= limit && end - begin <= 256 ?
            static_cast<unsigned>(end - begin) : 0;
    }
    bool needs(unsigned cursor, unsigned target) const {
        const auto n = count();
        return n >= 2 && n < target && target <= 256 && cursor < n && cursor + 2 >= n;
    }
    using Grow = void *(*)(void *, void *, const void *);
    void append(const SkidPair &pair, Grow grow) {
        if (end == limit) grow(this, end, &pair);
        else *end++ = pair;
    }
};

// An early submission can expose a few of the original startup ticks
// while the script still owns the player. Keep only the old countdown's
// timer policy for that contiguous prefix. A completed update permits
// one timer call. Never skip an update or override the player lock.
struct LockedCountdown {
    int expected = -1, previous = -1;
    unsigned calls = 0, saved = 0, coalesced = 0, consecutive = 0;
    bool ended = false;
    bool canCombine(int remaining, unsigned ticks, std::chrono::steady_clock::duration age) const noexcept {
        return !ended && expected < 0 && calls && ticks == calls + 1 &&
               remaining > 0 && previous == remaining && consecutive < 2 &&
               age >= std::chrono::steady_clock::duration::zero() && age < std::chrono::milliseconds(16);
    }
    void completed(int left, unsigned ticks, bool shown = true) noexcept {
        if (ended) return;
        if (expected >= 0 || ticks != calls + 1 || left < 0 || left >= 10 ||
            (calls && previous != left + 1) || ticks + static_cast<unsigned>(left) > 10) {
            end();
            return;
        }
        if (shown) consecutive = 0;
        else { ++consecutive; ++coalesced; }
        expected = left;
    }
    void end() noexcept { expected = -1; ended = true; }
    bool consume(int left, bool locked) noexcept {
        if (expected < 0) return false;
        if (left != expected || !locked) {
            end();
            return false;
        }
        expected = -1;
        previous = left;
        ++calls;
        if (!left) end();
        return true;
    }
};

using host::loading::BlockStream;

// A slice of a verified archive entry, independent of the cursor and
// lifetime of the scene reader. Multi-state lighting is script-visible
// during loading, so only the single default lighting can be deferred.
struct LightData {
    std::shared_ptr<const unsigned char> bytes;
    uint32_t size = 0;
    static bool supported(const unsigned char *p, uint32_t n) noexcept {
        if (!p || n <= 16 || p[0] != 1 || p[1] != 0x21 || p[15] != 1) return false;
        uint32_t lods;
        std::memcpy(&lods, p + 3, 4);
        return lods && lods <= 10;
    }
    bool singleLevel() const noexcept { return supported(bytes.get(), size); }
    bool snapshot(const unsigned char *p, uint32_t n) noexcept {
        if (!supported(p, n)) return false;
        try {
            auto copy = std::make_shared_for_overwrite<unsigned char[]>(n);
            std::memcpy(copy.get(), p, n);
            bytes = {copy, copy.get()};
            size = n;
            return true;
        } catch (...) { return false; }
    }
};

struct LightReader {
    static constexpr uint32_t token = 0xfffffffeu;
    const LightData &data;
    uint32_t cursor = 0;
    bool failed = false;
    uint32_t read(void *out, uint32_t count) noexcept {
        if (failed || !out || count > data.size - cursor) {
            failed = true;
            return 0;
        }
        std::memcpy(out, data.bytes.get() + cursor, count);
        cursor += count;
        return count;
    }
};

struct LightQueue {
    struct Job { void *mesh; LightData source; };
    std::unordered_map<void *, Job> pending;
    unsigned queued = 0, loaded = 0, discarded = 0, failed = 0, batches = 0, copies = 0;
    double longest = 0;
    bool reported = false;
    bool add(void *object, void *mesh, LightData data) noexcept {
        if (!object || !mesh || !data.singleLevel() || pending.size() >= 32768) return false;
        try {
            if (!pending.emplace(object, Job{mesh, std::move(data)}).second) return false;
            ++queued;
            return true;
        } catch (...) { return false; }
    }
    void retire(void *object) noexcept {
        if (!pending.empty() && pending.erase(object)) ++discarded;
    }
    Job take(void *object) noexcept {
        auto it = pending.find(object);
        if (it == pending.end()) return {};
        auto result = std::move(it->second);
        pending.erase(it);
        return result;
    }
};
} // namespace hf1::loading
