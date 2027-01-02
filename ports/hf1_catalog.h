// Read-only startup inventory of Hf1 archive resources. A hint can
// change preparation order only. It never replaces a live file lookup.
#pragma once
#include "hf1_maps.h"
#include "hf1_placements.h"
#include <cstdint>
#include <cstring>
#include <map>
#include <vector>

namespace hf1::loading {
struct Catalog {
    using Counts = std::unordered_map<std::string, unsigned>;
    Counts effects, blocks, objects, changes;
    unsigned stage = 0;
    struct ModelRequest { std::string file; uint32_t end; };
    std::unordered_map<const unsigned char *, ModelRequest> sceneRequests;
    std::unordered_set<std::string> geometry, mapsInLibrary;
    // Worker-only hints. Opening an archive model to discover that a
    // loose material disqualifies it can decode megabytes on the game
    // thread. Reject it before speculative creation. The live reader
    // and the pool's directory watches remain authoritative.
    std::unordered_set<std::string> looseImages;
    unsigned skippedModels = 0;
    std::unordered_set<std::string> blockModels, firstImages;
    std::vector<std::string> props, scenery, actors, changeModels;
    std::unordered_set<std::string> cars, people;
    struct Image { std::string name; uint32_t material, score; };
    std::map<std::pair<std::string, uint32_t>, unsigned> mentions;
    std::vector<Image> diffuse;
    bool cityMap = false, firstMap = false;
    std::unordered_map<const unsigned char *, Placements> placements;
    size_t records = 0;

    void imageIn(std::string name) {
        maps::upper(name);
        if (!maps::plain(name) || name.size() < 5 || mapsInLibrary.size() >= 65536) return;
        if (name.ends_with(".BMP")) mapsInLibrary.insert(name);
        if (!name.ends_with(".DX1")) return;
        name.resize(name.size() - 4);
        mapsInLibrary.insert(name + ".BMP");
        const auto split = name.find_last_of('_');
        if (split != std::string::npos) mapsInLibrary.insert(name.substr(0, split) + ".BMP");
    }

    // v29 material table only. The two Hf1 readers agree on environment,
    // colour and optional external opacity names. The animated reader
    // consumes another 1 + 1 + 16 bytes. Do not retain partial tables.
    static bool materials(const unsigned char *p, size_t n, bool &stationary, std::vector<Image> &local,
                          std::vector<std::string> *hints = nullptr) {
        if (n < 18 || memcmp(p, "4DS\0\x1d\0", 6)) return false;
        const unsigned count = p[14] | (p[15] << 8);
        size_t pos = 16;
        stationary = true;
        auto name = [&] {
            if (pos >= n || p[pos] > n - pos - 1) return false;
            if (hints && p[pos] > 4 && p[pos] <= 80) {
                std::string file(reinterpret_cast<const char *>(p + pos + 1), p[pos]);
                maps::upper(file);
                if (maps::plain(file) && file.ends_with(".BMP"))
                    hints->push_back(file.substr(0, file.size() - 4));
            }
            pos += 1 + p[pos];
            return true;
        };
        for (unsigned i = 0; i < count; ++i) {
            if (n - pos < 44) return false;
            uint32_t f;
            memcpy(&f, p + pos, 4);
            if (f & 0x06000000) stationary = false;
            pos += 44;
            if (f & (1u << 19)) {
                if (n - pos < 4) return false;
                pos += 4;
                if (!name()) return false;
            }
            const auto start = pos;
            if (!name()) return false;
            const auto length = p[start];
            if (length && (f & 0xe1000000) == 0x40000000 && !name()) return false;
            if (f & 0x04000000) {
                if (n - pos < 18) return false;
                pos += 18;
            }
            if ((f & 0xe7000000) || length <= 4 || length > 80) continue;
            std::string file(reinterpret_cast<const char *>(p + start + 1), length);
            maps::upper(file);
            if (file.ends_with(".BMP") && maps::plain(file)) local.push_back({std::move(file), f, 0});
        }
        return n - pos >= 3 && (p[pos] || p[pos + 1]);
    }
    static std::string modelName(const std::string &key) {
        if (!key.starts_with("models\\") || !key.ends_with(".4ds") || key.size() <= 11) return {};
        auto name = key.substr(7, key.size() - 11) + ".I3D";
        maps::upper(name);
        return name;
    }
    bool firstModel(const std::string &key) const { return blockModels.count(modelName(key)) != 0; }
    static bool hudImage(const std::string &key) {
        return key == "maps\\0mapar.bmp" || key == "maps\\0mapar.dx1" ||
               (key.starts_with("maps\\0mapar_") && key.ends_with(".dx1"));
    }
    void geometryIn(const std::string &key, const unsigned char *p, size_t n) {
        bool still;
        std::vector<Image> local;
        auto name = modelName(key);
        const bool model = !name.empty();
        std::vector<std::string> hints;
        const bool mission = key.starts_with("missions\\");
        const bool early = mission || blockModels.count(name);
        if (n > (64u << 20) || !materials(p, n, still, local, (early || !looseImages.empty()) ? &hints : nullptr)) return;
        for (const auto &item : local)
            if (mentions.size() < 65536) mentions[{item.name, item.material}] += model ? 1 : 16;
        if (!mission && (!model || !still || n > (4u << 20))) return;
        if (model && !looseImages.empty()) {
            for (const auto &stem : hints) if (looseImages.count(stem)) {
                ++skippedModels;
                return;
            }
        }
        if (early) for (auto &stem : hints) if (firstImages.size() < 65536) firstImages.insert(std::move(stem));
        if (model && maps::plain(name)) geometry.insert(std::move(name));
    }
    bool firstSound(const std::string &key) const {
        if (!key.starts_with("sounds\\") || !key.ends_with(".wav") || key.size() <= 11) return false;
        auto name = key.substr(7);
        maps::upper(name);
        const auto it = effects.find(name);
        return it != effects.end() && it->second >= 3;
    }
    // Include the colour, alpha and environment images and packed
    // variants. A missed hint can only delay an ordinary native read.
    bool firstImage(const std::string &key) const {
        if (!key.starts_with("maps\\") || key.size() < 10) return false;
        auto stem = key.substr(5, key.size() - 9);
        maps::upper(stem);
        if (firstImages.count(stem)) return true;
        const auto split = stem.find_last_of('_');
        return split != std::string::npos && firstImages.count(stem.substr(0, split));
    }
    void rankImages() {
        cityMap = mapsInLibrary.count("0MAPAR.BMP") != 0;
        for (const auto &[id, score] : mentions)
            if (mapsInLibrary.count(id.first)) diffuse.push_back({id.first, id.second, score});
        std::stable_sort(diffuse.begin(), diffuse.end(), [](const Image &a, const Image &b) {
            return a.score > b.score;
        });
        mentions.clear();
        mapsInLibrary.clear();
    }
    void rankModels(const Counts &source, std::vector<std::string> &target) {
        std::vector<std::pair<unsigned, std::string>> ranked;
        for (const auto &[name, count] : source) {
            auto key = name;
            maps::upper(key);
            if (geometry.count(key)) ranked.emplace_back(count, name);
        }
        std::sort(ranked.rbegin(), ranked.rend());
        std::unordered_set<std::string> done;
        for (auto &[count, name] : ranked) {
            auto key = name;
            maps::upper(key);
            if (done.insert(key).second) target.push_back(std::move(name));
        }
    }

    void rankProps(bool scene = false) {
        if (scene) {
            rankModels(objects, scenery);
            rankModels(changes, changeModels);
        } else rankModels(blocks, props);
    }

    // Both tables begin each fixed-size row with a 32-byte identifier.
    // Names are hints only. A matching, stationary archive model must
    // exist, and the game still chooses the actual type and colour.
    void actorTable(const unsigned char *p, size_t n, bool car) {
        const unsigned stride = car ? 0xa8 : 0x24;
        if (!p || !n || n % stride || n / stride > 4096) return;
        for (size_t i = 0; i < n; i += stride) {
            const auto *start = reinterpret_cast<const char *>(p + i);
            const auto *end = static_cast<const char *>(memchr(start, 0, 32));
            if (!end || start == end) continue;
            std::string name(start, end);
            maps::upper(name);
            if (!maps::plain(name)) continue;
            if (car) cars.insert(std::move(name));
            else if (name.ends_with(".I3D")) people.insert(std::move(name));
        }
    }
    void rankActors() {
        std::vector<std::pair<unsigned, std::string>> ranked;
        for (const auto &name : geometry) {
            if (people.count(name)) {
                ranked.emplace_back(0, name);
                continue;
            }
            if (name.size() <= 6) continue;
            const auto split = name.size() - 6;
            const unsigned type = name[split] - '0', colour = name[split + 1] - '0';
            if (type <= 1 && colour <= 9 && cars.count(name.substr(0, split)))
                ranked.emplace_back(1 + colour * 2 + (1 - type), name);
        }
        std::sort(ranked.begin(), ranked.end());
        for (auto &[priority, name] : ranked) {
            for (auto &ch : name) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
            actors.push_back(std::move(name));
        }
        cars.clear();
        people.clear();
    }

    // CT_NAME creates the root. Only nominate a following CT_MODEL for
    // that very root, with no side effects in between. The native reader
    // still supplies the name, parent, transforms and scene registration.
    template<typename Visit>
    static bool chunks(const unsigned char *p, const unsigned char *end, Visit visit) {
        while (p < end) {
            if (end - p < 6) return false;
            uint32_t size;
            memcpy(&size, p + 2, 4);
            if (size < 6 || size > end - p || !visit(p[0] | p[1] << 8, p + 6, p + size)) return false;
            p += size;
        }
        return true;
    }
    bool sceneIn(const unsigned char *p, size_t n) {
        if (n < 6 || n > (128u << 20) || p[0] != 0x53 || p[1] != 0x4c) return false;
        uint32_t bytes;
        memcpy(&bytes, p + 2, 4);
        if (bytes != n) return false;
        std::vector<std::pair<const unsigned char *, ModelRequest>> local;
        auto object = [&](int type, const unsigned char *first, const unsigned char *end) {
            if (type != 0x4010) return true;
            const unsigned char *cursor = nullptr;
            bool model = false, skip = false;
            std::string file;
            auto field = [&](int id, const unsigned char *begin, const unsigned char *last) {
                if (skip) return true;
                if (id == 0x4011) {
                    if (model || cursor || last - begin != 4) { skip = true; return true; }
                    uint32_t kind;
                    memcpy(&kind, begin, 4);
                    model = kind == 9;
                } else if (model && id == 0x10) {
                    if (cursor || last - begin < 2 || last - begin > 256 || last[-1]) skip = true;
                    cursor = last;
                } else if (cursor && id == 0x2012) {
                    if (!file.empty() || last - begin < 2 || last - begin > 81 || last[-1]) {
                        skip = true;
                        return true;
                    }
                    file.assign(reinterpret_cast<const char *>(begin), last - begin - 1);
                    auto key = file;
                    maps::upper(key);
                    if (!maps::plain(key)) skip = true;
                    file = file.substr(0, file.find_last_of('.')) + ".i3d";
                } else if (cursor && file.empty() && id != 0x20 && id != 0x22 && id != 0x2c &&
                           id != 0x2d && id != 0x4020) skip = true;
                return true;
            };
            if (!chunks(first, end, field)) return false;
            if (!skip && cursor && !file.empty()) {
                if (local.size() >= 65536) return false;
                local.push_back({cursor, {std::move(file), static_cast<uint32_t>(end - p)}});
            }
            return true;
        };
        if (!chunks(p + 6, p + n, [&](int id, auto begin, auto last) {
            return id != 0x4000 || chunks(begin, last, object);
        }) || sceneRequests.size() + local.size() > 262144) return false;
        // The native model cache already serves later instances in
        // this scene. Rank by distinct scenes that need a first copy.
        std::unordered_set<std::string> seen;
        for (auto &[at, request] : local) {
            if (seen.insert(request.file).second) ++objects[request.file];
            sceneRequests.emplace(at, std::move(request));
        }
        return true;
    }

    // CT_DIFF_FRAME contains a transform followed by three counted
    // strings for a model. CreateFrame runs just after the first one.
    // The address and the chunk end disambiguate equal frame names.
    bool changesIn(const unsigned char *p, size_t n) {
        if (!p || n < 6 || n > (128u << 20) || p[0] != 0xd2 || p[1] != 4) return false;
        uint32_t size;
        std::memcpy(&size, p + 2, 4);
        if (size != n) return false;
        std::vector<std::pair<const unsigned char *, ModelRequest>> local;
        if (!chunks(p + 6, p + n, [&](int id, auto begin, auto end) {
            if (id != 100) return true;
            if (end - begin < 4) return false;
            uint32_t type;
            std::memcpy(&type, begin, 4);
            if (type != 9) return true;
            if (end - begin < 44) return false;
            auto at = begin + 44; // type, position, scale and quaternion
            auto counted = [&](uint32_t limit) {
                if (end - at < 4) return false;
                uint32_t bytes;
                std::memcpy(&bytes, at, 4);
                at += 4;
                if (bytes > limit || bytes > end - at) return false;
                at += bytes;
                return true;
            };
            if (!counted(255)) return false;
            const auto *cursor = at;
            if (!counted(255)) return false;
            const auto *start = at;
            if (!counted(255)) return false;
            if (at != end || at - start < 9 || at - start > 84) return true;
            start += 4;
            if (at[-1] == 0) --at;
            if (std::memchr(start, 0, at - start)) return true;
            std::string file(reinterpret_cast<const char *>(start), at - start);
            auto key = file;
            maps::upper(key);
            if (!maps::plain(key) || !key.ends_with(".I3D")) return true;
            if (local.size() == 65536) return false;
            local.push_back({cursor, {std::move(file), static_cast<uint32_t>(end - p)}});
            return true;
        }) || sceneRequests.size() + local.size() > 262144) return false;
        std::unordered_set<std::string> seen;
        for (auto &[at, request] : local) {
            if (seen.insert(request.file).second) ++changes[request.file];
            sceneRequests.emplace(at, std::move(request));
        }
        return true;
    }

    // Score the basenames mentioned in mission and shared effect tables.
    // Unknown files stay eligible for the normal on-demand path.
    void effectsIn(const unsigned char *p, size_t n, unsigned weight, unsigned firstInFile = 0) {
        std::unordered_set<std::string> seen;
        const auto *end = p + n;
        for (auto *s = p; end - s >= 4; ++s) {
            if (*s != '.' || (s[1] | 32) != 'w' || (s[2] | 32) != 'a' || (s[3] | 32) != 'v') continue;
            const auto *start = s;
            while (start != p && s - start < 80) {
                unsigned c = start[-1];
                if (!((c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') ||
                      c == '_' || c == '-')) break;
                --start;
            }
            if (start != s && effects.size() < 32768) {
                std::string name(reinterpret_cast<const char *>(start), s + 4 - start);
                maps::upper(name);
                auto &score = effects[name];
                score += weight;
                if (firstInFile && seen.insert(name).second) score += firstInFile;
            }
            s += 3;
        }
    }

    // C_chunk sizes include the six-byte header. The lookup key is an
    // exact cursor in a published immutable library entry, never a city
    // name. All offsets are checked before any placements are published.
    bool blocksIn(const unsigned char *p, size_t n) {
        auto word = [](const unsigned char *q) { uint32_t v; memcpy(&v, q, 4); return v; };
        auto type = [](const unsigned char *q) { return q[0] | (q[1] << 8); };
        if (n < 10 || n > (16u << 20) || type(p) != 500 || word(p + 2) != n || word(p + 6) != 1) return false;
        Counts local;
        std::unordered_map<std::string, uint16_t> slots;
        std::vector<std::pair<const unsigned char *, Placements>> prepared;
        size_t rows = 0;
        unsigned block = 0;
        bool usable = true;
        for (size_t pos = 10; pos < n;) {
            if (n - pos < 6) return false;
            const auto *b = p + pos;
            const auto len = word(b + 2);
            if (len < 6 || len > n - pos) return false;
            pos += len;
            if (type(b) != 1000) continue;
            // Name length, name, centre and radius, four point/direction pairs.
            if (len < 86 || word(b + 6) > len - 86) return false;
            if (block >= 0xffff) return false;
            const auto start = 86 + word(b + 6);
            Placements group;
            group.end = static_cast<uint32_t>(pos);
            std::unordered_set<uint16_t> seen;
            for (size_t child = start; child < len;) {
                if (len - child < 6) return false;
                const auto *m = b + child;
                const auto size = word(m + 2);
                if (size < 6 || size > len - child) return false;
                child += size;
                if (type(m) != 2000) continue;
                if (size < 66 || word(m + 6) != size - 66) return false;
                if (size > 146) { usable = false; continue; }
                std::string name(reinterpret_cast<const char *>(m + 10), size - 66);
                auto key = name;
                maps::upper(key);
                if (!maps::plain(key) || !key.ends_with(".I3D")) { usable = false; continue; }
                // Open's original replacement precedes the model search.
                if (key == "0REK23.I3D") { key = "0REK17.I3D"; name = "0rek17.i3d"; }
                if (local.size() >= 8192) return false;
                ++local[name];
                const auto id = slots.try_emplace(key, static_cast<uint16_t>(slots.size())).first->second;
                if (seen.insert(id).second) group.resources.push_back({id, name});
                Placement item{};
                item.block = static_cast<uint16_t>(block);
                item.model = id;
                memcpy(item.transform, m + size - 56, 44);
                memcpy(item.visualScale, m + size - 12, 12);
                group.items.push_back(item);
                ++rows;
            }
            if (!group.items.empty()) prepared.emplace_back(b + start, std::move(group));
            ++block;
        }
        for (const auto &[name, count] : local) {
            if (blocks.size() >= 8192) break;
            blocks[name] += count;
            auto key = name;
            maps::upper(key);
            blockModels.insert(std::move(key));
        }
        if (usable && records + rows <= 1024u * 1024) {
            for (auto &[at, group] : prepared) placements.emplace(at, std::move(group));
            records += rows;
        }
        return true;
    }
};
} // namespace hf1::loading
