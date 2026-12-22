// Hf1 GrantCoherence revisits the same triangle through adjacent cells.
// Let the original routine classify each referenced triangle once. Keep
// its arithmetic and the live cell and volume arrays entirely in place.
#pragma once
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace hf1::loading {
struct FaceVisits {
    using Grant = void (*)(void *);
    struct Face {
        uint32_t flags;
        unsigned char data[0x30 - 4];
    };
    struct Cell { unsigned count; Face **members; };
    struct Level {
        unsigned char bounds[0x18];
        int width, height;
        unsigned char tables[0x18];
        Cell **cells;
        unsigned count;
        Face *faces;
    };
    static_assert(sizeof(Face) == 0x30 && offsetof(Cell, members) == 8 &&
                  offsetof(Level, cells) == 0x38 && offsetof(Level, count) == 0x40 &&
                  offsetof(Level, faces) == 0x48);

    Level source{};
    std::vector<uint64_t> masks;
    size_t references = 0, unique = 0;
    unsigned mismatches = 0, checked = 0;

    // The pinned reader finishes all vertex and flag fixups before the
    // grant. A cell can also contain non-triangle volumes in other arrays.
    // Accept those only when the original flags test would skip them.
    bool collect(void *level) {
        if (!level) return false;
        std::memcpy(&source, level, sizeof source);
        const auto n = source.count;
        if (source.width <= 0 || source.height <= 0 || !source.cells || !source.faces ||
            !n || n > (1u << 21)) return false;
        const auto cells = size_t(source.width) * source.height;
        if (cells > (1u << 21)) return false;
        const auto base = reinterpret_cast<uintptr_t>(source.faces);
        const auto bytes = size_t(n) * sizeof(Face);
        masks.assign((n + 63) / 64, 0);
        for (size_t i = 0; i != cells; ++i) {
            if (!source.cells[i]) return false;
            Cell c;
            std::memcpy(&c, source.cells[i], sizeof c);
            if (!c.count) continue;
            if (!c.members || c.count > (1u << 22)) return false;
            for (unsigned j = 0; j != c.count; ++j) {
                auto *v = c.members[j];
                const auto delta = reinterpret_cast<uintptr_t>(v) - base;
                if (delta >= bytes) {
                    if (!v || !(*reinterpret_cast<unsigned char *>(v) & 0xa0)) return false;
                    continue;
                }
                if (delta % sizeof(Face)) return false;
                const auto index = delta / sizeof(Face);
                masks[index >> 6] |= uint64_t{1} << (index & 63);
                ++references;
            }
        }
        return true;
    }

    void compact(Grant original) {
        Face *batch[512];
        Cell cell{0, batch};
        Cell *row = &cell;
        Level view{};
        view.width = view.height = 1;
        view.cells = &row;
        for (size_t word = 0; word < masks.size(); ++word) {
            for (auto bits = masks[word]; bits; bits &= bits - 1) {
                batch[cell.count++] = source.faces + word * 64 + std::countr_zero(bits);
                if (cell.count == 512) {
                    original(&view);
                    unique += cell.count;
                    cell.count = 0;
                }
            }
        }
        if (cell.count) {
            original(&view);
            unique += cell.count;
        }
    }

    // Restore every incoming flag before the independent native pass.
    // Never return the candidate result to the game in verification mode.
    void check(void *level, Grant original) {
        std::vector<uint32_t> flags(source.count);
        for (size_t i = 0; i < flags.size(); ++i) flags[i] = source.faces[i].flags;
        compact(original);
        for (size_t i = 0; i < flags.size(); ++i) {
            const auto v = source.faces[i].flags;
            source.faces[i].flags = flags[i];
            flags[i] = v;
        }
        original(level);
        for (size_t i = 0; i < flags.size(); ++i)
            mismatches += source.faces[i].flags != flags[i];
        checked = source.count;
    }
};
} // namespace hf1::loading
