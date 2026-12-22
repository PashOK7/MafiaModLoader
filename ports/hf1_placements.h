// Prepared descriptions of one exact Hf1 cache.bin. No live frame,
// instance, block pointer or instance visibility survives a scene.
#pragma once
#include "hf1_load.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace hf1::loading {
struct Placement {
    uint16_t block, model, instance = 0xffff, reserved = 0;
    unsigned char transform[44]{}; // position, quaternion, scale, extra word
    uint8_t visible = 1, padding[3]{};
    unsigned char visualScale[12]{};
    bool same(const Placement &other) const noexcept {
        return block == other.block && model == other.model && instance == other.instance &&
               visible == other.visible && !memcmp(transform, other.transform, sizeof transform) &&
               !memcmp(visualScale, other.visualScale, sizeof visualScale);
    }
};
static_assert(sizeof(Placement) == 0x44 && offsetof(Placement, transform) == 8 &&
              offsetof(Placement, visible) == 0x34 && offsetof(Placement, visualScale) == 0x38);

struct PlacementList {
    Placement *first, *last, *limit;
    using Grow = Placement *(*)(PlacementList *, Placement *, const Placement *);
    // Use Hf1's own vector growth function, including its large allocation
    // alignment, so the existing block destructor can always release it.
    void assign(const std::vector<Placement> &items, Grow grow) {
        size_t pos = 0;
        while (pos < items.size()) {
            if (last == limit) {
                grow(this, last, &items[pos++]);
            } else {
                const size_t count = (std::min)(items.size() - pos, static_cast<size_t>(limit - last));
                memcpy(last, items.data() + pos, sizeof(Placement) * count);
                pos += count;
                last += count;
            }
        }
    }
};
struct BlockReader {
    const uint32_t *base, *top, *capacity;
    uint8_t opened, unused[3];
    uint32_t handle;
    uint8_t writing;
    bool reading() const noexcept {
        return opened && !writing && base && top > base && capacity >= top;
    }
};
static_assert(offsetof(BlockReader, opened) == 0x18 && offsetof(BlockReader, handle) == 0x1c &&
              offsetof(BlockReader, writing) == 0x20 && sizeof(PlacementList) == 24);
struct Placements {
    struct Resource { uint16_t slot; std::string name; };
    std::vector<Resource> resources;
    std::vector<Placement> items;
    uint32_t end = 0;
    bool matches(const Models *table, size_t index) const noexcept {
        if (items.empty() || items.front().block != index) return false;
        for (const auto &res : resources) {
            if (!table->first || table->last <= table->first || table->last - table->first <= res.slot) return false;
            const auto *actual = table->first[res.slot].name;
            if (!actual || _stricmp(actual, res.name.c_str())) return false;
        }
        return true;
    }
    template<typename Open>
    bool resolve(const Models *table, size_t index, Open open) const {
        if (items.empty() || items.front().block != index) return false;
        // The native slot order is authoritative. Even one different name
        // or index leaves the original chunk and output vector untouched.
        for (const auto &res : resources) {
            if (table->first && table->last > table->first && table->last - table->first > res.slot) continue;
            if (open(table, res.name.c_str()) != res.slot) return false;
        }
        return matches(table, index);
    }
    bool equal(const PlacementList &list) const noexcept {
        return list.first && list.last >= list.first && list.last <= list.limit &&
            static_cast<size_t>(list.last - list.first) == items.size() &&
            std::equal(items.begin(), items.end(), list.first, [](const auto &a, const auto &b) { return a.same(b); });
    }
};
} // namespace hf1::loading
