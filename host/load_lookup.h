// Temporary index for native readers which resolve names against a stable scene.
// Never hold a frame past the reader's return. Link, rename and script phases
// outside these batches always use the native traversal.
#pragma once
#include <windows.h>
#include <chrono>
#include <cstring>
#include <vector>

namespace load_lookup {
using Find = void *(__stdcall *)(void *, const char *, unsigned);
using Report = void (*)(const char *, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, double, double);
struct Layout {
    unsigned primary, name, type, child, next;
    bool requireOriginal;
};
inline Layout nativeLayout(bool ls10 = false) {
    if constexpr (sizeof(void *) == 8) return {0x278, 0x110, 0x130, 0x148, 0x158, false};
    else return {0x210, 0x100, 0x110, 0x124, 0x12c, ls10};
}
enum class Mode { Native, Fast, Verify };
inline Mode mode() {
    char value[16]{};
    const DWORD n = GetEnvironmentVariableA("MML_LOAD_INDEX", value, sizeof value);
    if (n && n < sizeof value) {
        if (!strcmp(value, "off")) return Mode::Native;
        if (!strcmp(value, "verify")) return Mode::Verify;
    }
    return Mode::Fast;
}
// Merge intermediate paints when the loader outruns the progress display.
// Keep the native progress state updated and always show boundary frames.
struct Progress {
    using Clock = std::chrono::steady_clock;
    const void *screen = nullptr;
    Clock::time_point last{};
    bool paint(const void *view, bool boundary, Clock::time_point now = Clock::now()) {
        if (!boundary && view && view == screen && now - last < std::chrono::milliseconds(50))
            return false;
        last = now;
        screen = view;
        return true;
    }
};
inline bool paint(const void *view, bool boundary) {
    static thread_local Progress progress;
    return mode() != Mode::Fast || progress.paint(view, boundary);
}

class Batch {
    using Clock = std::chrono::steady_clock;
    const Layout layout;
    const Mode policy;
    void *scene;
    const unsigned flags;
    const char *const phase;
    Report report;
    Clock::time_point start = Clock::now();
    double work = 0;
    unsigned requests = 0, indexed = 0, visited = 0, misses = 0, checked = 0, different = 0;
    bool built = false, failed = false;
    // Borrow names only inside the stable reader. Two dense arrays avoid a
    // separate string allocation and hash node for each frame in the city.
    struct Link { void *frame; unsigned hash, previous; };
    static constexpr unsigned buckets = 16384;
    std::vector<unsigned> heads;
    std::vector<Link> links;
    static double ms(Clock::time_point t) {
        return std::chrono::duration<double, std::milli>(Clock::now()-t).count();
    }
    template<typename T = void *> static T at(const void *p, unsigned off) {
        T v;
        memcpy(&v, static_cast<const unsigned char *>(p) + off, sizeof v);
        return v;
    }
    static bool key(const char *s, unsigned &hash) {
        hash = 2166136261u;
        for (; *s; ++s) {
            unsigned char c = static_cast<unsigned char>(*s);
            if (c >= 128) return false;
            if (c >= 'A' && c <= 'Z') c += 32;
            hash = (hash ^ c) * 16777619u;
        }
        return true;
    }
    void *first(const char *name, unsigned hash) const {
        void *answer = nullptr;
        // Newest first, so the last equal name is the first in traversal order.
        for (unsigned i = heads[hash % buckets]; i; ) {
            const Link &link = links[i - 1];
            if (link.hash == hash && !_stricmp(name, at<const char *>(link.frame, layout.name)))
                answer = link.frame;
            i = link.previous;
        }
        return answer;
    }
    void build() {
        unsigned k;
        std::vector<void *> next;
        heads.resize(buckets);
        links.reserve(buckets);
        for (unsigned sector = 0; sector < (flags == 0x4ffff ? 2u : 1u); ++sector) {
            void *node = at(scene, layout.primary + sector * sizeof(void *));
            if (!node) continue;
            // Preorder. Unlike the children, the sector root has no sibling here.
            void *root = node;
            while (node) {
                if (++visited > 1000000) { failed = true; return; }
                if (flags != 1 || at<unsigned>(node, layout.type) == 1) {
                    const char *name = at<const char *>(node, layout.name);
                    if (name && (!layout.requireOriginal || at(node, layout.name + sizeof(void *))) &&
                        key(name, k)) {
                        unsigned &head = heads[k % buckets];
                        links.push_back({node, k, head});
                        head = static_cast<unsigned>(links.size());
                    }
                }
                if (node != root) {
                    if (void *sibling = at(node, layout.next)) next.push_back(sibling);
                }
                node = at(node, layout.child);
                if (!node && !next.empty()) {
                    node = next.back();
                    next.pop_back();
                }
            }
        }
        built = true;
    }
public:
    Batch(Layout l, void *owner, unsigned filter, const char *label, Report log, Mode m = mode())
        : layout(l), policy(m), scene(owner), flags(filter), phase(label), report(log) {}
    ~Batch() {
        if (report && requests && (flags != 0xffff || policy == Mode::Verify))
            report(phase, requests, indexed, visited, misses, checked, different, work, ms(start));
    }
    Batch(const Batch &) = delete;
    Batch &operator=(const Batch &) = delete;
    void *find(void *owner, const char *name, unsigned filter, Find original) {
        // A save restores one program at a time. Never reuse its frame
        // pointers for the next actor. Short scripts are cheaper to scan.
        if (flags == 0xffff && !scene) scene = owner;
        if (owner != scene || !scene || !name || filter != flags ||
            (flags != 1 && flags != 0x4ffff && flags != 0xffff))
            return original(owner, name, filter);
        const auto begin = Clock::now();
        ++requests;
        void *answer = nullptr;
        bool answered = false;
        if (!failed && policy != Mode::Native && (flags != 0xffff || requests > 2)) {
            try {
                unsigned k;
                if (key(name, k)) {
                    if (!built) build();
                    if (built) {
                        answer = first(name, k);
                        ++indexed;
                        misses += !answer;
                        answered = true;
                    }
                }
            } catch (...) {
                failed = true;
            }
        }
        if (!answered || policy == Mode::Verify) {
            void *reference = original(owner, name, filter);
            if (answered) {
                ++checked;
                if (answer != reference) { ++different; failed = true; }
            }
            answer = reference;
        }
        work += ms(begin);
        return answer;
    }
};

// Scope the interception to the verified caller, including nested readers.
struct Scope {
    static inline thread_local Scope *active = nullptr;
    Scope *previous = active;
    const void *caller;
    Batch batch;
    Scope(const void *site, Layout layout, void *scene, unsigned flags, const char *label, Report report)
        : caller(site), batch(layout, scene, flags, label, report) { active = this; }
    ~Scope() { active = previous; }
    static void *resolve(const void *site, void *scene, const char *name, unsigned flags, Find original) {
        if (active && site == active->caller) return active->batch.find(scene, name, flags, original);
        return original(scene, name, flags);
    }
};
} // namespace load_lookup
