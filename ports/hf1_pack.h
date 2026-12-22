// Private Hf1 load cache. Keys describe open native archive entries. No
// pointers, paths, game objects, save data or loose files go into a pack.
#pragma once
#include <windows.h>
#include <cstdint>
#include <memory>
#include <string>

namespace hf1::pack {
inline constexpr uint32_t chunkSize = 64u << 10;

struct File {
    HANDLE archive;
    uint32_t length, offset, position;
};

struct Stamp {
    uint64_t id, volume, length, write, change;
    bool operator==(const Stamp &) const = default;
};

// Compare the live files again at a scene boundary. A numeric handle
// alone is not an identity. Never persist or close these borrowed handles.
struct Archives {
    struct Entry { HANDLE file; Stamp stamp; } entries[32]{};
    unsigned count = 0;
    bool current() const noexcept;
};

// A checkpoint can reload large entries without opening the scene again.
// Retain only complete, immutable reads until the scene closes. Never
// retain native handles or use their numeric values as identity.
class Resident {
    struct Impl;
    std::unique_ptr<Impl> data;
public:
    Resident();
    ~Resident();
    void reset() noexcept;
    uint32_t size() const noexcept;
    const unsigned char *find(const File &file, uint32_t n) const noexcept;
    void keep(const File &file, const void *bytes, uint32_t n) noexcept;
    static constexpr uint32_t minimum = 2u << 20;
    static constexpr uint32_t limit = 16u << 20;
};

struct Stats {
    unsigned reads = 0, served = 0, checked = 0, wrong = 0, notReady = 0;
    unsigned ram = 0, repeated = 0;
    unsigned chunks = 0, workers = 0, failed = 0, unplanned = 0, residentPages = 0;
    uint64_t bytes = 0, available = 0, shared = 0, captured = 0;
    unsigned pages = 0;
    double elapsedMs = 0;
};

// Complete files only. The preloader owns the data until publication.
// Each read scope resolves live archive handles against the stored stamps.
class Library {
    struct Impl;
    std::unique_ptr<Impl> data;
    friend class Cache;
public:
    Library();
    ~Library();
    bool add(const File &file, std::unique_ptr<unsigned char[]> bytes, uint32_t size);
};

class Cache {
    // Expose only the most recent complete library entry to the hot
    // reader. The regular reader owns the stamp and invalidation logic.
    struct Last {
        HANDLE lastRamFile = nullptr;
        const unsigned char *lastBytes = nullptr;
        uint64_t lastKey = 0;
        Stats stats;
    };
    Last *reusable = nullptr;
    struct Impl;
    std::unique_ptr<Impl> data;
public:
    Cache();
    ~Cache();
    Cache(const Cache &) = delete;
    // The calling thread owns the index and all game calls. Workers see
    // immutable disk descriptors and disjoint buffers only.
    void start(const std::wstring &directory, const char *mission, bool verify,
               const Library *library = nullptr, bool preparing = false, bool trim = false);
    // A prepared resource is keyed by its actual read-only span in
    // the library. Do not count this identity check as a byte read.
    const unsigned char *resident(const File &file, uint32_t n) noexcept;
    const unsigned char *repeat(const File &file, uint32_t n) noexcept {
        auto *p = reusable;
        if (!p || !p->lastRamFile || file.archive != p->lastRamFile || !p->lastBytes ||
            p->lastKey != ((uint64_t(file.offset) << 32) | file.length) || p->stats.wrong ||
            !n || file.position >= file.length || n > file.length - file.position) return nullptr;
        auto &s = p->stats;
        ++s.ram;
        ++s.served;
        ++s.reads;
        ++s.repeated;
        s.bytes += n;
        return p->lastBytes + file.position;
    }
    const unsigned char *find(const File &file, uint32_t n) noexcept;
    void remember(const File &file, const void *out, uint32_t n) noexcept;
    void checked(bool same) noexcept;
    void closed(HANDLE archive) noexcept;
    bool collect(Archives &out) const noexcept;
    void forgetHandles() noexcept;
    Stats finish() noexcept;
    static void drain() noexcept;
};
} // namespace hf1::pack
