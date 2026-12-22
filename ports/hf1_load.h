// Load-only Hf1 helpers. All layouts belong to the fingerprinted x64 images.
#pragma once
#include "../host/load_lookup.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace hf1::loading {

// Keep the full driver pass, including the listener, sound fades, weather
// and callbacks. Only RS_DRAWVISUALS changes for an undisplayed frame.
// The last such frame warms the normal render path before presentation.
class HiddenVisuals {
    static constexpr int drawVisuals = 18;
    using Set = int (*)(void *, int, int);
    void *driver;
    Set reset = nullptr;
public:
    HiddenVisuals(void *d, int remaining, int (*get)(void *, int), Set set) : driver(d) {
        if (d && remaining > 1 && remaining <= 10 && get && set && get(d, drawVisuals) == 1 &&
            set(d, drawVisuals, 0) == 0) reset = set;
    }
    HiddenVisuals(const HiddenVisuals &) = delete;
    HiddenVisuals &operator=(const HiddenVisuals &) = delete;
    bool changed() const { return reset != nullptr; }
    ~HiddenVisuals() { if (reset) reset(driver, drawVisuals, 1); }
};

// A bouncing car may have zero vertical speed at the turning point.
// Accumulate the vehicle solver's one-second rest interval only while
// the body moves vertically below its 0.01 m/s linear speed threshold.
// This only releases the initial wake request. Move still decides rest.
struct Suspension {
    unsigned quietMs = 0;
    bool stable() const noexcept { return quietMs >= 1000; }
    void observe(float before, float after, unsigned ms) noexcept {
        if (ms && ms <= 1000 && std::abs(after - before) <= 0.01f * ms / 1000.0f)
            quietMs = std::min(quietMs + ms, 1000u);
        else quietMs = 0;
    }
};

// Each entry is an object pointer and a pointer to a ref-counted C_str.
// C_I3D_cache::Open has already removed the destination object. Only
// accelerate its name search, leaving ownership, duplication, directory
// order, eviction, and all error paths in the engine.
struct StringHeader { uint32_t refs, length; };
struct Item { void *object; const StringHeader *string; };
struct Cache { void *table; const Item *begin, *end; };
static_assert(offsetof(Cache, end) == 16 && sizeof(Item) == 16 && sizeof(StringHeader) == 8);
constexpr intptr_t delegate = -2, miss = -1;
inline unsigned folded(unsigned char c) { return c >= 'a' && c <= 'z' ? c - 32u : c; }
inline intptr_t search(const Cache *cache, const char *name) noexcept {
    if (!cache || !name || !*name) return delegate;
    size_t n = 0;
    for (; name[n]; ++n) {
        if (name[n] == '*' || name[n] == '?' || static_cast<unsigned char>(name[n]) >= 128)
            return delegate;
    }
    for (auto *i = cache->begin; i != cache->end; ++i) {
        auto *s = i->string;
        if (!s || s->length != n) continue;
        const auto *p = reinterpret_cast<const unsigned char *>(s + 1);
        size_t j = 0;
        while (j < n && folded(p[j]) == folded(static_cast<unsigned char>(name[j]))) ++j;
        if (j == n) return (i - cache->begin) * sizeof(Item);
    }
    return miss;
}

// The sound driver scans its live source list backwards. C_str carries
// the strlen from ISND_source::Open, so most entries need no character
// comparison. Do not retain a source or assume the list stays ordered.
struct SoundSource { char pad[16]; const StringHeader *path; };
struct SoundDriver { char pad[112]; const SoundSource *const *items; int allocated, count; };
static_assert(offsetof(SoundDriver, count) == 0x7c && offsetof(SoundSource, path) == 0x10);
inline intptr_t findSource(const SoundDriver *driver, const char *path) noexcept {
    if (!driver || !path || !*path || !driver->items || driver->count < 1 || driver->count > 65536) return delegate;
    const auto length = strlen(path);
    for (int i = driver->count; i--;) {
        const auto *source = driver->items[i];
        if (!source) return delegate;
        const auto *text = source->path;
        if (!text || text->length != length) continue;
        if (!_stricmp(reinterpret_cast<const char *>(text + 1), path)) return reinterpret_cast<intptr_t>(source);
    }
    return miss;
}

// Open stores the requested spelling, even though its cache compares
// case insensitively. A prepared model has its own string until the
// first DuplicateHierarchy. Never change a shared string or its length.
inline bool modelPath(void *model, const char *path, const char *requested) noexcept {
    if (!model || !path || !requested || _stricmp(path, requested)) return false;
    char *stored;
    memcpy(&stored, static_cast<char *>(model) + 0x1a0, sizeof stored);
    if (!stored || strcmp(stored, path)) return false;
    if (!strcmp(path, requested)) return true;
    uint32_t refs;
    memcpy(&refs, stored - sizeof refs, sizeof refs);
    const auto n = strlen(path);
    if (refs != 1 || n != strlen(requested)) return false;
    memcpy(stored, requested, n);
    return true;
}

// A block names its first model offNseg0. New copies get a nonzero
// instance immediately after Duplicate. Their temporary inherited
// names must never replace a different label or relative suffix.
inline bool blockBase(const char *s) noexcept {
    if (!s || strncmp(s, "off", 3)) return false;
    s += 3;
    if (*s < '0' || *s > '9') return false;
    do { ++s; } while (*s >= '0' && *s <= '9');
    return !strcmp(s, "seg0");
}
inline bool inherited(const char *parent, const char *name, const char *relative) noexcept {
    if (!parent || !name || !relative) return false;
    const auto n = strlen(parent);
    return !strncmp(parent, name, n) && name[n] == '.' && name + n + 1 == relative;
}

// The LS3DF texture list can be reordered on release and modified inside
// a load. Retain the slot order and never keep a texture name pointer.
struct Texture {
    const void *const *methods;
    char pad[8];
    void *image, *lock;
    uint8_t ready;
    uint32_t refs;
    const char *path;
    const char *name;
    char pad1[8];
    const char *alpha;
    uint16_t width, height;
    uint32_t format, actual, flags;
};
struct Textures { const Texture *const *items; unsigned capacity, count; };
static_assert(offsetof(Texture, image) == 0x10 && offsetof(Texture, lock) == 0x18 &&
              offsetof(Texture, ready) == 0x20 && offsetof(Texture, refs) == 0x24 &&
              offsetof(Texture, path) == 0x28 && offsetof(Texture, format) == 0x4c);
static_assert(offsetof(Texture, name) == 0x30 && offsetof(Texture, alpha) == 0x40 &&
              offsetof(Texture, flags) == 0x54 && offsetof(Textures, count) == 12);

// The two native decoders build their name tables on the stack, then
// scan from the start for every statement. Remember only exact successful
// matches including the separator. Keep the two namespaces distinct.
// Operands, labels, diagnostics and the instruction itself are never reused.
struct CommandNames {
    struct Match { char word[32]; int length, opcode; };
    Match slots[2][512]{};
    unsigned calls = 0, hits = 0, checked = 0, wrong = 0;
    template<typename Decode>
    int lookup(bool entity, const char *line, int *length, bool verify, Decode native) {
        if (!line || !*line || !length || wrong) return native();
        ++calls;
        unsigned n = 0, hash = 2166136261u;
        for (; n < 31; ++n) {
            unsigned c = static_cast<unsigned char>(line[n]);
            if (!c || c == ' ') break;
            if (c != '_' && !(c >= '0' && c <= '9') && !((c | 32) >= 'a' && (c | 32) <= 'z')) return native();
            hash = (hash ^ c) * 16777619u;
        }
        if (!n || n == 31) return native();
        if (line[n] == ' ') { hash = (hash ^ 32) * 16777619u; ++n; }
        auto &slot = slots[entity][(hash ^ (hash >> 16)) & 511];
        if (slot.length == int(n) && !std::memcmp(slot.word, line, n)) {
            ++hits;
            if (verify) {
                ++checked;
                const int code = native();
                if (*length != slot.length || code != slot.opcode) ++wrong;
                return code;
            }
            *length = slot.length;
            return slot.opcode;
        }
        const int code = native();
        if (code >= 0 && *length == int(n)) {
            std::memcpy(slot.word, line, n);
            slot.length = int(n);
            slot.opcode = code;
        }
        return code;
    }
};

// Cached model table in the sector reader. A hit returns its most recent
// 16-bit slot with no side effects. Keep every insertion in OpenModel.
struct Model { const char *name; void *rest[3]; };
struct Models { void *reserved[3]; const Model *first, *last; };
static_assert(sizeof(Model) == 32 && offsetof(Models, first) == 0x18);
inline bool nameKey(const char *s, unsigned &h) {
    if (!s || !*s) return false;
    h = 2166136261u;
    for (; *s; ++s) {
        unsigned char c = static_cast<unsigned char>(*s);
        if (c >= 128) return false;
        h = (h ^ folded(c)) * 16777619u;
    }
    return true;
}
class TextureIndex {
    static constexpr unsigned buckets = 2048;
    std::vector<unsigned> heads, previous;
    std::vector<const Texture *> slots;
public:
    void reset() noexcept { heads.clear(); previous.clear(); slots.clear(); }
    void close(const Texture *item) noexcept {
        // Create calls Close even on a freshly constructed object. Only
        // an indexed object can change the name associated with a slot.
        if (std::find(slots.begin(), slots.end(), item) != slots.end()) reset();
    }
    intptr_t find(const Textures *table, const char *name, const char *alpha, unsigned flags) noexcept {
        unsigned requested;
        if (!nameKey(name, requested) || (flags & 0x200001) || ((flags & 4) && !alpha) ||
            !table || !table->items || table->count > table->capacity || table->count > 65536) return delegate;
        try {
            if (slots.size() > table->count || (!slots.empty() &&
                memcmp(slots.data(), table->items, slots.size() * sizeof(slots[0])))) reset();
            if (heads.empty()) heads.assign(buckets, 0);
            while (slots.size() < table->count) {
                auto *t = table->items[slots.size()];
                unsigned h;
                if (!t || !nameKey(t->name, h)) return delegate;
                auto &tail = heads[h % buckets];
                previous.push_back(tail);
                slots.push_back(t);
                tail = static_cast<unsigned>(slots.size());
            }
            for (unsigned i = heads[requested % buckets]; i; i = previous[i - 1]) {
                auto *t = table->items[i - 1];
                if (t->flags != flags || _stricmp(t->name, name)) continue;
                if (flags & 4) {
                    if (!t->alpha) return delegate;
                    if (_stricmp(t->alpha, alpha)) continue;
                }
                return reinterpret_cast<intptr_t>(t);
            }
            return miss;
        } catch (...) { reset(); return delegate; }
    }
};

class ModelIndex {
    const Model *base = nullptr;
    static constexpr unsigned buckets = 2048;
    std::vector<uint16_t> heads, previous;
public:
    void reset() { base = nullptr; }
    int find(const Models *cache, const char *name) noexcept {
        unsigned requested;
        if (!nameKey(name, requested) || !cache || !cache->first || cache->first >= cache->last ||
            cache->last - cache->first > 65535) return -1;
        const auto count = static_cast<size_t>(cache->last - cache->first);
        try {
            // During one sector read OpenModel appends. Reallocation or
            // a new block starts a fresh table. Never retain a name pointer.
            if (base != cache->first || count < previous.size()) {
                heads.assign(buckets, 0);
                previous.clear();
                base = cache->first;
            }
            while (previous.size() < count) {
                unsigned h;
                if (!nameKey(base[previous.size()].name, h)) { previous.push_back(0); continue; }
                auto &tail = heads[h % buckets];
                previous.push_back(tail);
                tail = static_cast<uint16_t>(previous.size());
            }
            for (unsigned i = heads[requested % buckets]; i; i = previous[i - 1]) {
                auto *s = base[i - 1].name;
                if (s && !_stricmp(name, s)) return static_cast<int>(i - 1);
            }
        } catch (...) { reset(); }
        return -1;
    }
};

// GetChild walks from the first child every time. The mission visits
// siblings in reverse order, with recursion between adjacent requests.
// Each cursor is valid only until the next change of hierarchy.
struct Children {
    struct Cursor { void *parent, *child; int index; unsigned epoch; };
    Cursor recent[256]{};
    unsigned epoch = 1;
    void invalidate() { ++epoch; }
    Cursor &slot(const void *p) {
        const auto n = reinterpret_cast<uintptr_t>(p) >> 3;
        return recent[(n ^ (n >> 8)) % std::size(recent)];
    }
    void *prior(void *p, int index) {
        auto &c = slot(p);
        if (c.epoch != epoch || c.parent != p || !c.child || c.index <= 0 || index != c.index - 1)
            return nullptr;
        void *prev;
        std::memcpy(&prev, static_cast<const char *>(c.child) + 0x150, sizeof prev);
        return prev;
    }
};

// Hf1 looks up world objects both during scene initialization and during
// register restoration. A single hierarchy may hold over 50,000 nodes.
// Borrow a frame only while attached. Update just the edited branch and
// defer ambiguous matches to the engine, which owns sibling ordering.
class SceneNames {
    using Clock = std::chrono::steady_clock;
    struct Stats {
        unsigned calls = 0, served = 0, visited = 0, misses = 0, checked = 0, wrong = 0;
        Clock::duration work{};
    } sceneStats, scriptStats;
    struct Entry { void *frame; unsigned hash, next, prev, byFrame, sector; };
    static constexpr unsigned buckets = 65536, limit = 1000000;
    std::vector<unsigned> heads, addresses;
    std::vector<Entry> links;
    std::vector<void *> stack;
    void *scene = nullptr, *roots[2]{};
    unsigned writing = 0, queries = 0, spare = 0;
    bool failed = false;
    Clock::time_point start = Clock::now();
    template<typename T = void *> static T at(const void *p, unsigned off) {
        T value;
        std::memcpy(&value, static_cast<const char *>(p) + off, sizeof value);
        return value;
    }
    static const char *label(void *p) { return at<const char *>(p, 0x110); }
    // Thousands of frames may share a name. Locating a departing node
    // through that name chain makes even a small branch move quadratic.
    unsigned &byFrame(void *p) {
        const auto n = reinterpret_cast<uintptr_t>(p) >> 3;
        return addresses[(n ^ (n >> 16)) % buckets];
    }
    void insert(void *p, unsigned h, unsigned sector) {
        if (writing) erase(p); // nested Duplicate / SetName
        unsigned &address = byFrame(p);
        unsigned &head = heads[h % buckets];
        unsigned i = spare;
        if (i) spare = links[i - 1].next;
        else {
            if (links.size() == limit) { failed = true; return; }
            links.push_back({});
            i = static_cast<unsigned>(links.size());
        }
        links[i - 1] = {p, h, head, 0, address, sector};
        if (head) links[head - 1].prev = i;
        address = head = i;
    }
    void erase(void *p) {
        for (auto *slot = &byFrame(p); *slot;) {
            const auto i = *slot;
            Entry &entry = links[i - 1];
            if (entry.frame == p) {
                *slot = entry.byFrame;
                if (entry.prev) links[entry.prev - 1].next = entry.next;
                else heads[entry.hash % buckets] = entry.next;
                if (entry.next) links[entry.next - 1].prev = entry.prev;
                entry = {nullptr, 0, spare, 0, 0, 0};
                spare = i;
                return;
            }
            slot = &entry.byFrame;
        }
    }
    void walk(void *root, unsigned sector, bool add, bool branch) {
        stack.clear();
        unsigned n = 0;
        for (void *p = root; p && !failed;) {
            if (++n > limit) { failed = true; return; }
            ++sceneStats.visited;
            unsigned h;
            if (!add) erase(p);
            else if (nameKey(label(p), h)) insert(p, h, sector);
            if (!branch) break;
            if (p != root) {
                if (void *next = at(p, 0x158)) stack.push_back(next);
            }
            p = at(p, 0x148);
            if (!p && !stack.empty()) {
                p = stack.back();
                stack.pop_back();
            }
        }
    }
    // FindFrame uses the low word as a set of type bits. Not all frame
    // types have a bit, and MODEL and JOINT are not in numeric order.
    static bool accepts(void *p, unsigned flags) {
        if ((flags & 0xffff) == 0xffff) return true;
        static constexpr unsigned types[] = {0, 1, 2, 4, 8, 16, 32, 64, 256, 128, 0, 512, 0, 0, 4096, 8192};
        const auto type = at<unsigned>(p, 0x130);
        return type < std::size(types) && (types[type] & flags);
    }
    bool lookup(unsigned h, const char *name, unsigned flags, void *&answer) const {
        void *first[2]{};
        bool several[2]{};
        for (unsigned i = heads[h % buckets]; i;) {
            const auto &e = links[i - 1];
            if (e.hash == h && ((flags & 0x40000) || !e.sector) && accepts(e.frame, flags) &&
                ((flags & 0x20000) ? !strcmp(name, label(e.frame)) : !_stricmp(name, label(e.frame)))) {
                if (first[e.sector]) several[e.sector] = true;
                first[e.sector] = e.frame;
            }
            i = e.next;
        }
        const auto which = first[0] ? 0u : 1u;
        answer = first[which];
        return !several[which];
    }
    void update(void *p, bool add, bool branch) noexcept {
        if (!p || heads.empty() || failed) return;
        unsigned depth = 0;
        for (void *f = p; f; f = at(f, 0x140)) {
            if (++depth > 1024) { failed = true; return; }
            if (f != roots[0] && f != roots[1]) continue;
            try { walk(p, f == roots[0] ? 0u : 1u, add, branch); }
            catch (...) { failed = true; }
            break;
        }
    }
public:
    void invalidate() {
        heads.clear();
        addresses.clear();
        links.clear();
        scene = nullptr;
        roots[0] = roots[1] = nullptr;
        queries = spare = 0;
    }
    // Drop the storage and counters at the boundary. An outstanding
    // nested writer must still balance its own before/after pair.
    void reset() {
        if (writing) invalidate();
        else *this = SceneNames{};
    }
    // Native LinkTo calls RemoveChild, and frame writes may nest. A
    // recursive lookup must see the actual tree, never a partial edit.
    void before(void *p, bool branch) {
        ++writing;
        update(p, false, branch);
    }
    void after(void *p, bool branch) {
        update(p, true, branch);
        --writing;
    }
    void retiring(void *p) {
        if (p == roots[0] || p == roots[1]) invalidate();
        else update(p, false, true);
    }
    void report(load_lookup::Report log) const {
        if (!log) return;
        const auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
        for (const Stats *s : {&sceneStats, &scriptStats})
            if (s->calls) log(s == &sceneStats ? "scene" : "script", s->calls, s->served, s->visited,
                s->misses, s->checked, s->wrong, ms(s->work), ms(Clock::now() - start));
    }
    void *find(void *owner, const char *name, unsigned flags, load_lookup::Find original,
               load_lookup::Mode mode, bool script = false) {
        if (failed || writing || !owner || !name || mode == load_lookup::Mode::Native ||
            (flags & ~0x6ffffu) || !(flags & 0xffff)) return original(owner, name, flags);
        auto &stats = script ? scriptStats : sceneStats;
        const auto begin = Clock::now();
        ++stats.calls;
        auto *primary = at(owner, 0x278), *secondary = at(owner, 0x280);
        if (scene != owner || roots[0] != primary || roots[1] != secondary) {
            invalidate();
            scene = owner;
            roots[0] = primary;
            roots[1] = secondary;
        }
        unsigned h;
        void *answer = nullptr;
        bool known = false;
        if (primary && ++queries > 2 && nameKey(name, h)) {
            try {
                if (heads.empty()) {
                    heads.resize(buckets);
                    addresses.resize(buckets);
                    links.reserve(buckets);
                    walk(primary, 0, true, true);
                    if (secondary && secondary != primary) walk(secondary, 1, true, true);
                }
                known = !failed && lookup(h, name, flags, answer);
            } catch (...) { failed = true; }
        }
        if (known) { ++stats.served; stats.misses += !answer; }
        if (!known || mode == load_lookup::Mode::Verify) {
            void *reference = original(owner, name, flags);
            if (known) {
                ++stats.checked;
                if (answer != reference) { ++stats.wrong; failed = true; }
            }
            answer = reference;
        }
        stats.work += Clock::now() - begin;
        return answer;
    }
};
} // namespace hf1::loading
