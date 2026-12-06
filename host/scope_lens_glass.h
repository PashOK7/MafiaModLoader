#pragma once

// Procedural scattering mask for the host's scope lens.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace glass {

constexpr int kSize = 256;

inline float Random(uint32_t &seed) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return float(seed >> 8) / 16777216.0f;
}

// The marks live in the lens, so their positions stay fixed while the world moves.
// Store scattering strength in RGB. The highlight image lights this mask later.
inline void Fill(void *bits, int pitch) {
    std::vector<float> scatter(kSize * kSize);
    auto stamp = [&](float x, float y, float radius, float strength) {
        const float cx = (x + 1.0f) * kSize * 0.5f - 0.5f;
        const float cy = (y + 1.0f) * kSize * 0.5f - 0.5f;
        const float pixels = radius * kSize * 0.5f;
        const int left = std::max(0, int(std::floor(cx - pixels)));
        const int top = std::max(0, int(std::floor(cy - pixels)));
        const int right = std::min(kSize - 1, int(std::ceil(cx + pixels)));
        const int bottom = std::min(kSize - 1, int(std::ceil(cy + pixels)));
        for (int j = top; j <= bottom; ++j) {
            for (int i = left; i <= right; ++i) {
                const float dx = (i - cx) / pixels, dy = (j - cy) / pixels;
                const float w = std::max(0.0f, 1.0f - dx * dx - dy * dy);
                auto &level = scatter[j * kSize + i];
                level = std::max(level, strength * w * w);
            }
        }
    };

    // Soft polishing marks, then a few short hairline scratches.
    stamp(-0.49f, 0.48f, 0.33f, 0.18f);
    stamp(0.61f, -0.39f, 0.29f, 0.14f);
    const float scratches[][5] = {
        {-0.77f, 0.45f, 0.35f, 0.18f, 0.56f},
        {0.37f, 0.68f, 0.36f, -0.20f, 0.48f},
        {0.61f, -0.61f, 0.16f, 0.18f, 0.44f}
    };
    for (const auto &scratch : scratches) {
        for (unsigned i = 0; i <= 96; ++i) {
            const float t = float(i) / 96.0f, taper = 4.0f * t * (1.0f - t);
            stamp(scratch[0] + scratch[2] * t, scratch[1] + scratch[3] * t - 0.017f * taper,
                  0.013f, scratch[4] * taper);
        }
    }

    uint32_t seed = 0x7B521A49;
    for (unsigned i = 0; i < 80; ++i) {
        const float x = 2.0f * Random(seed) - 1.0f, y = 2.0f * Random(seed) - 1.0f;
        const float radius = 0.009f + 0.012f * Random(seed), strength = 0.12f + 0.30f * Random(seed);
        const float distance = x * x + y * y;
        if (distance > 0.23f * 0.23f && distance < 0.96f * 0.96f)
            stamp(x, y, radius, strength);
    }

    for (int y = 0; y < kSize; ++y) {
        auto *row = reinterpret_cast<uint32_t *>(static_cast<unsigned char *>(bits) + y * pitch);
        for (int x = 0; x < kSize; ++x) {
            const auto level = uint32_t(255.0f * scatter[y * kSize + x] + 0.5f);
            row[x] = 0xFF000000 | (level * 0x010101);
        }
    }
}

} // namespace glass
