// Inventory on disk. Recognize the format using the enclosing record, not
// a file name, profile, language, item value, or the running process width.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace hf1 {
constexpr unsigned itemCount = 12;
constexpr unsigned item32 = 16, item64 = 24;
constexpr unsigned flagsBytes = 4;
constexpr unsigned bag32 = flagsBytes + itemCount * item32;
constexpr unsigned bag64 = flagsBytes + itemCount * item64;

inline uint32_t recordWord(const unsigned char *p) {
    uint32_t result;
    std::memcpy(&result, p, sizeof result);
    return result;
}

// C_player consists of a packed actor, human, two nullable references,
// the inventory and the fixed player tail. All except the inventory have
// the same disk size. Extra models are serialized by cars only.
inline unsigned playerItemSize(const unsigned char *data, size_t size) {
    constexpr size_t actorBytes = 13, humanBytes = 0x17e, tail = 0x22;
    size_t off = actorBytes + humanBytes;
    if (!data || size < off + 16 + bag32 + tail || data[0] != 3 ||
        recordWord(data + 9) || data[actorBytes] != 6 || data[size - tail] != 1) return 0;
    for (unsigned i = 0; i < 2; ++i) {
        if (size - off < 8) return 0;
        const auto n = recordWord(data + off);
        off += 8;
        if (n > size - off || (n && data[off + n - 1] != 0)) return 0;
        off += n;
    }
    const size_t remaining = size - off;
    return remaining == bag32 + tail ? item32 : remaining == bag64 + tail ? item64 : 0;
}

inline void widenInventory(unsigned char (&out)[bag64], const unsigned char *src) {
    std::memset(out, 0, sizeof out);
    std::memcpy(out, src, flagsBytes);
    for (unsigned i = 0; i < itemCount; ++i) {
        // Preserve the ID, reload state, rounds in the clip and reserve.
        // The last field is a runtime object address, invalid after a load.
        std::memcpy(out + flagsBytes + item64 * i, src + flagsBytes + item32 * i, 12);
    }
}
} // namespace hf1
