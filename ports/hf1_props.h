// Prepared city props. Each slot contains one newly opened, detached
// LS3DF model. A transfer consumes it. A model that has belonged to a
// scene can never enter this pool, even after its last native release.
#pragma once
#include "hf1.h"
#include "hf1_catalog.h"
#include "hf1_load.h"
#include "hf1_pack.h"
#include "hf1_textures.h"
#include "../host/loading.h"
#include <array>
#include <chrono>
#include <cstdio>
#include <memory>

namespace hf1::loading {
using ModelOpen = int (*)(void *, const char *, unsigned, void *, void *);

// A miss normally creates both the caller's model and a private unnamed
// template. Prepare that second object with the game's own virtuals.
// Its only possible destination is the insertion paired with the first.
struct ModelTemplate {
    static_assert(sizeof(void *) == 8, "Hf1 model fields require the x64 layout");
    using Layout = Sites::Lookup::Startup::Entry::Templates;
    struct Drop {
        void operator()(void *f) const noexcept {
            reinterpret_cast<int (*)(void *)>((*static_cast<void ***>(f))[0])(f);
        }
    };
    using Object = std::unique_ptr<void, Drop>;
    void *source = nullptr;
    Object copy;
    unsigned offered = 0, served = 0, checked = 0, mismatch = 0;
    template<typename T = void *>
    static T value(const void *p, size_t offset) {
        T v;
        std::memcpy(&v, static_cast<const unsigned char *>(p) + offset, sizeof v);
        return v;
    }
    static bool supported(const Layout &t, const void *cache) {
        if (!cache || !t.complete()) return false;
        auto *table = value(cache, 0);
        return table && value<decltype(t.create)>(table, 0x18) == t.create &&
               value<decltype(t.copy)>(table, 0x60) == t.copy;
    }
    static bool paired(const void *f, const void *other) {
        return f && other && f != other && value(f, 0) == value(other, 0) && !value(other, 0x110) &&
            !value(other, 0x140) && !value(other, 0x198) && value(f, 0x1a0) &&
            value(f, 0x1a0) == value(other, 0x1a0) && value<unsigned>(f, 0x18c) == value<unsigned>(other, 0x18c);
    }
    static Object make(const Layout &t, const void *cache, void *f) {
        if (!supported(t, cache) || value(f, 0x110) || value(f, 0x140) || value(f, 0x198) ||
            !value(f, 0x1a0) || !value<unsigned>(f, 0x18c)) return {};
        Object other{t.create(cache)};
        if (!other || value(other.get(), 0) != value(f, 0)) return {};
        t.copy(cache, other.get(), f);
        if (!paired(f, other.get())) return {};
        return other;
    }
    static bool matches(const void *a, const void *b) {
        if (!paired(a, b)) return false;
        auto text = [](const char *x, const char *y) { return x == y || (x && y && !std::strcmp(x, y)); };
        auto **left = value<void **>(a, 0x180), **right = value<void **>(b, 0x180);
        unsigned count = value<unsigned>(a, 0x18c);
        if (!left || !right || !count || count > 32768) return false;
        for (unsigned i = 0; i != count; ++i) {
            auto *x = static_cast<unsigned char *>(left[i]), *y = static_cast<unsigned char *>(right[i]);
            if (!x || !y || x == y || value(x, 0) != value(y, 0) || value(x, 16) || value(y, 16) ||
                value<unsigned>(x, 0xbc) != value<unsigned>(y, 0xbc) ||
                std::memcmp(x + 0x60, y + 0x60, 0x5c) ||
                !text(value<const char *>(x, 0x110), value<const char *>(y, 0x110)) ||
                !text(value<const char *>(x, 0x118), value<const char *>(y, 0x118)) ||
                !text(value<const char *>(x, 0x18), value<const char *>(y, 0x18))) return false;
        }
        return true;
    }
    void *insert(const Sites::Lookup &s, const void *cache, void *model) {
        if (!copy || source != model) return nullptr;
        Object ready = std::move(copy);
        source = nullptr;
        ++offered;
        const auto &t = s.startup.entry.templates;
        // ResetModelName on a prefixed name can register in the fast-find
        // tree. Leave that operation with LS3DF whenever it is enabled.
        if (mismatch || cache != s.props.cache || !supported(t, cache) || !paired(model, ready.get()) ||
            (value(model, 0x110) && s.startup.getState(*s.props.driver, 49))) return nullptr;
        if (t.verify) {
            Object reference{t.create(cache)};
            if (!reference) return nullptr;
            t.copy(cache, reference.get(), model);
            ++checked;
            if (!matches(reference.get(), ready.get())) ++mismatch;
            return reference.release();
        }
        ++served;
        return ready.release();
    }
};

// LS3DF may create multiple packed maps on a new installation. A change
// always invalidates the entire pool. Remember only queue progress across
// new snapshots, so another missing map need not replay the same prefix.
// No entry is skipped, including when a new catalogue changes the order.
struct PreparationCursor {
    unsigned models = 0, images = 0, stalled = 0;

    bool retry(unsigned position, unsigned image) {
        if (position <= models && image <= images) return ++stalled <= 2;
        models = (std::max)(models, position);
        images = (std::max)(images, image);
        return true;
    }
    void order(std::vector<unsigned> &stack) const {
        if (models && models < stack.size())
            std::rotate(stack.begin(), stack.end() - models, stack.end());
    }
};

class Props {
    using Clock = std::chrono::steady_clock;
    using Create = void *(*)(void *, int);
    using CreateImage = int (*)(void *, const char *, const char *, unsigned, const Texture **);
    using Release = int (*)(void *);
    using Layout = Sites::Lookup::Props;
    static constexpr unsigned sceneryLimit = 1024, actorLimit = sceneryLimit + 384, changeLimit = actorLimit + 512;
    static constexpr unsigned capacity = changeLimit + 1024;
    struct Slot {
        std::string path;
        void *frame = nullptr;
        ModelTemplate::Object copy;
    };
    struct Pool {
        // Grow only between batches. A consumed slot never holds a
        // reference to the scene and refills cannot reallocate it.
        std::vector<Slot> slots;
        std::vector<unsigned> pending;
        std::unordered_map<std::string, unsigned> index;
        unsigned active = 0, rejected = 0, batches = 0;
        unsigned frontier = 0;
        size_t extra = capacity;
        Clock::duration work{}, longest{};
        std::string cwd, root;
        maps::Directory localModels, assetModels, localMaps, assetMaps;
        HANDLE watches[8]{};
        DWORD watched = 0;
        std::unordered_set<std::string> overrides, loose;
        unsigned stage = 0;
        std::unordered_set<const Texture *> images;
        std::unordered_set<const Texture *> held;
        std::vector<std::pair<std::string, unsigned>> requests;
        unsigned next = 0, pixels = 0, existing = 0;
        std::array<int, 5> settings{};
        bool ready() const { return pending.empty() && next == requests.size(); }
        static auto states(const Sites &sites) {
            const auto get = sites.lookup.startup.getState;
            auto *d = *sites.lookup.props.driver;
            return std::array{get(d, 13), get(d, 16), get(d, 17), get(d, 21), get(d, 25)};
        }
        TextureIndex textures;
        pack::Archives archives;
        const void *device = nullptr, *graph = nullptr, *driver = nullptr;
        bool dirty = false, reject = false;
        static std::string assetRoot() {
            char path[MAX_PATH];
            const auto n = GetEnvironmentVariableA("MAFIA_RE_ROOT", path, MAX_PATH);
            return n && n < MAX_PATH ? maps::absolute(path) : std::string();
        }
        bool stable() const noexcept {
            return !dirty && watched && WaitForMultipleObjects(watched, watches, FALSE, 0) == WAIT_TIMEOUT;
        }
        bool matches(const Sites &sites, const Sink &sink) const {
            return stable() && *sites.lookup.props.driver == driver && *sites.graph == graph &&
                   settings == states(sites) && sink.textureSource(nullptr) == device && cwd == maps::absolute(".") &&
                   root == assetRoot() && (!archives.count || archives.current());
        }
        bool init(const Sites &sites, const Sink &sink) {
            device = sink.textureSource(nullptr);
            driver = *sites.lookup.props.driver;
            graph = *sites.graph;
            if (!device || !graph || !driver ||
                *static_cast<const void *const *>(driver) != sites.lookup.props.driverTable ||
                *static_cast<const void *const *>(graph) != sites.lookup.graphMethods ||
                !localModels.prepare(cwd = maps::absolute("."), "MODELS") ||
                !assetModels.prepare(root = assetRoot(), "MODELS") ||
                !localMaps.prepare(cwd) || !assetMaps.prepare(root) ||
                !localModels.appendWatches(watches, watched) || !assetModels.appendWatches(watches, watched) ||
                !localMaps.appendWatches(watches, watched) || !assetMaps.appendWatches(watches, watched)) return false;
            localMaps.exclusions(overrides);
            assetMaps.exclusions(overrides);
            settings = states(sites);
            localModels.exclusions(loose);
            assetModels.exclusions(loose);
            slots.reserve(capacity);
            pending.reserve(capacity);
            return stable();
        }
        void extend(const Catalog &catalog, const Sites &sites) {
            const auto prior = slots.size();
            auto append = [&](const std::vector<std::string> &names, size_t limit) {
                for (const auto &name : names) {
                    if (slots.size() >= limit) break;
                    std::string key = name;
                    maps::upper(key);
                    if (loose.count(key.substr(0, key.size() - 4))) continue;
                    if (index.emplace(key, static_cast<unsigned>(slots.size())).second)
                        slots.push_back({"Models\\" + name});
                }
            };
            if (!stage) append(catalog.props, sceneryLimit);
            if (stage < 2 && catalog.stage >= 2 && sites.lookup.sceneFrame)
                append(catalog.scenery, sceneryLimit);
            if (stage < 2 && catalog.stage >= 2 && sites.lookup.actors.create)
                append(catalog.actors, actorLimit);
            if (stage < 2 && catalog.stage >= 2 && sites.lookup.startup.entry.changeCreate)
                append(catalog.changeModels, changeLimit);
            // The common models and change records keep their queue
            // positions. Fill additional slots with less frequent scene
            // models only on machines with room for their materials.
            if (stage < 2 && catalog.stage >= 2 && sites.lookup.sceneFrame &&
                sites.lookup.startup.entry.extraScenery && spare()) {
                extra = slots.size();
                append(catalog.scenery, extra + 1024);
            }
            for (size_t i = slots.size(); i-- > prior;) pending.push_back(static_cast<unsigned>(i));
            const auto flags = sites.lookup.props.material;
            if (!stage && flags && catalog.firstMap && !overrides.count("0MAPAR"))
                requests.emplace_back("0mapar.bmp", 0);
            if (stage < 3 && catalog.stage >= 3 && flags) {
                if (!catalog.firstMap && catalog.cityMap && !overrides.count("0MAPAR"))
                    requests.emplace_back("0mapar.bmp", 0);
                std::unordered_set<std::string> seen[2];
                for (const auto &image : catalog.diffuse) {
                    if (requests.size() >= 1536) break;
                    if (overrides.count(image.name.substr(0, image.name.size() - 4))) continue;
                    const auto f = flags(&image.material);
                    if ((f == 0x280 || f == 0x380) && seen[f == 0x380].insert(image.name).second)
                        requests.emplace_back(image.name, f);
                }
            }
            stage = catalog.stage;
        }
        static bool spare() noexcept {
            MEMORYSTATUSEX m{sizeof m};
            return GlobalMemoryStatusEx(&m) && m.ullAvailPhys > (8ull << 30) && m.ullAvailPageFile > (4ull << 30);
        }
        void checkName(const char *file) {
            if (!file || !*file) return;
            std::string name(file);
            maps::upper(name);
            if (!maps::plain(name) || overrides.count(name.substr(0, name.find_last_of('.')))) reject = true;
        }
        static void release(void *object) noexcept {
            auto **table = *static_cast<void ***>(object);
            reinterpret_cast<Release>(table[0])(object);
        }
        // Ask the graph to allocate exactly the image the game's material
        // reader or the indicators would request. Keep only fresh archive
        // images. The live scan always owns lookup precedence.
        bool prepareImage(const Sites &sites) {
            const auto &[name, flags] = requests[next++];
            const auto *list = static_cast<const Textures *>(sites.lookup.textureTable);
            if (pixels >= (48u << 20) || !list || list->count >= 3456) {
                next = static_cast<unsigned>(requests.size());
                return false;
            }
            const auto found = textures.find(list, name.c_str(), nullptr, flags);
            if (found != miss) {
                if (found > 0) ++existing;
                return false;
            }
            auto *g = *sites.graph;
            auto create = reinterpret_cast<CreateImage>((*static_cast<void ***>(g))[1]);
            const Texture *t = nullptr;
            const auto result = create(g, name.c_str(), nullptr, flags, &t);
            if (!t) return false;
            struct Guard {
                const Texture *t;
                ~Guard() { if (t) Pool::release(const_cast<Texture *>(t)); }
            } guard{t};
            if (result || dirty || reject || !images.count(t) || t->refs != 1 || t->flags != flags ||
                !(flags ? TextureScene::opaque(t, sites.lookup.textureMethods, overrides) :
                          TextureScene::cityMap(t, sites.lookup.textureMethods, overrides)) ||
                _stricmp(t->name, name.c_str()) ||
                !held.insert(t).second) return false;
            guard.t = nullptr;
            pixels += t->width * t->height;
            return true;
        }
        ~Pool() {
            for (auto &slot : slots) if (slot.frame) release(slot.frame);
            for (auto *t : held) release(const_cast<Texture *>(t));
        }
    };
    std::unique_ptr<Pool> pool;
    bool stopped = false, building = false;
    bool issuedAny = false;
    PreparationCursor cursor;
    void *issued = nullptr;
    Slot *issuing = nullptr;
    const char *path = nullptr;
    // The native cache passes a callback even without an error handler.
    // With a null callback LoadHierarchy masks off BUILD_SECTORS.
    static int ignored(unsigned, uintptr_t, uintptr_t, void *) { return 0; }
    void prepare(const Sites &sites, const Sink &sink, ModelOpen open, Clock::time_point start, bool menu) {
        const auto &s = sites.lookup;
        auto *driver = *s.props.driver;
        if (!pool || !pool->matches(sites, sink)) return stop(&sink, "source changed");
        auto &p = *pool;
        const auto get = s.startup.getState;
        const auto set = s.startup.setState;
        constexpr int fastFind = 49;
        const int before = get(driver, fastFind);
        if ((before != 0 && before != 1) || (before && set(driver, fastFind, 0))) return stop(&sink, "name isolation");
        struct Restore {
            decltype(set) restore;
            void *driver;
            int value;
            ~Restore() { if (value) restore(driver, fastFind, value); }
        } restore{set, driver, before};
        // No detached names in the fast-find tree. SetName in the real
        // sector reader will register the freshly assigned hierarchy.
        auto create = reinterpret_cast<Create>((*static_cast<void ***>(driver))[20]);
        building = true;
        // One model open is indivisible. Spend spare menu time on
        // preparing the initial stock, keep gameplay refills short.
        const auto &policy = host::loading::service.policy;
        const auto budget = std::chrono::microseconds(menu ? policy.model_menu_us : policy.model_play_us);
        const auto *list = static_cast<const Textures *>(sites.lookup.textureTable);
        const bool room = p.extra == capacity || Pool::spare();
        unsigned count = 0;
        bool acquired = false;
        do {
            if (p.ready()) break;
            p.reject = false;
            if (p.pending.empty() || (p.next < p.requests.size() &&
                    (p.next < cursor.images || (!p.next && !p.requests.front().second)))) {
                acquired |= p.prepareImage(sites);
                continue;
            }
            const auto idx = p.pending.back();
            p.frontier = (std::max)(p.frontier, idx + 1);
            p.pending.pop_back();
            if (idx >= p.extra && (!room || !list || list->count >= 4096)) {
                ++p.rejected;
                continue;
            }
            auto &slot = p.slots[idx];
            slot.copy.reset();
            void *f = create(driver, 9);
            if (!f) { p.dirty = true; break; }
            if (*static_cast<const void *const *>(f) == s.props.modelTable &&
                open(f, slot.path.c_str(), 0x10, reinterpret_cast<void *>(ignored), nullptr) == 0 &&
                !p.reject && !p.dirty) {
                slot.frame = f;
                slot.copy = ModelTemplate::make(s.startup.entry.templates, s.props.cache, f);
                acquired = true;
                ++p.active;
            } else {
                Pool::release(f);
                ++p.rejected;
            }
        } while (!p.ready() && !p.dirty && ++count < 64 && Clock::now() - start < budget);
        building = false;
        if (!p.stable()) {
            // A fresh pass must advance the bounded queue frontier.
            // Keep the original allowance for a pair of transient changes.
            const bool retry = !p.dirty && menu && !issuedAny && cursor.retry(p.frontier, p.next);
            stop(&sink, p.dirty ? "image changed" : "loose directory");
            if (retry) stopped = false;
            return;
        }
        if (acquired && sink.textureSource(&p.archives) != p.device) return stop(&sink, "archive identity");
        const auto elapsed = Clock::now() - start;
        p.work += elapsed;
        p.longest = (std::max)(p.longest, elapsed);
        ++p.batches;
        if (p.ready() && p.stage == 3 && sink.loadTrace) {
            auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
            char line[180];
            std::snprintf(line, sizeof line, "props ready %u/%zu rejected %u in %u batches %.3f ms max %.3f"
                          " images %zu/%zu existing %u pixels %u", p.active, p.slots.size(), p.rejected,
                          p.batches, ms(p.work), ms(p.longest), p.held.size(), p.requests.size(), p.existing, p.pixels);
            sink.loadTrace(line);
            p.batches = 0;
            p.work = p.longest = {};
        }
    }
public:
    void snapshot(MmlLoadingState &out) const noexcept {
        if (!pool || building) return;
        out.model_count = static_cast<unsigned>(pool->slots.size());
        out.model_ready = pool->active;
        out.model_pending = static_cast<unsigned>(pool->pending.size());
        out.textures = static_cast<unsigned>(pool->held.size());
    }
    const char *model(unsigned i, MmlLoadingModel &out) const noexcept {
        if (!pool || building || i >= pool->slots.size()) return nullptr;
        const auto &slot = pool->slots[i];
        const auto &q = pool->pending;
        out.ready = slot.frame != nullptr;
        out.pending = !out.ready && std::find(q.begin(), q.end(), i) != q.end();
        return slot.path.c_str();
    }
    int prioritize(const char *name) {
        if (!pool || building || !pool->stable()) return 0;
        const auto *slash = std::strrchr(name, '\\');
        std::string key(slash ? slash + 1 : name);
        maps::upper(key);
        auto it = pool->index.find(key);
        if (it == pool->index.end()) return 0;
        auto &slot = pool->slots[it->second];
        if (slash && _stricmp(slot.path.c_str(), name)) return 0;
        if (slot.frame) return 1;
        auto &q = pool->pending;
        auto at = std::find(q.begin(), q.end(), it->second);
        if (at == q.end()) return 0;
        std::rotate(at, at + 1, q.end());
        return 1;
    }
    const char *status(const char *file) const noexcept {
        if (!pool || !file) return "inactive";
        const char *slash = std::strrchr(file, '\\');
        try {
            std::string key(slash ? slash + 1 : file);
            maps::upper(key);
            auto it = pool->index.find(key);
            if (it == pool->index.end()) return "absent";
            return pool->slots[it->second].frame ? "unused" : "empty";
        } catch (...) { return "unknown"; }
    }
    bool staging() const noexcept { return building; }
    bool available() const noexcept { return pool != nullptr; }
    void clearIssue() noexcept { issued = nullptr; issuing = nullptr; path = nullptr; }
    void stop(const Sink *sink = nullptr, const char *why = nullptr) noexcept {
        if (!stopped && sink && sink->loadTrace && why) {
            char msg[168];
            std::snprintf(msg, sizeof msg, "props retired %u ready %u rejected (%s)",
                          pool ? pool->active : 0, pool ? pool->rejected : 0, why);
            sink->loadTrace(msg);
        }
        stopped = true;
        building = false;
        clearIssue();
        // Clear ownership before Release can call the texture hooks.
        auto release = std::move(pool);
    }
    void reset() noexcept { stop(); stopped = issuedAny = false; cursor = {}; }
    void check(const Sites &sites, const Sink &sink) noexcept {
        if (!pool) return;
        try {
            if (!*sites.lookup.capture && pool->matches(sites, sink)) return;
        } catch (...) {}
        stop(&sink, "load boundary");
    }
    void pump(const Sites &sites, const Sink &sink, ModelOpen open, bool menu) noexcept {
        if (stopped || building || !open || !sink.props || !sink.textureSource ||
            !sites.lookup.props.complete() || !sites.lookup.startup.getState || !sites.lookup.startup.setState ||
            !sites.graph || !sites.lookup.capture) return;
        if (*sites.lookup.capture || (pool && !pool->stable())) return stop(&sink, "capture or files changed");
        if (pool && pool->ready() && pool->stage == 3) return;
        const auto start = Clock::now();
        const auto *catalog = sink.props(pool && pool->ready() ? pool->stage + 1 : 1);
        if (!catalog) return;
        struct End {
            const Sink &sink;
            ~End() { sink.props(0); }
        } end{sink};
        try {
            if (!pool) {
                pool = std::make_unique<Pool>();
                if (!pool->init(sites, sink)) return stop(&sink, "unsupported source");
                if (sink.loadTrace) sink.loadTrace("props preparing");
            }
            if (pool->ready() && pool->stage < catalog->stage) {
                const bool fresh = !pool->stage;
                pool->extend(*catalog, sites);
                if (fresh) cursor.order(pool->pending);
            }
            prepare(sites, sink, open, start, menu);
        } catch (...) { stop(&sink, "allocation failed"); }
    }
    intptr_t texture(const Textures *table, const char *name, const char *alpha, unsigned flags) noexcept {
        auto &p = *pool;
        try {
            p.checkName(name);
            if (flags & 4) p.checkName(alpha);
            auto found = p.textures.find(table, name, alpha, flags);
            if (found > 0) p.images.insert(reinterpret_cast<const Texture *>(found));
            if (found == delegate) p.reject = true;
            return found;
        } catch (...) { p.reject = true; return delegate; }
    }
    void close(const Texture *item, bool created) noexcept {
        if (!pool) return;
        pool->textures.close(item);
        if (pool->images.erase(item) && item->refs) pool->dirty = true;
        if (building && created) {
            try { pool->images.insert(item); } catch (...) { pool->dirty = true; }
        }
    }
    void write(const Texture *item) noexcept {
        if (pool && pool->images.count(item)) pool->dirty = true;
    }
    bool held(intptr_t found) const noexcept {
        return pool && found > 0 && pool->held.count(reinterpret_cast<const Texture *>(found));
    }
    bool stable() const noexcept { return !pool || pool->stable(); }
    intptr_t lookup(const Textures *table, const char *name, const char *alpha, unsigned flags) noexcept {
        return pool ? pool->textures.find(table, name, alpha, flags) : delegate;
    }
    // Only verified calls to CreateFrame(FRAME_MODEL) reach this path.
    // A native cache hit must still duplicate into a fresh empty frame.
    void *take(const Layout &s, void *driver, const char *name) noexcept {
        if (!pool || !pool->active || !name || issued || pool->driver != driver) return nullptr;
        try {
            auto key = std::string(name);
            maps::upper(key);
            auto it = pool->index.find(key);
            if (it == pool->index.end()) return nullptr;
            auto &slot = pool->slots[it->second];
            // Only a handout consumes watched data. Misses and repeated
            // names go to the native cache without polling the directories.
            if (!slot.frame || search(static_cast<const Cache *>(s.cache), name) != miss || !pool->stable())
                return nullptr;
            pool->pending.push_back(it->second);
            issuedAny = true;
            issued = slot.frame;
            issuing = &slot;
            path = slot.path.c_str();
            slot.frame = nullptr;
            --pool->active;
            return issued;
        } catch (...) { return nullptr; }
    }
    bool consume(void *f, const char *file, unsigned flags, ModelTemplate &pending) noexcept {
        if (!issued || issued != f) return false;
        // Discard the second reference before changing the spelling of
        // the private filename. Never mutate a shared model string.
        if (!file || std::strcmp(path, file)) issuing->copy.reset();
        const bool ok = file && flags == 0x10 && pool && pool->stable() && modelPath(f, path, file);
        if (ok) {
            pending.copy = std::move(issuing->copy);
            pending.source = pending.copy ? f : nullptr;
        }
        clearIssue();
        return ok;
    }
};
} // namespace hf1::loading
