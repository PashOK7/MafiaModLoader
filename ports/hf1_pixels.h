// CPU-only conversion for the checked Hf1 ARGB -> 16-bit dither path.
// Keep the original error propagation order. No pixel may depend on the
// next texture, and the surface pitch is independent of the source stride.
#pragma once
#include <algorithm>
#include <atomic>
#include <semaphore>
#include <thread>
#include <cstdint>
#include <cstring>
#include <list>
#include <memory>
#include <unordered_map>
#include <vector>
#include <emmintrin.h>

namespace hf1::pixels {
struct Shape {
    unsigned width, height, format, control;
    bool operator==(const Shape &) const = default;
    size_t count() const { return size_t(width) * height; }
    bool supported() const {
        return width && height && width <= 16384 && height <= 16384 &&
               count() >= 4096 && count() <= (64u << 20) && format >= 23 && format <= 26;
    }
};

struct alignas(16) Error { __m128 value; };
using Rows = std::vector<Error>;
inline size_t workspace(unsigned width, bool parallel = false) { return (parallel ? 17 : 5) * size_t(width + 2); }
inline bool large(const Shape &s) {
    return s.width >= 512 && !(s.height % 4) && s.count() >= (1u << 18);
}

// Grow only out of surplus RAM. Under pressure release the deficit
// plus a small margin, not the entire cache on the first low reading.
inline size_t budget(uint64_t physical, uint64_t spare, uint64_t held) {
    constexpr uint64_t GiB = 1ull << 30, reserve = 4 * GiB;
    const auto cap = (std::min)(physical / 5, 6 * GiB);
    if (spare < reserve) {
        const auto reclaim = reserve - spare + GiB / 4;
        return held > reclaim ? (std::min)(cap, held - reclaim) : 0;
    }
    return (std::min)(cap, held + spare - reserve);
}
// Helpers operate only on CPU memory and only until the calling load
// returns. Each lane publishes completed prefixes of four-row bands.
struct Frontier {
    std::atomic_uint done{0};
    // Keep progress updates on separate cache lines without changing
    // stack alignment for the enclosing mission load.
    unsigned char padding[64 - sizeof(std::atomic_uint)];
    void publish(unsigned x) {
        done.store(x, std::memory_order_release);
        done.notify_one();
    }
    void require(unsigned target) {
        unsigned spins = 0;
        for (;;) {
            auto x = done.load(std::memory_order_acquire);
            if (x >= target) return;
            if (++spins < 256) _mm_pause();
            else done.wait(x, std::memory_order_relaxed);
        }
    }
};

class Team {
    struct Worker {
        std::binary_semaphore start{0}, finished{0};
        std::thread thread;
    };
    Worker workers[3];
    void (*run)(void *, unsigned) = nullptr;
    void *job = nullptr;
    unsigned control = 0;
    bool attempted = false;
    bool ready = false;
    void stop() {
        run = nullptr;
        for (auto &w : workers) if (w.thread.joinable()) {
            w.start.release();
            w.thread.join();
        }
        ready = false;
    }
public:
    Frontier frontier[4];
    ~Team() { stop(); }
    bool prepare() noexcept {
        if (attempted) return ready;
        attempted = true;
        if (std::thread::hardware_concurrency() < 4) return false;
        try {
            for (unsigned i = 0; i < 3; ++i) {
                workers[i].thread = std::thread([this,i] {
                    auto &w = workers[i];
                    for (;;) {
                        w.start.acquire();
                        if (!run) return;
                        const auto saved = _mm_getcsr();
                        _mm_setcsr(control);
                        run(job, i+1);
                        _mm_setcsr(saved);
                        w.finished.release();
                    }
                });
            }
        } catch (...) { stop(); return false; }
        ready = true;
        return true;
    }
    template<class F>
    void dispatch(F task) {
        for (auto &f : frontier) f.done.store(0, std::memory_order_relaxed);
        job = &task;
        control = _mm_getcsr();
        run = [](void *p, unsigned lane) { (*static_cast<F *>(p))(lane); };
        for (auto &w : workers) w.start.release();
        task(0);
        for (auto &w : workers) w.finished.acquire();
        job = nullptr;
    }
};

template<unsigned format>
void diffuse(const Shape &shape, const unsigned char *input, unsigned char *dest, size_t pitch, Rows &rows,
             Team *team, unsigned lane) noexcept {
    // Source bytes are A, R, G, B. The native 4444 branch diffuses
    // remainders modulo 8 even though its final quantizer uses 4 bits.
    const auto step = format == 23 ? _mm_setr_ps(8,8,4,8) :
                      format == 26 ? _mm_set1_ps(8) : _mm_setr_ps(128,8,8,8);
    const auto reciprocal = _mm_div_ps(_mm_set1_ps(1), step);
    const unsigned stride = shape.width + 2;
    const unsigned lanes = team ? 4 : 1;
    auto *boundary = rows.data();
    const auto pixelAt = [&](const unsigned char *source, unsigned char *line,
                             Error *current, Error *next, unsigned x) {
        int color;
        std::memcpy(&color, source + 4*x, 4);
        auto bytes = _mm_unpacklo_epi8(_mm_cvtsi32_si128(color), _mm_setzero_si128());
        auto channels = _mm_cvtepi32_ps(_mm_unpacklo_epi16(bytes, _mm_setzero_si128()));
        auto pixel = _mm_add_ps(channels, current[x+1].value);
        // Nonnegative, finite inputs and power-of-two divisors make
        // this exactly fmod, without the per-channel CRT transitions.
        auto quotient = _mm_cvttps_epi32(_mm_mul_ps(pixel, reciprocal));
        auto rem = _mm_sub_ps(pixel, _mm_mul_ps(_mm_cvtepi32_ps(quotient), step));
        auto e = _mm_mul_ps(rem, _mm_set1_ps(1.0f / 16.0f));
        current[x+2].value = _mm_add_ps(current[x+2].value, _mm_mul_ps(e, _mm_set1_ps(7)));
        next[x].value = _mm_add_ps(next[x].value, _mm_mul_ps(e, _mm_set1_ps(3)));
        next[x+1].value = _mm_add_ps(next[x+1].value, _mm_mul_ps(e, _mm_set1_ps(5)));
        next[x+2].value = e;
        const auto v = _mm_cvtps_epi32(_mm_min_ps(_mm_set1_ps(255), pixel));
        const auto pairs = _mm_packs_epi32(v, v);
        const unsigned a = _mm_extract_epi16(pairs,0), r = _mm_extract_epi16(pairs,1);
        const unsigned g = _mm_extract_epi16(pairs,2), b = _mm_extract_epi16(pairs,3);
        uint16_t packed;
        if constexpr (format == 23)
            packed = uint16_t((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
        else if constexpr (format == 26)
            packed = uint16_t((a >> 4) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | (b >> 4));
        else
            packed = uint16_t((a >> 7) << 15 | (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3));
        std::memcpy(line + 2*x, &packed, 2);
    };
    // Two pixels of lead let the upper row finish all three contributions
    // before the lower row adds its left error. Interleave four independent
    // dependency chains without splitting a scanline or changing rounding.
    const auto w = shape.width;
    // Three private rows per lane. The extra boundary in the ring
    // means the last consumer of a reused slot is this same lane,
    // a full band earlier. No writer can lap a reader.
    auto *a = boundary + (lanes+1+3*lane)*stride, *b = a + stride, *c = b + stride;
    unsigned y = 4*lane;
    for (; w >= 6 && y + 4 <= shape.height; y += 4*lanes) {
        const auto band = y/4;
        auto *top = boundary + (band % (lanes+1))*stride;
        auto *bottom = boundary + ((band+1) % (lanes+1))*stride;
        auto *src = input + size_t(y)*4*w;
        auto *dst = dest + y*pitch;
        auto waitUpper = [&](unsigned end) {
            // The fourth row trails the first by six. Two extra
            // pixels complete the upper-right contribution.
            if (team && band) team->frontier[(lane+3)%4].require((band-1)*w + (std::min)(w,end+8));
        };
        waitUpper(6);
        a[0] = a[1] = b[0] = b[1] = c[0] = c[1] = bottom[0] = bottom[1] = {};
        auto first  = [&](unsigned x) { pixelAt(src, dst, top, a, x); };
        auto second = [&](unsigned x) { pixelAt(src+4*w, dst+pitch, a, b, x); };
        auto third  = [&](unsigned x) { pixelAt(src+8*w, dst+2*pitch, b, c, x); };
        auto fourth = [&](unsigned x) { pixelAt(src+12*w, dst+3*pitch, c, bottom, x); };
        for (unsigned x = 0; x < 6; ++x) first(x);
        for (unsigned x = 0; x < 4; ++x) second(x);
        for (unsigned x = 0; x < 2; ++x) third(x);
        for (unsigned x = 6; x < w;) {
            const unsigned end = team ? (std::min)(w,x+96) : w;
            waitUpper(end);
            for (; x < end; ++x) {
                first(x);
                second(x-2);
                third(x-4);
                fourth(x-6);
            }
            if (team && end != w) team->frontier[lane].publish(band*w+end);
        }
        for (unsigned x = w-2; x < w; ++x) second(x);
        for (unsigned x = w-4; x < w; ++x) third(x);
        for (unsigned x = w-6; x < w; ++x) fourth(x);
        if (team) team->frontier[lane].publish((band+1)*w);
    }
    if (team) return;
    auto *top = boundary + (y/4 % 2)*stride, *bottom = boundary + ((y/4+1) % 2)*stride;
    for (; y < shape.height; ++y) {
        auto *src = input + size_t(y)*4*w;
        auto *dst = dest + y*pitch;
        bottom[0] = bottom[1] = {};
        for (unsigned x = 0; x < w; ++x) pixelAt(src, dst, top, bottom, x);
        std::swap(top, bottom);
    }
}
inline void convert(const Shape &s, const unsigned char *src, unsigned char *dst, size_t pitch, Rows &rows,
                    Team *team = nullptr) noexcept {
    if (!large(s) || rows.size() < workspace(s.width,true) || !team || !team->prepare()) team = nullptr;
    std::fill_n(rows.data(), s.width+2, Error{});
    auto process = [&](unsigned lane) {
        if (s.format == 23) diffuse<23>(s, src, dst, pitch, rows, team, lane);
        else if (s.format == 26) diffuse<26>(s, src, dst, pitch, rows, team, lane);
        else diffuse<25>(s, src, dst, pitch, rows, team, lane);
    };
    if (team) team->dispatch(process);
    else process(0);
}

// A sampled key only narrows the search. Every hit requires all the decoded
// bytes including alpha. No game object, surface, address or name is retained.
class Cache {
    struct Entry {
        uint64_t key;
        Shape shape;
        std::unique_ptr<unsigned char[]> data;
    };
    std::list<Entry> recent;
    std::unordered_map<uint64_t, std::list<Entry>::iterator> index;
    size_t held = 0;
    size_t replaced = 0;
    static uint64_t key(const Shape &s, const unsigned char *src) {
        uint64_t k = uint64_t(s.width) << 48 | uint64_t(s.height) << 32 | s.format;
        for (size_t i = 0; i < 32; ++i) {
            uint32_t word;
            std::memcpy(&word, src + ((s.count()-1)*i/31)*4, 4);
            k = (k ^ word) * 1099511628211ULL;
        }
        return k;
    }
    void remove(std::list<Entry>::iterator i) {
        held -= i->shape.count()*6;
        index.erase(i->key);
        recent.erase(i);
    }
public:
    size_t size() const { return held; }
    void nextLoad() { replaced = 0; }
    void trim(size_t budget) {
        while (held > budget) remove(std::prev(recent.end()));
    }
    const unsigned char *find(const Shape &s, const unsigned char *src) {
        auto it = index.find(key(s, src));
        if (it == index.end()) return nullptr;
        auto p = it->second;
        if (!(s == p->shape) || std::memcmp(src, p->data.get(), s.count()*4)) return nullptr;
        recent.splice(recent.begin(), recent, p);
        return p->data.get() + s.count()*4;
    }
    unsigned char *reserve(const Shape &s, const unsigned char *src, size_t budget) {
        const size_t bytes = s.count()*6;
        if (bytes > budget) return nullptr;
        auto k = key(s, src);
        if (auto it = index.find(k); it != index.end()) remove(it->second);
        // A city can exceed the budget by just a few images. A scan
        // must not evict the entire prior scan before it can hit.
        if (held > budget - bytes) {
            if (replaced && replaced + bytes > budget / 16) return nullptr;
            replaced += bytes;
            trim(budget - bytes);
        }
        auto data = std::make_unique_for_overwrite<unsigned char[]>(bytes);
        std::memcpy(data.get(), src, s.count()*4);
        recent.push_front({k, s, std::move(data)});
        try { index.emplace(k, recent.begin()); }
        catch (...) { recent.pop_front(); throw; }
        held += bytes;
        return recent.front().data.get() + s.count()*4;
    }
};
} // namespace hf1::pixels
