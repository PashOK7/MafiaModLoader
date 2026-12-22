// IShow's seekable archive reader. Each prepared stream owns a separate
// cursor. Keep the same byte count convention as the game's callbacks.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

namespace hf1::music {
struct Source {
    const unsigned char *data = nullptr;
    uint32_t length = 0, pos = 0;
    static size_t read(void *dst, size_t width, size_t count, void *self) noexcept {
        auto &s = *static_cast<Source *>(self);
        if (!width || !count || !dst || count > SIZE_MAX / width || s.pos >= s.length) return 0;
        const auto n = (std::min)(count * width, size_t(s.length - s.pos));
        memcpy(dst, s.data + s.pos, n);
        s.pos += static_cast<uint32_t>(n);
        return n;
    }
    static int seek(void *self, int64_t delta, int mode) noexcept {
        auto &s = *static_cast<Source *>(self);
        if (mode != SEEK_SET && mode != SEEK_CUR && mode != SEEK_END) return -1;
        const int64_t start = mode == SEEK_SET ? 0 : mode == SEEK_CUR ? s.pos : s.length;
        if (delta < -start || delta > s.length - start) return -1;
        s.pos = static_cast<uint32_t>(start + delta);
        return 0;
    }
    static long tell(void *self) noexcept { return static_cast<long>(static_cast<Source *>(self)->pos); }
};

// First native DirectSound lock, eleven notifications of 0xc000 bytes.
// Fill with exactly IShow's read requests. Preserve packet boundaries
// and link numbers when replaying. Incomplete fills remain native.
struct Intro {
    static constexpr int size = 0x84000, refill = 0xc000, chunk = 0x1000;
    static constexpr unsigned limit = 2048;
    std::unique_ptr<char[]> pcm;
    uint16_t packets[limit]{};
    unsigned count = 0, next = 0;
    int position = 0;
    template<class Read>
    bool decode(Read read) {
        pcm = std::make_unique_for_overwrite<char[]>(size);
        int pos = 0;
        while (pos < size) {
            if (count == limit) return false;
            const auto request = (std::min)(chunk, size - pos);
            int link = -1;
            const auto n = read(pcm.get() + pos, request, &link);
            if (link || n <= 0 || n > request) return false;
            packets[count++] = static_cast<uint16_t>(n);
            pos += n;
        }
        return true;
    }
    int read(char *dst, int n, int *link) noexcept {
        if (n <= 0 || !dst || next == count) return 0;
        const auto bytes = (std::min)(n, int(packets[next]));
        memcpy(dst, pcm.get() + position, bytes);
        position += bytes;
        if (link) *link = 0;
        if (!(packets[next] -= static_cast<uint16_t>(bytes))) ++next;
        return bytes;
    }
};
} // namespace hf1::music
