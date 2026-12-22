// Ready-to-use storage for the two Hf1 operator new calls. Every item
// is a separate, exact-size native malloc. Ownership transfers once.
// There are no interior pointers and no changes to free or realloc.
#pragma once
#include "../host/loading_stock.h"

namespace hf1::loading {
struct AllocationSizes {
    // Rounded frequencies from the game and renderer allocation traces.
    // Small names, tree nodes, mesh data and the common frame sizes.
    // These are budgets, never assumptions about the object's type.
    static constexpr unsigned quota(size_t n) noexcept {
        switch (n) {
        case 16: return 28672;
        case 40: return 24576;
        // The temporary OpenBin dictionary replaced most 48-byte
        // allocations. Reuse that quota for short names and visuals.
        case 48: return 7168;
        case 4: return 8192;
        case 6: case 9: return 5120;
        case 7: return 5632;
        case 20: return 4608;
        case 120: case 192: case 296: case 408: return 512;
        case 1240: return 1024;
        case 56: return 15360;
        case 8: case 592: return 12288;
        case 424: case 480: case 656: return 9216;
        case 24: case 96: return 8192;
        case 128: case 64: return 6144;
        case 72: case 152: return 4096;
        case 80: return 2048;
        case 68: case 104: case 112: case 140: case 224: case 256: return 1024;
        default: return n >= 4 && n <= 23 ? 4096 : n <= 32 && n ? 1024 : 0;
        }
    }
    static constexpr size_t largest = 1240;
};
using Stock = host::loading::Stock<AllocationSizes>;
static_assert(Stock::total(true) <= (36u << 20) && Stock::total(false) == 269312);
} // namespace hf1::loading
