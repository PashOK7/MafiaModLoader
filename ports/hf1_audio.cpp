// Hf1 ships both a placeholder import DLL and a working Vorbis decoder.
// The engine's legacy OggVorbis_File allocation cannot hold the latter's
// private state. Keep just a pointer in the old allocation and own the
// decoder until LS3D has joined the refill thread and calls ov_clear.
#include "hf1_audio.h"
#include "hf1_music.h"
#include "host.h"
#include "load_lookup.h"
#include <MinHook.h>
#include <intrin.h>
#include <cstdint>
#include <new>

namespace hf1 {
namespace {
struct Callbacks {
    size_t (*read)(void *, size_t, size_t, void *);
    int (*seek)(void *, int64_t, int);
    int (*close)(void *);
    long (*tell)(void *);
};
struct Decoder {
    int (*clear)(void *);
    int (*open)(void *, void *, const char *, long, Callbacks);
    void *(*info)(void *, int);
    long (*read)(void *, char *, int, int, int, int, int *);
    int (*seek)(void *, double);
    double (*tell)(void *);
    long (*links)(void *);
} decoder{};
struct Stream {
    // Verified against the bundled libvorbisfile64.dll, through the last
    // callback field written by its open implementation (+0x338..+0x347).
    alignas(16) unsigned char storage[0x348];
    void *source = nullptr;
    int (*close)(void *) = nullptr;
    bool opened = false;
    music::Source input;
    std::shared_ptr<const unsigned char> bytes;
    std::unique_ptr<music::Intro> intro;
    std::unique_ptr<Stream> compare;
    unsigned checked = 0;
    bool mismatch = false, report = false;
    int release() noexcept {
        int status = opened ? decoder.clear(storage) : 0;
        opened = false;
        if (close) close(source);
        close = nullptr;
        return status;
    }
    ~Stream() { release(); }
    long read(char *out, int n, int big, int word, int sign, int *link) {
        if (intro) {
            const auto used = intro->read(out, n, link);
            if (intro->position == music::Intro::size) {
                intro.reset();
                if (report) HLOG("Hf1 music: prepared first buffer %u bytes", music::Intro::size);
            }
            return used;
        }
        return decoder.read(storage, out, n, big, word, sign, link);
    }
};
static_assert(sizeof(Callbacks) == 32);
bool enabled;
DWORD audioOwner;
const void *afterOpen;
bool verifyMusic, auditMusic;

// The producer alone adds slots before publishing the archive library.
// The game consumes a decoder once. No game code or wait is needed to
// replenish it, and two simultaneous plays cannot share a file cursor.
struct Track {
    const unsigned char *data = nullptr;
    unsigned length = 0;
    std::atomic<Stream *> ready{};
    bool failed = false;
};
std::array<Track, 256> tracks;
unsigned listed;
std::atomic_uint generation;

std::unique_ptr<Stream> decode(const unsigned char *data, unsigned length) noexcept {
    try {
        auto s = std::make_unique<Stream>();
        s->input = {data, length};
        Callbacks callbacks{music::Source::read, music::Source::seek, nullptr, music::Source::tell};
        if (decoder.open(&s->input, s->storage, nullptr, 0, callbacks)) return {};
        s->opened = true;
        if (decoder.links(s->storage) != 1 || !decoder.info(s->storage, -1)) return {};
        s->intro = std::make_unique<music::Intro>();
        if (s->intro->decode([&](char *dst, int n, int *link) {
                return decoder.read(s->storage, dst, n, 0, 2, 1, link);
            })) return s;
    } catch (...) {}
    return {};
}
std::unique_ptr<Stream> take(void *source) noexcept {
    unsigned handle;
    memcpy(&handle, source, sizeof handle);
    auto key = music::resident(handle);
    if (!key) return {};
    for (unsigned i = 0; i < listed; ++i) {
        if (tracks[i].data != key.get()) continue;
        std::unique_ptr<Stream> s(tracks[i].ready.exchange(nullptr));
        if (s) {
            s->bytes = std::move(key);
            music::wake();
        }
        return s;
    }
    return {};
}

int open(void *source, Stream **slot, const char *initial, long length, Callbacks cb) {
    std::unique_ptr<Stream> ready;
    if (afterOpen && _ReturnAddress() == afterOpen && GetCurrentThreadId() == audioOwner &&
        source && !initial && !length && cb.read && cb.seek && cb.close && cb.tell)
        ready = take(source);
    if (ready && !verifyMusic) {
        ready->close = cb.close;
        ready->source = source;
        ready->report = auditMusic;
        *slot = ready.release();
        return 0;
    }
    auto *s = *slot = new (std::nothrow) Stream{};
    if (!s) {
        if (cb.close) cb.close(source);
        return -1;
    }
    s->source = source;
    s->close = cb.close;
    // LS3D also calls clear on a failed open. Own the data source here
    // so an invalid file is closed exactly once on either path.
    cb.close = nullptr;
    int result = decoder.open(source, s->storage, initial, length, cb);
    s->opened = result == 0;
    if (s->opened && ready) s->compare = std::move(ready);
    return result;
}
int clear(Stream **slot) {
    auto *s = *slot;
    if (!s) return 0;
    *slot = nullptr;
    if (s->compare)
        HLOG("Hf1 music: %u bytes compared, %u mismatches", s->checked, unsigned(s->mismatch));
    int status = s->release();
    delete s;
    return status;
}
void *info(Stream **slot, int index) { return decoder.info((*slot)->storage, index); }
long read(Stream **slot, char *out, int bytes, int big, int word, int sign, int *stream) {
    auto &s = **slot;
    const auto n = s.read(out, bytes, big, word, sign, stream);
    // In verification mode the original stream drives playback. Compare
    // packets through the first refill, including the first time query.
    if (s.compare && !s.mismatch && s.checked < music::Intro::size + music::Intro::refill) {
        char buffer[music::Intro::chunk];
        int link = -1;
        if (bytes <= 0 || bytes > int(sizeof buffer) || n < 0 || n > bytes ||
            s.compare->read(buffer, bytes, big, word, sign, &link) != n ||
            (n && (!stream || *stream != link || memcmp(out, buffer, n)))) s.mismatch = true;
        else {
            s.checked += n;
            if (s.checked == music::Intro::size) {
                s.mismatch = decoder.tell(s.storage) != decoder.tell(s.compare->storage);
                HLOG("Hf1 music: first %u bytes verified, %u mismatches", s.checked, unsigned(s.mismatch));
            }
        }
    }
    return n;
}
int seek(Stream **slot, double time) {
    auto &s = **slot;
    s.intro.reset();
    const int result = decoder.seek(s.storage, time);
    if (s.compare && !s.mismatch) {
        s.compare->intro.reset();
        if (decoder.seek(s.compare->storage, time) != result) s.mismatch = true;
    }
    return result;
}
double tell(Stream **slot) { return decoder.tell((*slot)->storage); }

template<typename F>
bool resolve(HMODULE lib, const char *entry, F &out) {
    out = reinterpret_cast<F>(GetProcAddress(lib, entry));
    return out != nullptr;
}
} // namespace

bool musicReady() { return enabled; }

bool music::enabledForLoad() noexcept { return enabled && afterOpen; }
unsigned music::count() noexcept { return listed; }
void music::prepare(const unsigned char *data, unsigned length) noexcept {
    if (listed == tracks.size() || length < 64 || length > (64u << 20) || memcmp(data, "OggS", 4)) return;
    auto s = decode(data, length);
    if (!s) return;
    auto &t = tracks[listed++];
    t.data = data;
    t.length = length;
    t.failed = false;
    t.ready = s.release();
}
void music::wake() noexcept {
    ++generation;
    generation.notify_one();
}
void music::refill(const std::atomic_bool &cancel) noexcept {
    while (listed) {
        const auto start = generation.load();
        for (unsigned i = 0; i < listed; ++i) {
            if (cancel.load()) return;
            auto &t = tracks[i];
            if (t.ready.load() || t.failed) continue;
            auto s = decode(t.data, t.length);
            if (!s) t.failed = true;
            else t.ready = s.release();
        }
        if (cancel.load()) return;
        generation.wait(start);
    }
}
void music::reset() noexcept {
    while (listed) delete tracks[--listed].ready.exchange(nullptr);
}

bool enableMusic(const OggSites &sites, HMODULE codec) {
    enabled = false;
    afterOpen = nullptr;
    if (!codec || !sites.worker || !sites.close || !sites.destroy || !sites.fill ||
        !resolve(codec, "ov_clear", decoder.clear) || !resolve(codec, "ov_open_callbacks", decoder.open) ||
        !resolve(codec, "ov_info", decoder.info) || !resolve(codec, "ov_read", decoder.read) ||
        !resolve(codec, "ov_time_seek", decoder.seek) || !resolve(codec, "ov_time_tell", decoder.tell)) return false;

    wchar_t tier[32]{};
    auto mode = load_lookup::mode();
    if (sites.initial && mode != load_lookup::Mode::Native &&
        GetEnvironmentVariableW(L"MML_HF1_LOAD", tier, 32) < 32 &&
        wcscmp(tier, L"no-ready") && wcscmp(tier, L"no-music") && wcscmp(tier, L"no-preload") &&
        resolve(codec, "ov_streams", decoder.links)) {
        audioOwner = GetCurrentThreadId();
        afterOpen = static_cast<const unsigned char *>(sites.initial) + 12;
        verifyMusic = mode == load_lookup::Mode::Verify;
        auditMusic = GetEnvironmentVariableW(L"MML_HF1_STATE", nullptr, 0) ||
                     GetEnvironmentVariableW(L"MML_HF1_TRACE", nullptr, 0);
    }
    const auto workers = host::EngineOggHooks(sites);
    void *replacements[] = {reinterpret_cast<void *>(&clear), reinterpret_cast<void *>(&open),
        reinterpret_cast<void *>(&info), reinterpret_cast<void *>(&read),
        reinterpret_cast<void *>(&seek), reinterpret_cast<void *>(&tell)};
    // Limit the change to LS3D's six own import jumps. The placeholder
    // exports all share a single address, so that address must stay intact.
    std::array<void *, 9> made{};
    size_t count = 0;
    auto add = [&](AudioHook h) {
        if (!h.entry || MH_CreateHook(h.entry, h.replacement, h.original) != MH_OK) return false;
        made[count++] = h.entry;
        return MH_QueueEnableHook(h.entry) == MH_OK;
    };
    bool ok = true;
    for (const auto &w : workers) ok = ok && add(w);
    for (size_t i = 0; i < sites.imports.size(); ++i)
        ok = ok && add({sites.imports[i], replacements[i], nullptr});
    if (ok && MH_ApplyQueued() == MH_OK) {
        enabled = true;
        return true;
    }
    while (count) MH_RemoveHook(made[--count]);
    return false;
}
} // namespace hf1
