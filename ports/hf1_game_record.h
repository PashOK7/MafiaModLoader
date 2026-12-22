// Decoded C_game::SaveGameLoad block. The version and packed chase
// header are shared. Its S_car_node paths and the final dropped-weapon
// list contain native-width fields, unlike most records in this block.
#pragma once
#include "hf1_inventory.h"
#include <vector>

namespace hf1 {
struct GameRecord {
    static constexpr size_t header = 0x43, chaseHead = 4, chase = 0xb8;
    static constexpr size_t node32 = 0x70, node64 = 0x88, drop32 = 0x30, drop64 = 0x38;
    size_t paths = 0, nodes = 0, tail = 0, weapons = 0, count = 0, consumed = 0;
    unsigned width = 0;
    static unsigned word(const unsigned char *p) {
        uint16_t n;
        std::memcpy(&n, p, sizeof n);
        return n;
    }

    bool parse(const unsigned char *p, size_t size, unsigned item) noexcept {
        *this = {};
        if (!p || size < header + chaseHead || p[0] != 10 || word(p + header) != 6 ||
            (item != item32 && item != item64)) return false;
        size_t cursor = header + chaseHead;
        auto take = [&](size_t n, size_t stride) {
            if (n > (size - cursor) / stride) return false;
            cursor += n * stride;
            return true;
        };
        const size_t records = word(p + header + 2);
        if (!take(records, chase)) return false;
        paths = cursor;
        for (size_t i = 0; i < records; ++i)
            nodes += word(p + header + chaseHead + i * chase + 0xae);
        if (!take(nodes, item == item32 ? node32 : node64)) return false;
        tail = cursor;
        const unsigned videos = recordWord(p + 0x2a);
        for (unsigned i = 0; i < videos; ++i) {
            size_t at = cursor;
            if (!take(1, 25) || !take(recordWord(p + at + 8), 1)) return false;
        }
        if (!take(recordWord(p + 0x2e), 16) || !take(recordWord(p + 0x22), 4) ||
            !take(recordWord(p + 0x1e), item == item32 ? bag32 : bag64) ||
            !take(recordWord(p + 0x26), 4) || !take(1, 4)) return false;
        count = recordWord(p + cursor - 4);
        weapons = cursor;
        if (!take(count, item == item32 ? drop32 : drop64)) return false;
        // GetSize reserves an extra byte per video name. City music
        // tracks also reserve the 25-byte header but are not serialized.
        size_t spare = size - cursor;
        if (spare % 25 > videos) return false;
        consumed = cursor;
        width = item;
        return true;
    }

    bool identify(const unsigned char *p, size_t size, unsigned known) noexcept {
        if (known) return parse(p, size, known);
        GameRecord narrow, wide;
        const bool a = narrow.parse(p, size, item32), b = wide.parse(p, size, item64);
        if (!a && !b) return false;
        if (a && b && narrow.consumed == wide.consumed) {
            // No width-dependent bytes. Do not infer the actor format.
            if (narrow.nodes || narrow.count || wide.count || recordWord(p + 0x1e)) return false;
            *this = wide;
            width = 0;
            return true;
        }
        *this = a && (!b || narrow.consumed > wide.consumed) ? narrow : wide;
        return true;
    }

    // Preserve the serialized order, including the reverse-order arrays
    // of paths. Let the native reader rebuild the live lane links. Never
    // reuse traffic counters, phase addresses or links from another run.
    // Inventory stacks pass through the existing onInventory conversion.
    bool prepare(const unsigned char *src, std::vector<unsigned char> &out) const noexcept {
        if (!consumed || !src || !width) return false;
        const size_t extra = width == item32 ? nodes * (node64 - node32) + count * (drop64 - drop32) : 0;
        try { out.assign(consumed + extra, 0); }
        catch (...) { return false; }
        auto *dst = out.data();
        std::memcpy(dst, src, paths);
        dst += paths;
        for (size_t i = 0; i < nodes; ++i, dst += node64) {
            const auto *node = src + paths + i * (width == item32 ? node32 : node64);
            std::memcpy(dst, node, 0x55);
            std::memcpy(dst + 0x68, node + (width == item32 ? 0x60 : 0x68), 2);
            dst[0x80] = node[width == item32 ? 0x6c : 0x80];
        }
        std::memcpy(dst, src + tail, weapons - tail);
        dst += weapons - tail;
        for (size_t i = 0; i < count; ++i, dst += drop64) {
            const auto *weapon = src + weapons + i * (width == item32 ? drop32 : drop64);
            std::memcpy(dst, weapon, 12);
            std::memcpy(dst + item64, weapon + width, 32);
        }
        return true;
    }
};
} // namespace hf1
