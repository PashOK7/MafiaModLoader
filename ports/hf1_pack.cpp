#include "hf1_pack.h"
#include <bcrypt.h>
#include <compressapi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace hf1::pack {
namespace {
using Clock = std::chrono::steady_clock;
using Byte = unsigned char;
using Hash = std::array<Byte, 32>;
constexpr uint32_t mib = 1u << 20;
constexpr uint32_t capacity = 192 * mib;
constexpr uint32_t maxRecords = 65536;
constexpr uint64_t diskBudget = 1024ull * mib;
constexpr uint64_t signature = 0x334b504634364d4d; // MM64FPK3, 64 KiB pages
constexpr uint32_t maxPages = capacity / chunkSize;
constexpr uint32_t maxSources = 96;
constexpr uint32_t maxIndex = 4 * maxRecords;
using Key = std::array<Byte, 12>;
struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    Handle() = default;
    Handle(const Handle &) = delete;
    ~Handle() { reset(); }
    void reset(HANDLE other = INVALID_HANDLE_VALUE) {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = other;
    }
    explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
};
struct Buffer {
    Byte *bytes = nullptr;
    uint32_t size = 0;
    Buffer() = default;
    Buffer(const Buffer &) = delete;
    ~Buffer() { if (bytes) VirtualFree(bytes, 0, MEM_RELEASE); }
    // Reserve a contiguous view so that a read may straddle blocks.
    // Only the blocks selected by the read plan are committed.
    bool reserve(uint32_t n) {
        if (!n || n > capacity) return false;
        bytes = static_cast<Byte *>(VirtualAlloc(nullptr, n, MEM_RESERVE, PAGE_READWRITE));
        return bytes != nullptr;
    }
    bool grow(uint32_t n) {
        if (!n || n > capacity) return false;
        if (!bytes && !reserve(capacity)) return false;
        const uint32_t limit = (n + mib - 1) & ~(mib - 1);
        if (limit <= size) return true;
        if (!VirtualAlloc(bytes + size, limit - size, MEM_COMMIT, PAGE_READWRITE)) return false;
        size = limit;
        return true;
    }
};
struct Range {
    Stamp source;
    uint32_t entry, length, first, count, buffer, reserved;
};
struct Block {
    uint32_t start, size;
    Hash digest;
};
struct Page {
    Key key;
    uint32_t index;
};
struct Header {
    uint64_t format;
    uint32_t records, length, chunks, stored;
    uint32_t pages;
    Key key;
    Hash index, directory, plan;
};
static_assert(sizeof(Range) == 64 && sizeof(Block) == 40 && sizeof(Page) == 16 && sizeof(Header) == 136);

bool hash(const void *src, size_t length, Hash &out) {
    if (!length) src = "";
    return length < UINT32_MAX && BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
        const_cast<Byte *>(static_cast<const Byte *>(src)), static_cast<ULONG>(length),
        out.data(), static_cast<ULONG>(out.size())) == 0;
}
bool identify(HANDLE file, Stamp &s) {
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &info) ||
        !GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof basic)) return false;
    wchar_t path[1024];
    auto n = GetFinalPathNameByHandleW(file, path, static_cast<DWORD>(std::size(path)), FILE_NAME_OPENED);
    if (n < 5 || n >= std::size(path) || _wcsicmp(path + n - 4, L".dta")) return false;
    s = {(uint64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow, info.dwVolumeSerialNumber,
         (uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow, uint64_t(basic.LastWriteTime.QuadPart),
         uint64_t(basic.ChangeTime.QuadPart)};
    return s.id && s.length && s.change && s.write;
}
bool canUse(const std::wstring &path) {
    const auto flags = GetFileAttributesW(path.c_str());
    return flags != INVALID_FILE_ATTRIBUTES && (flags & FILE_ATTRIBUTE_DIRECTORY) &&
           !(flags & FILE_ATTRIBUTE_REPARSE_POINT);
}
std::wstring pathFor(const std::wstring &directory, const Key &h) {
    std::wstring path = directory + L"\\";
    for (size_t j = 0; j < 12; ++j) {
        constexpr wchar_t hex[] = L"0123456789abcdef";
        path += hex[h[j] >> 4];
        path += hex[h[j] & 15];
    }
    return path + L".hf1p";
}
bool parseName(const wchar_t *name, Key &key) {
    if (wcslen(name) != 24 + 5 || wcscmp(name + 24, L".hf1p")) return false;
    unsigned value = 0;
    for (unsigned j = 0; j < 24; ++j) {
        const auto c = name[j];
        if (c >= L'0' && c <= L'9') value = 16 * value + (c - L'0');
        else if (c >= L'a' && c <= L'f') value = 16 * value + (c - L'a') + 10;
        else return false;
        if (j % 2) {
            key[j / 2] = static_cast<Byte>(value);
            value = 0;
        }
    }
    return true;
}
bool space(const std::wstring &directory, uint64_t bytes) {
    ULARGE_INTEGER available{};
    if (!GetDiskFreeSpaceExW(directory.c_str(), &available, nullptr, nullptr) ||
        available.QuadPart < 2 * diskBudget + bytes) return false;
    WIN32_FIND_DATAW entry;
    auto scan = FindFirstFileW((directory + L"\\*.hf1p").c_str(), &entry);
    if (scan == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    do {
        bytes += (uint64_t(entry.nFileSizeHigh) << 32) | entry.nFileSizeLow;
        if (bytes > diskBudget) break;
    } while (FindNextFileW(scan, &entry));
    const auto code = GetLastError();
    FindClose(scan);
    return bytes <= diskBudget && code == ERROR_NO_MORE_FILES;
}

bool readAt(HANDLE file, HANDLE event, uint32_t at, void *target, uint32_t size) {
    OVERLAPPED op{};
    op.hEvent = event;
    op.Offset = at;
    DWORD got = 0;
    if (!ReadFile(file, target, size, &got, &op)) {
        if (GetLastError() != ERROR_IO_PENDING || !GetOverlappedResult(file, &op, &got, TRUE)) return false;
    }
    return got == size;
}
bool writeAll(HANDLE file, const void *src, size_t bytes) {
    DWORD written = 0;
    return bytes < UINT32_MAX && WriteFile(file, src, static_cast<DWORD>(bytes), &written, nullptr)
        && written == bytes;
}

struct Image {
    Header header{};
    std::vector<Range> records;
    std::vector<Block> blocks;
    std::vector<Page> plan;
    Buffer payload;
    uint32_t chunkBytes(uint32_t i) const {
        return std::min(chunkSize, header.length - i * chunkSize);
    }
    size_t indexBytes() const { return records.size() * sizeof(Range); }
    size_t directoryBytes() const { return blocks.size() * sizeof(Block); }
    size_t planBytes() const { return plan.size() * sizeof(Page); }
    uint32_t body() const { return static_cast<uint32_t>(sizeof header + indexBytes() + directoryBytes() + planBytes()); }
    bool readIndex(HANDLE f, const Key &expected) {
        LARGE_INTEGER size;
        BY_HANDLE_FILE_INFORMATION info{};
        Handle event;
        event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event || !GetFileInformationByHandle(f, &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            !GetFileSizeEx(f, &size) || !readAt(f, event.value, 0, &header, sizeof header) ||
            header.format != signature || header.key != expected || header.records > maxRecords ||
            !header.pages || header.pages > maxPages || header.length > capacity || header.stored > header.length ||
            header.chunks != (header.length + chunkSize - 1) / chunkSize) return false;
        records.resize(header.records);
        blocks.resize(header.chunks);
        plan.resize(header.pages);
        Hash check{};
        if (size.QuadPart != body() + header.stored ||
            (indexBytes() && !readAt(f, event.value, sizeof header, records.data(), static_cast<DWORD>(indexBytes()))) ||
            !hash(records.data(), indexBytes(), check) || check != header.index ||
            (directoryBytes() && !readAt(f, event.value, static_cast<DWORD>(sizeof header + indexBytes()), blocks.data(),
                    static_cast<DWORD>(directoryBytes()))) ||
            !hash(blocks.data(), directoryBytes(), check) || check != header.directory ||
            !readAt(f, event.value, static_cast<DWORD>(body() - planBytes()), plan.data(), static_cast<DWORD>(planBytes())) ||
            !hash(plan.data(), planBytes(), check) || check != header.plan) return false;
        for (const auto &p : plan)
            if (p.index >= maxPages || (p.key == expected && p.index >= header.chunks)) return false;
        uint32_t cursor = 0;
        for (const auto &r : records) {
            if (!r.count || r.buffer != cursor || r.count > header.length - cursor ||
                r.first >= r.length || r.count > r.length - r.first || r.reserved) return false;
            cursor += r.count;
        }
        if (cursor != header.length) return false;
        cursor = 0;
        for (uint32_t i = 0; i < header.chunks; ++i) {
            const auto &b = blocks[i];
            if (b.start != cursor || !b.size || b.size > chunkBytes(i)) return false;
            cursor += b.size;
        }
        return cursor == header.stored && (!header.length || payload.reserve(header.length));
    }
};

unsigned concurrency() {
    // At most half the logical processors, leaving the foreground renderer,
    // loader, audio mixer and OS their own time even on small systems.
    return std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u);
}
struct Compressor {
    COMPRESSOR_HANDLE h = nullptr;
    Compressor() { CreateCompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &h); }
    ~Compressor() { if (h) CloseCompressor(h); }
};
struct Decoder {
    DECOMPRESSOR_HANDLE h = nullptr;
    Decoder() { CreateDecompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &h); }
    ~Decoder() { if (h) CloseDecompressor(h); }
};

// Detached from the producer at the end of scene loading. No game code
// or pointers are used by the writer. Joining it is part of engine stop.
struct Write {
    std::wstring directory, path;
    std::unique_ptr<Image> image;

    void operator()() noexcept {
        try {
            auto &im = *image;
            auto &head = im.header;
            head.format = signature;
            head.records = static_cast<uint32_t>(im.records.size());
            head.chunks = (head.length + chunkSize - 1) / chunkSize;
            head.pages = static_cast<uint32_t>(im.plan.size());
            if (!head.pages || head.pages > maxPages) return;
            im.blocks.resize(head.chunks);
            if (!canUse(directory) || !space(directory, im.body() + head.length)) return;
            std::vector<std::unique_ptr<Byte[]>> packed(head.chunks);
            std::atomic_uint next{};
            {
                std::vector<std::jthread> pool;
                for (unsigned j = 0; j < std::min(head.chunks, concurrency()); ++j) {
                    pool.emplace_back([&] {
                        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                        Compressor codec;
                        for (;;) {
                            const unsigned i = next.fetch_add(1, std::memory_order_relaxed);
                            if (i >= head.chunks) return;
                            auto &b = im.blocks[i];
                            auto *source = im.payload.bytes + i * chunkSize;
                            auto n = im.chunkBytes(i);
                            auto *compressed = new(std::nothrow) Byte[n];
                            size_t actual = 0;
                            if (codec.h && compressed && Compress(codec.h, source, n, compressed, n, &actual) &&
                                actual && actual < n) {
                                packed[i].reset(compressed);
                                n = static_cast<uint32_t>(actual);
                                source = compressed;
                            } else delete[] compressed;
                            if (!hash(source, n, b.digest)) return;
                            b.size = n;
                        }
                    });
                }
            }
            for (auto &b : im.blocks) {
                if (!b.size) return;
                b.start = head.stored;
                head.stored += b.size;
            }
            if (!hash(im.records.data(), im.indexBytes(), head.index) ||
                !hash(im.blocks.data(), im.directoryBytes(), head.directory) ||
                !hash(im.plan.data(), im.planBytes(), head.plan)) return;
            const auto temp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
            Handle out;
            out.reset(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!out) return;
            bool ok = writeAll(out.value, &head, sizeof head) &&
                      (!im.indexBytes() || writeAll(out.value, im.records.data(), im.indexBytes())) &&
                      (!im.directoryBytes() || writeAll(out.value, im.blocks.data(), im.directoryBytes())) &&
                      writeAll(out.value, im.plan.data(), im.planBytes());
            for (uint32_t i = 0; i < head.chunks && ok; ++i)
                ok = writeAll(out.value, packed[i] ? packed[i].get() : im.payload.bytes + i * chunkSize, im.blocks[i].size);
            out.reset();
            if (!ok || !MoveFileW(temp.c_str(), path.c_str())) DeleteFileW(temp.c_str());
        } catch (...) {}
    }
};
struct Writer {
    std::atomic_bool busy{};
    // No CRT thread destructor under the loader lock if the process
    // exits outside the normal engine stop path.
    PTP_WORK work = nullptr;
    struct Request { Writer *owner; Write job; };
    static void CALLBACK run(PTP_CALLBACK_INSTANCE, void *p, PTP_WORK) noexcept {
        std::unique_ptr<Request> request(static_cast<Request *>(p));
        auto *owner = request->owner;
        request->job();
        request.reset();
        owner->busy.store(false);
    }
    void join() noexcept {
        if (!work) return;
        WaitForThreadpoolWorkCallbacks(work, FALSE);
        CloseThreadpoolWork(work);
        work = nullptr;
    }
    void start(Write item) noexcept {
        if (busy.load()) return;
        join();
        auto *request = new(std::nothrow) Request{this, std::move(item)};
        if (!request) return;
        work = CreateThreadpoolWork(run, request, nullptr);
        if (!work) { delete request; return; }
        busy = true;
        SubmitThreadpoolWork(work);
    }
};
Writer writer;
} // namespace

struct Resident::Impl {
    struct Whole {
        Stamp id;
        uint32_t offset, length;
        std::unique_ptr<Byte[]> bytes;
    };
    std::array<Whole, limit / minimum> entries{};
    uint32_t count = 0, used = 0;
};
Resident::Resident() = default;
Resident::~Resident() = default;
void Resident::reset() noexcept { data.reset(); }
uint32_t Resident::size() const noexcept { return data ? data->used : 0; }
const Byte *Resident::find(const File &f, uint32_t n) const noexcept {
    if (!data || n < minimum || f.position || f.length != n) return nullptr;
    Stamp current{};
    if (!identify(f.archive, current)) return nullptr;
    for (uint32_t i = 0; i != data->count; ++i) {
        const auto &e = data->entries[i];
        if (e.offset == f.offset && e.length == f.length && e.id == current) return e.bytes.get();
    }
    return nullptr;
}
void Resident::keep(const File &f, const void *bytes, uint32_t n) noexcept {
    if (!bytes || n < minimum || f.position || f.length != n || n > limit - size()) return;
    MEMORYSTATUSEX mem{sizeof mem};
    Stamp current{};
    if (!GlobalMemoryStatusEx(&mem) || mem.ullAvailPhys < 8ull * capacity || !identify(f.archive, current)) return;
    if (!data) data.reset(new(std::nothrow) Impl);
    if (!data || data->count == data->entries.size()) return;
    for (uint32_t i = 0; i != data->count; ++i) {
        const auto &e = data->entries[i];
        if (e.offset == f.offset && e.length == f.length && e.id == current) return;
    }
    auto &e = data->entries[data->count];
    e.bytes.reset(new(std::nothrow) Byte[n]);
    if (!e.bytes) return;
    memcpy(e.bytes.get(), bytes, n);
    e.id = current;
    e.offset = f.offset;
    e.length = f.length;
    ++data->count;
    data->used += n;
}

struct Library::Impl {
    struct Source {
        Stamp identity;
        std::unordered_map<uint64_t, std::unique_ptr<Byte[]>> files;
    };
    std::deque<Source> sources;
};
Library::Library() : data(std::make_unique<Impl>()) {}
Library::~Library() = default;
bool Library::add(const File &file, std::unique_ptr<Byte[]> bytes, uint32_t size) {
    Stamp stamp{};
    if (!bytes || !size || file.position || size != file.length || !identify(file.archive, stamp)) return false;
    const uint64_t key = (uint64_t(file.offset) << 32) | file.length;
    for (auto &s : data->sources)
        if (s.identity == stamp) return s.files.try_emplace(key, std::move(bytes)).second;
    data->sources.push_back({stamp, {}});
    data->sources.back().files.emplace(key, std::move(bytes));
    return true;
}

struct Cache::Impl : Cache::Last {
    // All range and file identities come from the live archive reader.
    // A donor contributes its own immutable bytes only. A plan never
    // recursively imports another plan or supplies a path to the OS.
    struct Source {
        Image image;
        Handle handle;
        bool classified = false;
        struct State {
            bool queued = false, listed = false;
            bool needed = false;
            std::atomic_bool ready{};
        };
        State state[maxPages]{};
    };
    struct Span {
        Source *source = nullptr;
        const Range *range = nullptr;
    };
    struct Archive {
        Stamp identity{};
        bool valid = false;
        const Library::Impl::Source *ram = nullptr;
        std::unordered_map<uint64_t, std::vector<Span>> entries;
        static uint64_t key(uint32_t offset, uint32_t length) {
            return (uint64_t(offset) << 32) | length;
        }
    };
    std::wstring directory, path;
    Key key{};
    bool cold = false, covered = false;
    std::unique_ptr<Image> capture;
    std::vector<std::unique_ptr<Source>> sources;
    std::vector<Key> attempted;
    size_t records = 0;
    std::unordered_map<HANDLE, Archive> archives;
    HANDLE lastFile = nullptr;
    Span recent;
    const Library::Impl *library = nullptr;
    const Byte *memory(const File &file) {
        const auto id = Archive::key(file.offset, file.length);
        if (file.archive != lastRamFile || id != lastKey) {
            const auto *s = archive(file.archive).ram;
            lastRamFile = file.archive;
            lastKey = id;
            lastBytes = nullptr;
            if (s) {
                auto it = s->files.find(id);
                if (it != s->files.end()) lastBytes = it->second.get();
            }
        }
        return lastBytes ? lastBytes + file.position : nullptr;
    }

    // The game is the only producer. Each worker fills a different
    // block. Only the ready flag publishes its contents to the reader.
    struct Job { Source *source; uint32_t page; };
    std::array<Job, maxPages> jobs{};
    std::mutex lock;
    std::condition_variable changed;
    uint32_t next = 0, count = 0;
    bool stopping = false;
    std::atomic_uint failed{};
    Clock::time_point started;
    std::atomic<Clock::rep> finished{};
    std::vector<std::jthread> pool;

    ~Impl() { stop(); }
    void stop() noexcept {
        if (pool.empty()) return;
        {
            std::scoped_lock guard(lock);
            stopping = true;
        }
        changed.notify_all();
        pool.clear();
    }
    Source *openSource(const Key &id, bool primary = false) {
        for (auto &s : sources) if (s->image.header.key == id) return s.get();
        // A missing donor can be named on thousands of pages. Only try it
        // once, and bound the total file opens even for a damaged plan.
        if (attempted.size() == maxSources || records >= maxIndex ||
            std::find(attempted.begin(), attempted.end(), id) != attempted.end()) return nullptr;
        attempted.push_back(id);
        auto s = std::make_unique<Source>();
        s->handle.reset(CreateFileW(pathFor(directory, id).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_OVERLAPPED | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!s->handle) {
            if (primary && GetLastError() == ERROR_FILE_NOT_FOUND) cold = true;
            return nullptr;
        }
        if (!s->image.readIndex(s->handle.value, id)) {
            if (primary) ++failed;
            return nullptr;
        }
        if (s->image.records.size() > maxIndex - records) return nullptr;
        records += s->image.records.size();
        sources.push_back(std::move(s));
        return sources.back().get();
    }
    void donors() {
        WIN32_FIND_DATAW f;
        struct Scan {
            HANDLE h;
            ~Scan() { if (h != INVALID_HANDLE_VALUE) FindClose(h); }
        } scan{FindFirstFileW((directory + L"\\*.hf1p").c_str(), &f)};
        if (scan.h == INVALID_HANDLE_VALUE) return;
        unsigned files = 0;
        do {
            if (++files > maxSources || records >= maxIndex) break;
            Key id;
            if (!(f.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
                parseName(f.cFileName, id) && id != key) openSource(id);
        } while (FindNextFileW(scan.h, &f));
    }
    Archive &archive(HANDLE handle) {
        auto [it, fresh] = archives.try_emplace(handle);
        auto &a = it->second;
        if (!fresh || !identify(handle, a.identity)) return a;
        if (library) {
            for (const auto &s : library->sources)
                if (s.identity == a.identity) { a.ram = &s; break; }
        }
        for (auto &s : sources) {
            for (auto &r : s->image.records) {
                if (r.source == a.identity && !(s->classified && a.ram &&
                    a.ram->files.contains(Archive::key(r.entry, r.length))))
                    a.entries[Archive::key(r.entry, r.length)].push_back({s.get(), &r});
            }
        }
        for (auto &[offset, list] : a.entries) {
            if (list.size() <= 1) continue;
            std::sort(list.begin(), list.end(), [](const Span &x, const Span &y) {
                if (x.range->first == y.range->first) return x.range->count > y.range->count;
                return x.range->first < y.range->first;
            });
            // Keep the interval with the furthest end at every start.
            size_t keep = 0;
            uint32_t end = 0;
            for (const auto &span : list) {
                const auto *r = span.range;
                if (r->first + r->count <= end) continue;
                end = r->first + r->count;
                list[keep++] = span;
            }
            list.resize(keep);
        }
        a.valid = true;
        return a;
    }
    void queue(Source &s, uint32_t i) {
        if (i >= s.image.header.chunks || s.state[i].queued || stats.chunks >= maxPages) return;
        s.state[i].queued = true;
        stats.available += s.image.chunkBytes(i);
        ++stats.chunks;
        {
            std::scoped_lock guard(lock);
            jobs[count++] = {&s, i};
        }
        changed.notify_one();
    }
    void worker() noexcept {
        Handle event;
        event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        Decoder codec;
        std::unique_ptr<Byte[]> chunk(new(std::nothrow) Byte[chunkSize]);
        if (!event || !chunk) { ++failed; return; }
        for (;;) {
            Job job;
            {
                std::unique_lock guard(lock);
                if (cold) changed.wait(guard, [&] { return next != count || stopping; });
                if (stopping || next == count) return;
                job = jobs[next++];
            }
            auto &s = *job.source;
            auto &im = s.image;
            const auto i = job.page;
            const auto &b = im.blocks[i];
            const auto n = im.chunkBytes(i);
            auto *target = im.payload.bytes + i * chunkSize;
            auto *stored = b.size < n ? chunk.get() : target;
            size_t actual = 0;
            Hash check{};
            if (!VirtualAlloc(target, n, MEM_COMMIT, PAGE_READWRITE) ||
                !readAt(s.handle.value, event.value, im.body() + b.start, stored, b.size) ||
                !hash(stored, b.size, check) || check != b.digest ||
                (b.size < n && (!codec.h || !Decompress(codec.h, stored, b.size, target, n, &actual) || actual != n))) {
                ++failed;
                continue;
            }
            s.state[i].ready.store(true, std::memory_order_release);
            const auto dt = (Clock::now() - started).count();
            auto prev = finished.load();
            while (prev < dt && !finished.compare_exchange_weak(prev, dt)) {}
        }
    }
    // The foreground owns the library gate. A disk page may contain
    // pieces of several files. Omit it only if *every* byte belongs to
    // a complete resident entry with the very same archive identity.
    // Live reads still validate the handle, stamp, entry and range.
    bool fromDisk(Source &s, uint32_t i, const Library::Impl &ram) {
        if (i >= s.image.header.chunks) return false;
        if (!s.classified) {
            const Library::Impl::Source *last = nullptr;
            for (const auto &r : s.image.records) {
                if (!last || last->identity != r.source) {
                    last = nullptr;
                    for (const auto &archive : ram.sources)
                        if (archive.identity == r.source) { last = &archive; break; }
                }
                if (last && last->files.contains(Archive::key(r.entry, r.length))) continue;
                const uint32_t end = (r.buffer + r.count - 1) / chunkSize;
                for (uint32_t j = r.buffer / chunkSize; j <= end; ++j) s.state[j].needed = true;
            }
            s.classified = true;
        }
        auto &page = s.state[i];
        if (page.needed) return true;
        if (!page.listed) { page.listed = true; ++stats.residentPages; }
        return false;
    }
    void open(bool compare, const Library::Impl *partial) {
        if (auto *primary = openSource(key, true)) {
            // Only the blocks actually requested by this mission, in the
            // order first touched, including blocks stored by other maps.
            for (auto &entry : primary->image.plan) {
                auto *s = openSource(entry.key);
                if (s && (!partial || fromDisk(*s, entry.index, *partial))) queue(*s, entry.index);
            }
        } else if (cold) {
            if (compare) return;
            donors();
            if (!writer.busy.load() && space(directory, chunkSize)) {
                capture = std::make_unique<Image>();
                capture->header.key = key;
                capture->plan.reserve(maxPages);
            }
        }
        if (sources.empty()) return;
        started = Clock::now();
        stats.workers = cold ? concurrency() : std::min(stats.chunks, concurrency());
        for (unsigned i = 0; i < stats.workers; ++i) pool.emplace_back([this] { worker(); });
        if (compare) pool.clear();
    }
    const Byte *lookup(const File &file, uint32_t n) {
        covered = false;
        if ((!library && sources.empty()) || stats.wrong || file.position >= file.length || n > file.length - file.position)
            return nullptr;
        ++stats.reads;
        if (library) {
            if (const auto *bytes = memory(file)) {
                ++stats.served;
                ++stats.ram;
                stats.bytes += n;
                return bytes;
            }
            if (sources.empty()) return nullptr;
        }
        auto covers = [&](const Range &r) {
            return file.length == r.length && file.position >= r.first && n <= r.count &&
                   file.position - r.first <= r.count - n;
        };
        if (file.archive != lastFile || !recent.range || recent.range->entry != file.offset || !covers(*recent.range)) {
            const auto &a = archive(file.archive);
            if (!a.valid) return nullptr;
            auto it = a.entries.find(Archive::key(file.offset, file.length));
            if (it == a.entries.end()) return nullptr;
            const auto &list = it->second;
            auto after = std::upper_bound(list.begin(), list.end(), file.position,
                [](uint32_t pos, const Span &r) { return pos < r.range->first; });
            if (after == list.begin() || !covers(*(after - 1)->range)) return nullptr;
            recent = *(after - 1);
            lastFile = file.archive;
        }
        auto &s = *recent.source;
        const uint32_t at = recent.range->buffer + (file.position - recent.range->first);
        bool ready = true, queued = true;
        for (auto i = at / chunkSize; i <= (at + n - 1) / chunkSize; ++i) {
            auto &state = s.state[i];
            if (cold && !state.listed) {
                if (capture && capture->plan.size() < maxPages)
                    capture->plan.push_back({s.image.header.key, i});
                state.listed = true;
                // Bounded lookahead on first encounter. Do not copy late
                // bytes back into another pack or wait on the loader.
                for (uint32_t j = i; j < i + 8; ++j) queue(s, j);
            }
            queued &= state.queued;
            ready &= state.ready.load(std::memory_order_acquire);
        }
        covered = true;
        if (!queued) { ++stats.unplanned; return nullptr; }
        if (!ready) { ++stats.notReady; return nullptr; }
        ++stats.served;
        stats.bytes += n;
        if (s.image.header.key != key) stats.shared += n;
        return s.image.payload.bytes + at;
    }
    void append(const File &file, const void *src, uint32_t n) {
        if (covered || !capture || !n || file.position >= file.length || n > file.length - file.position) return;
        auto &im = *capture;
        uint32_t &at = im.header.length;
        if (n > capacity - at || im.records.size() >= maxRecords) return;
        const auto first = (at + chunkSize - 1) / chunkSize;
        const auto limit = (at + n + chunkSize - 1) / chunkSize;
        if (im.plan.size() + (limit - first) > maxPages) return;
        const auto &a = archive(file.archive);
        if (!a.valid || !im.payload.grow(at + n)) return;
        Range *last = im.records.empty() ? nullptr : &im.records.back();
        if (last && last->source == a.identity && last->entry == file.offset &&
            last->length == file.length && last->first + last->count == file.position)
            last->count += n;
        else
            im.records.push_back({a.identity, file.offset, file.length, file.position, n, at, 0});
        for (auto i = first; i < limit; ++i) im.plan.push_back({key, i});
        memcpy(im.payload.bytes + at, src, n);
        at += n;
    }
};
Cache::Cache() = default;
Cache::~Cache() = default;
void Cache::start(const std::wstring &directory, const char *mission, bool verify,
                  const Library *library, bool preparing, bool trim) {
    if (data) return;
    if (library && !preparing) {
        data = std::make_unique<Impl>();
        data->library = library->data.get();
        reusable = data.get();
        return;
    }
    Hash id{};
    if (!mission || !*mission || directory.empty() || !hash(mission, strlen(mission), id)) return;
    MEMORYSTATUSEX mem{sizeof mem};
    if (!GlobalMemoryStatusEx(&mem) || mem.ullAvailPhys < 8ull * capacity) return;
    if (!verify) CreateDirectoryW(directory.c_str(), nullptr);
    if (!canUse(directory)) return;
    auto tmp = std::make_unique<Impl>();
    tmp->directory = directory;
    std::copy_n(id.begin(), tmp->key.size(), tmp->key.begin());
    tmp->path = pathFor(directory, tmp->key);
    tmp->open(verify, trim && library ? library->data.get() : nullptr);
    // Keep cold capture whole. A partial warm-up must never cause a
    // permanent hole in a new mission's reusable disk plan.
    if (library && !tmp->cold) tmp->library = library->data.get();
    data = std::move(tmp);
}
const Byte *Cache::resident(const File &file, uint32_t n) noexcept {
    try {
        if (data && data->library && !data->stats.wrong && n &&
            file.position < file.length && n <= file.length - file.position)
            return data->memory(file);
    } catch (...) {}
    return nullptr;
}
const Byte *Cache::find(const File &file, uint32_t n) noexcept {
    try { if (data && n) return data->lookup(file, n); } catch (...) {}
    return nullptr;
}
void Cache::remember(const File &file, const void *out, uint32_t n) noexcept {
    try { if (data && out) data->append(file, out, n); } catch (...) {}
}
void Cache::checked(bool same) noexcept {
    if (data) {
        ++data->stats.checked;
        if (!same) ++data->stats.wrong;
    }
}
bool Archives::current() const noexcept {
    if (!count || count > std::size(entries)) return false;
    for (unsigned i = 0; i < count; ++i) {
        Stamp now{};
        if (!identify(entries[i].file, now) || now != entries[i].stamp) return false;
    }
    return true;
}

bool Cache::collect(Archives &out) const noexcept {
    if (!data || data->archives.empty() || out.count > std::size(out.entries)) return false;
    for (const auto &[file, entry] : data->archives) {
        if (!entry.valid) return false;
        unsigned i = 0;
        while (i < out.count && out.entries[i].file != file) ++i;
        if (i == out.count) {
            if (i == std::size(out.entries)) return false;
            out.entries[out.count++] = {file, entry.identity};
        } else if (out.entries[i].stamp != entry.identity) return false;
    }
    return out.current();
}

void Cache::closed(HANDLE archive) noexcept {
    if (!data) return;
    if (data->lastRamFile == archive) data->lastRamFile = nullptr;
    if (data->lastFile == archive) {
        data->lastFile = nullptr;
        data->recent = {};
    }
    data->archives.erase(archive);
}
void Cache::forgetHandles() noexcept {
    if (!data) return;
    data->lastRamFile = nullptr;
    data->archives.clear();
    data->lastFile = nullptr;
    data->recent = {};
}
Stats Cache::finish() noexcept {
    reusable = nullptr;
    auto session = std::move(data);
    if (!session) return {};
    auto &s = session->stats;
    session->stop();
    s.workers = std::min(s.workers, s.chunks);
    if (s.chunks)
        s.elapsedMs = std::chrono::duration<double, std::milli>(Clock::duration(session->finished.load())).count();
    s.failed = session->failed.load();
    if (session->capture && !s.failed && !s.wrong &&
        (session->capture->header.length >= chunkSize || session->capture->plan.size() >= 2)) {
        s.captured = session->capture->header.length;
        s.pages = static_cast<unsigned>(session->capture->plan.size());
        writer.start({std::move(session->directory), std::move(session->path), std::move(session->capture)});
    }
    return s;
}
void Cache::drain() noexcept { writer.join(); }
} // namespace hf1::pack
