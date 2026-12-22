// Scene-local provenance for opaque Hf1 archive textures. These names
// never supply assets or let a stale pointer bypass the live LS3DF list.
#pragma once
#include "hf1_load.h"
#include "hf1_maps.h"
#include "hf1_pack.h"
#include <memory>

namespace hf1::loading {
class TextureScene {
    std::string cwd, root;
    maps::Directory local, assets;
    std::unordered_set<std::string> loose;
    std::unordered_set<const Texture *> candidates;
    const void *device = nullptr;
    const void *graph = nullptr;
    bool valid = false;

    static std::string dataRoot() {
        char path[MAX_PATH];
        const auto n = GetEnvironmentVariableA("MAFIA_RE_ROOT", path, MAX_PATH);
        return n && n < MAX_PATH ? maps::absolute(path) : std::string();
    }
public:
    pack::Archives archives;

    // Both roots must be known, local and watched. Do not retain loose
    // images or their presaved forms, even if they look unchanged.
    bool begin(const void *g, const void *d) {
        graph = g;
        device = d;
        if (!graph || !device || !local.prepare(cwd = maps::absolute(".")) ||
            !assets.prepare(root = dataRoot())) return false;
        local.exclusions(loose);
        assets.exclusions(loose);
        valid = true;
        return stable();
    }
    bool stable() const noexcept { return valid && local.unchanged() && assets.unchanged(); }
    bool matches(const void *g, const void *d) const {
        return graph == g && device == d && cwd == maps::absolute(".") && root == dataRoot() && stable();
    }
    // Only the Close at entry to native Create can nominate a new
    // candidate. A later Close, Duplicate or write lock disqualifies it.
    void note(const Texture *item, bool created) noexcept {
        if (!valid) return;
        if (!created) candidates.erase(item);
        else if (candidates.size() < 4096) {
            try { candidates.insert(item); } catch (...) { valid = false; }
        }
    }
    // The indicators request their ordinary, immutable map once per
    // world. Keep it out of the much wider scene transfer eligibility.
    static bool cityMap(const Texture *t, const void *methods, const std::unordered_set<std::string> &loose) {
        return t && t->methods == methods && !t->flags && !t->actual &&
               t->ready && t->image && !t->lock && t->refs == 1 &&
               t->width == 1024 && t->height == 1024 && t->format == 23 && // D3DFMT_R5G6B5
               t->path && t->name == t->path + 13 && !_stricmp(t->path + 8, "Maps\\0mapar.bmp") &&
               !loose.count("0MAPAR");
    }
    static bool opaque(const Texture *t, const void *methods, const std::unordered_set<std::string> &loose) {
        if (!t || t->methods != methods ||
            (t->flags != 0x280 && t->flags != 0x380) || t->actual != t->flags ||
            !t->ready || !t->image || t->lock || t->format != 0x31545844 ||
            !t->width || !t->height || t->width > 1024 || t->height > 1024 ||
            !t->refs || t->refs > 65535 || !t->path || t->name != t->path + 13 ||
            _strnicmp(t->path + 8, "Maps\\", 5)) return false;
        std::string name(t->name);
        maps::upper(name);
        return name.size() > 4 && name.ends_with(".BMP") && maps::plain(name) &&
               !loose.count(name.substr(0, name.size() - 4));
    }
    bool eligible(const Texture *t, const void *methods) const {
        return valid && candidates.count(t) && opaque(t, methods, loose);
    }
};

// Hold ordinary native references only between Close and the end
// of the enclosing save replay. The next scene still has to request
// each asset by its own name and flags. No reference survives replay.
class TextureTransfer {
    using Create = int (*)(void *, const char *, const char *, unsigned, const Texture **);
    using Release = int (*)(const Texture *);
    std::vector<const Texture *> held;
public:
    TextureTransfer() = default;
    TextureTransfer(const TextureTransfer &) = delete;
    ~TextureTransfer() { release(); }
    size_t size() const { return held.size(); }
    bool contains(const Texture *item) const {
        return std::find(held.begin(), held.end(), item) != held.end();
    }
    unsigned release() noexcept {
        unsigned kept = 0;
        for (auto *t : held)
            if (reinterpret_cast<Release>(const_cast<void *>(t->methods[0]))(t) > 0) ++kept;
        held.clear();
        return kept;
    }
    void take(void *graph, const void *graphMethods, const void *methods, const Textures &list,
              TextureIndex &index, const TextureScene &old, TextureScene &next) {
        if (!graph || !graphMethods || !methods || !list.items || list.count > list.capacity ||
            list.count > 4096 || !held.empty()) return;
        const auto *vtable = *static_cast<const void *const *const *>(graph);
        if (vtable != graphMethods) return;
        const auto create = reinterpret_cast<Create>(const_cast<void *>(vtable[1]));
        held.reserve(list.count);
        unsigned pixels = 0;
        for (unsigned i = 0; i < list.count; ++i) {
            const auto *t = list.items[i];
            if (!old.eligible(t, methods)) continue;
            // Bound even the temporary overlap of unrelated scenes.
            if (pixels + t->width * t->height > (32u << 20)) break;
            if (index.find(&list, t->name, nullptr, t->flags) != reinterpret_cast<intptr_t>(t)) continue;
            const Texture *found = nullptr;
            const int result = create(graph, t->name, nullptr, t->flags, &found);
            if (found) held.push_back(found);
            if (result || found != t) break;
            pixels += t->width * t->height;
            next.note(t, true);
        }
        if (!held.empty()) next.archives = old.archives;
    }
};
} // namespace hf1::loading
