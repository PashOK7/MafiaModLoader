#pragma once
#include <array>
#include <chrono>
#include <cstddef>
#include <vector>

namespace host::loading {
// Exact native allocations only. Ownership transfers once. The adapter
// provides the size distribution, allocator and matching release function.
template<class Sizes>
struct Stock {
    static constexpr size_t largest = Sizes::largest;
    static constexpr auto quota(size_t n) noexcept { return Sizes::quota(n); }
    using Allocate = void *(*)(size_t);
    using Free = void (*)(void *);
    using Measure = size_t (*)(void *);
    static constexpr auto total(bool bytes) {
        size_t n = 0;
        for (size_t i = 1; i <= largest; ++i) n += quota(i) * (bytes ? i : 1);
        return n;
    }
    std::array<std::vector<void *>, largest + 1> bins;
    Free release = nullptr;
    Measure measure = nullptr;
    size_t cursor = 1;
    unsigned stocked = 0, batches = 0;
    bool stopped = false;
    using Clock = std::chrono::steady_clock;
    Clock::duration work{};
    Stock() = default;
    Stock(const Stock &) = delete;
    Stock &operator=(const Stock &) = delete;
    ~Stock() { reset(); }
    void reset() noexcept {
        for (auto &bin : bins) {
            for (auto *p : bin) release(p);
            bin.clear();
        }
        release = nullptr;
        measure = nullptr;
        stopped = false;
        cursor = 1;
        stocked = batches = 0;
        work = {};
    }
    bool ready() const noexcept { return cursor > largest; }
    void *take(size_t n) noexcept {
        if (n > largest || bins[n].empty()) return nullptr;
        auto &bin = bins[n];
        auto *p = bin.back();
        bin.pop_back();
        --stocked;
        if (cursor > n) cursor = n;
        return p;
    }
    // Stop supplying new stock under pressure. All existing items remain
    // valid and are either consumed by the game or freed on shutdown.
    void prepare(Allocate allocate, std::chrono::microseconds budget) noexcept {
        if (!release || stopped || ready()) return;
        const auto start = Clock::now();
        ++batches;
        try {
            unsigned n = 0;
            while (!ready()) {
                auto &bin = bins[cursor];
                const auto goal = quota(cursor);
                if (bin.size() >= goal) { ++cursor; continue; }
                if (bin.capacity() < goal) bin.reserve(goal);
                auto *p = allocate(cursor);
                if (!p) { stopped = true; break; }
                bin.push_back(p);
                ++stocked;
                if (!(++n % 128) && Clock::now() - start >= budget) break;
            }
        } catch (...) { stopped = true; }
        work += Clock::now() - start;
    }
};
} // namespace host::loading
