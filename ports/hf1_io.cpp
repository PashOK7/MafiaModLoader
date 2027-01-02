// Load-scoped file probes for the fingerprinted Hf1 adapter only.
// Mods retain first refusal in the host's dtaOpen chain. The engine
// still selects loose overrides, archive entries and texture formats.
#include "host.h"
#include "discovery/live.h"
#include "engine_file_probe.h"
#include "hf1.h"
#include "hf1_maps.h"
#include "hf1_pack.h"
#include "hf1_samples.h"
#include "hf1_audio.h"
#include "hf1_catalog.h"
#include "hf1_stream.h"
#include "hf1_mapping.h"
#include "load_report.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <intrin.h>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace host {
std::vector<std::string> Hf1ArchiveNames(const std::string &, const std::atomic_bool &);
}

namespace hf1 {
namespace {
Reader api;
void *const *soundDriver;
pack::Resident resident;
// rw_data serializes access with api.lock. An archive closed by another
// thread can have the same handle value on our next acquisition. Do not
// touch the owner's tables from that thread.
std::atomic<uint64_t> foreignCloses{};
struct Context;
// The worker and owner can use the same validated imports. Each thread
// has its own cursor. The foreground gate covers installation, close
// notifications from the owner and removal.
struct StartupReader {
    std::unique_ptr<Context> reader;
    StartupReader();
    void finish() noexcept;
    ~StartupReader() { finish(); }
};
pack::Mapping *startupMapping = nullptr;
struct Link {
    void **slot = nullptr;
    void *original = nullptr, *replacement = nullptr;
    bool exchange(void *from, void *to) const {
        DWORD protect = 0, old = 0;
        if (!slot || !from || !to || !VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &protect)) return false;
        const auto previous = InterlockedCompareExchangePointer(slot, to, from);
        if (!VirtualProtect(slot, sizeof(void *), protect, &old)) HWARN("Hf1 file reader protection restore failed");
        return previous == from;
    }
    template<class F>
    bool attach(HMODULE module, const char *name, F wrapper, const char *dll = "kernel32.dll") {
        slot = host::FindImportSlot(module, dll, name);
        original = reinterpret_cast<void *>(GetProcAddress(GetModuleHandleA(dll), name));
        replacement = reinterpret_cast<void *>(wrapper);
        if (exchange(original, replacement)) return true;
        slot = nullptr;
        return false;
    }
    ~Link() {
        if (slot && !exchange(replacement, original)) HWARN("Hf1 file reader changed during load, left alone");
    }
};

struct Probe {
    unsigned calls = 0, misses = 0, checked = 0, different = 0;
    double elapsed = 0;
};
struct Entry {
    unsigned size = 0, contiguous = 0, reads = 0;
    uint64_t bytes = 0;
    double ms = 0;
};
struct Locked {
    Locked() { EnterCriticalSection(api.lock); }
    ~Locked() { LeaveCriticalSection(api.lock); }
};
using pack::File;
bool fileAt(uint32_t h, File &out) {
    auto *base = api.handles[0];
    const auto first = reinterpret_cast<uintptr_t>(base);
    const auto last = reinterpret_cast<uintptr_t>(api.handles[1]);
    if (!first || last <= first || !api.stride || h >= (last - first) / api.stride) return false;
    const auto *record = base + h * api.stride;
    auto word = [&](size_t i) { unsigned n; memcpy(&n, record + i, sizeof n); return n; };
    if (word(api.flags)) return false;
    memcpy(&out.archive, record, sizeof out.archive);
    out.length = word(api.length);
    out.offset = word(api.offset);
    out.position = word(api.position);
    return out.archive && out.archive != INVALID_HANDLE_VALUE && out.length && out.position <= out.length;
}
// A single background reader uses its own dtaOpen handles and the game's
// serialized, read-only API. It never keeps a pointer into rw_data's handle
// vector. Yield between chunks to the synchronous reader, including while
// installing or retiring the mapping hooks. Only publish complete files.
struct Preload {
    using Open = uint32_t (*)(const char *, int);
    using Close = bool (*)(uint32_t);
    Open open = nullptr;
    Close close = nullptr;
    std::mutex gate;
    std::atomic_bool foreground{};
    std::atomic_bool entering{};
    void yieldToGame(std::unique_lock<std::mutex> &access) {
        while (auto *wait = foreground.load() ? &foreground : entering.load() ? &entering : nullptr) {
            access.unlock();
            wait->wait(true);
            access.lock();
        }
    }
    HANDLE worker = nullptr;
    std::atomic_bool cancel{}, ready{}, blocksReady{}, coreReady{};
    std::atomic_uint listed{};
    std::atomic_bool finished{};
    unsigned preparedSamples = 0, preparedMusic = 0;
    bool attempted = false;
    bool moreSamples = false;
    bool priority = false;
    bool earlyHud = false;
    bool core = false;
    bool earlySceneFiles = false;
    bool earlyEffects = false;
    std::string root;
    std::shared_ptr<pack::Library> library;
    loading::Samples samples;
    loading::Catalog catalog;
    std::unique_ptr<maps::Catalog> idleMaps;
    unsigned cities = 0, rejected = 0, scenes = 0, unknownScenes = 0;
    void bindAudio() noexcept {
        // Only the owner inspects the LS3DF driver. The worker keeps
        // a separate COM reference, including while a device is reset.
        if (!soundDriver || !*soundDriver) return;
        const auto *p = static_cast<const unsigned char *>(*soundDriver);
        IDirectSound *device;
        uint32_t flags;
        memcpy(&device, p + 0x18, sizeof device);
        memcpy(&flags, p + 0x60, sizeof flags);
        samples.bind(device, (flags & 0x20) != 0);
    }
    uint64_t bytes = 0;
    unsigned files = 0;
    unsigned empty = 0, missing = 0, skipped = 0, incomplete = 0, duplicate = 0;
    static constexpr uint64_t gib = 1ull << 30;
    static bool headroom(uint64_t n, MEMORYSTATUSEX &m) {
        m = {sizeof m};
        return GlobalMemoryStatusEx(&m) && m.ullAvailPhys > 4 * gib + n && m.ullAvailPageFile > 2 * gib + n;
    }
    static bool headroom(uint64_t n) {
        MEMORYSTATUSEX m;
        return headroom(n, m);
    }
    bool room(uint64_t n, bool initial = false) const {
        MEMORYSTATUSEX m{};
        if (!initial && bytes + n > 6 * gib) {
            HLOG("Hf1 RAM: stopped at library limit, keeping the page reader (ready %llu, next %llu bytes)", bytes, n);
            return false;
        }
        if (headroom(n, m)) return true;
        // Only the startup worker reaches this branch, under gate, after
        // dtaOpen returned. No game or mod borrows a mapping pointer.
        if (!initial && startupMapping && startupMapping->retireViews()) {
            const auto before = m.ullAvailPhys;
            const bool ok = headroom(n, m);
            HLOG("Hf1 RAM: released temporary archive views, physical available %llu to %llu bytes", before, m.ullAvailPhys);
            if (ok) return true;
        }
        HLOG("Hf1 RAM: stopped at memory limit, keeping the page reader "
             "(ready %llu, request %llu, physical available %llu, commit available %llu bytes)",
             bytes, n, m.ullAvailPhys, m.ullAvailPageFile);
        return false;
    }
    bool prepare(const std::string &name) {
        File file{};
        std::unique_lock access(gate);
        yieldToGame(access);
        if (cancel.load()) return false;
        const auto h = open(name.c_str(), 1);
        if (h == UINT32_MAX) { ++missing; return true; }
        struct Local {
            Close close;
            uint32_t h;
            void finish() { if (h != UINT32_MAX) close(h); h = UINT32_MAX; }
            ~Local() { finish(); }
        } local{close, h};
        {
            Locked lock;
            if (!fileAt(h, file) || file.position || file.length > (256u << 20)) {
                if (file.archive && file.archive != INVALID_HANDLE_VALUE && !file.length) ++empty;
                else ++skipped;
                return true;
            }
        }
        if (!room(file.length)) return false;
        auto out = std::make_unique_for_overwrite<unsigned char[]>(file.length);
        for (uint32_t i = 0; i < file.length;) {
            if (i) yieldToGame(access);
            if (cancel.load()) return false;
            const auto part = std::min(file.length - i, 128u << 10);
            Locked lock;
            File now{};
            if (!fileAt(h, now) || file.archive != now.archive || file.offset != now.offset ||
                file.length != now.length || now.position != i || api.read(h, out.get() + i, part) != part) {
                ++incomplete;
                return true;
            }
            i += part;
        }
        const auto *data = out.get();
        if (library->add(file, std::move(out), file.length)) {
            ++files;
            bytes += file.length;
            if (soundDriver && name.starts_with("sounds\\") && name.ends_with(".wav")) {
                auto key = name.substr(7);
                maps::upper(key);
                auto it = catalog.effects.find(key);
                samples.add(data, file.length, it == catalog.effects.end() ? 0u : it->second);
            } else {
                // This file is immutable. Do not hold the game behind a
                // table scan. Only the producer sees unpublished vectors.
                local.finish();
                access.unlock();
                if (name.ends_with(".ogg") && name.starts_with("sounds\\music\\") && music::enabledForLoad() &&
                    headroom(2u << 20))
                    music::prepare(data, file.length);
                else if (name.starts_with("maps\\")) {
                    catalog.imageIn(name.substr(5));
                } else if ((name.starts_with("models\\") || name.starts_with("missions\\")) && name.ends_with(".4ds")) {
                    catalog.geometryIn(name, data, file.length);
                } else if (name.ends_with("\\cache.bin")) {
                    if (catalog.blocksIn(data, file.length)) ++cities;
                    else ++rejected;
                } else if (name.ends_with("\\scene2.bin")) {
                    if (catalog.sceneIn(data, file.length)) ++scenes;
                    else ++unknownScenes;
                    // Rank distinct scene users, rather than repeated
                    // mentions of a local effect in a single scene.
                    if (soundDriver) catalog.effectsIn(data, file.length, moreSamples ? 0 : 1, moreSamples ? 3 : 0);
                } else if (name.starts_with("diff\\") && name.ends_with(".chg")) {
                    catalog.changesIn(data, file.length);
                    if (soundDriver && moreSamples) catalog.effectsIn(data, file.length, 0, 1);
                } else if (name.starts_with("tables\\")) {
                    if (name == "tables\\carindex.def") catalog.actorTable(data, file.length, true);
                    if (name == "tables\\playerindex.def") catalog.actorTable(data, file.length, false);
                    if (soundDriver) catalog.effectsIn(data, file.length, moreSamples ? 1 : 16,
                        moreSamples && name == "tables\\vehicles.bin" ? 32 : 0);
                }
            }
        } else ++duplicate;
        return true;
    }
    static DWORD WINAPI run(void *arg) noexcept {
        auto &p = *static_cast<Preload *>(arg);
        struct Done {
            Preload &p;
            ~Done() { p.finished.store(true, std::memory_order_release); }
        } done{p};
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        try {
            const auto start = std::chrono::steady_clock::now();
            auto names = host::Hf1ArchiveNames(p.root, p.cancel);
            // Copy names only. A stale snapshot can suppress speculative
            // work but can never authorize a cached file or model.
            const auto localRoot = maps::absolute(".");
            char rootPath[MAX_PATH]{};
            const DWORD count = GetEnvironmentVariableA("MAFIA_RE_ROOT", rootPath, MAX_PATH);
            const auto dataRoot = count && count < MAX_PATH ? maps::absolute(rootPath) : std::string{};
            auto exclude = [&](const std::string &base) {
                maps::Directory images;
                if (images.prepare(base) && images.unchanged())
                    images.exclusions(p.catalog.looseImages);
            };
            exclude(localRoot);
            if (!dataRoot.empty() && dataRoot != localRoot) exclude(dataRoot);
            StartupReader stream;
            // Inventory block models first. Their material tables select
            // just enough of Maps to start preparing frames in the menu.
            auto rank = [](const std::string &name) {
                if (name.ends_with("\\cache.bin")) return 0;
                if (name.starts_with("models\\")) return 1;
                if (name.starts_with("maps\\")) return 2;
                if (name.ends_with("\\scene2.bin") || name.starts_with("tables\\") ||
                    (name.starts_with("diff\\") && name.ends_with(".chg"))) return 3;
                if (name.ends_with(".4ds")) return 4;
                if (name.ends_with(".ogg") || name.ends_with(".bik")) return 7;
                return name.starts_with("sounds\\") ? 6 : 5;
            };
            std::vector<const std::string *> order[8];
            for (const auto &name : names) order[rank(name)].push_back(&name);
            unsigned stage = 0;
            auto publish = [&](unsigned target) {
                while (stage < target && stage < 3) {
                    if (stage == 2) p.catalog.rankImages();
                    else p.catalog.rankProps(stage == 1);
                    if (stage == 1) p.catalog.rankActors();
                    {
                        std::lock_guard lock(p.gate);
                        p.catalog.stage = ++stage;
                        p.listed.store(stage, std::memory_order_release);
                    }
                    HLOG("Hf1 inventory: stage %u at %u files, %llu bytes, %.3f ms", stage, p.files, p.bytes,
                         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
                }
            };
            auto prepare = [&](const auto &list) {
                for (auto *name : list) {
                    if (p.prepare(*name)) continue;
                    std::lock_guard lock(p.gate);
                    p.listed = false;
                    p.samples.reset();
                    music::reset();
                    p.library.reset();
                    return false;
                }
                return true;
            };
            if (!prepare(order[0])) return 0;
            p.blocksReady.store(true, std::memory_order_release);
            // The city lists are complete. Visit every model they can
            // name before the rest of Models. Publish only its immutable
            // inventory. Missing materials still go through normal I/O.
            auto take = [](auto &list, auto match) {
                auto split = std::stable_partition(list.begin(), list.end(), match);
                std::vector<const std::string *> chosen(list.begin(), split);
                list.erase(list.begin(), split);
                return chosen;
            };
            if (p.priority) {
                if (!prepare(take(order[1], [&](auto *name) { return p.catalog.firstModel(*name); }))) return 0;
                if (p.earlyHud) {
                    if (!prepare(take(order[2], [](auto *name) { return loading::Catalog::hudImage(*name); }))) return 0;
                    p.catalog.firstMap = p.catalog.mapsInLibrary.count("0MAPAR.BMP") != 0;
                }
                publish(1);
            } else if (!prepare(order[1])) return 0;
            // Scene chunks can already supply lighting and use the
            // private reader while the owner assembles block models.
            if (p.earlySceneFiles && !prepare(take(order[3], [](auto *name) { return name->ends_with("\\scene2.bin"); })))
                return 0;
            auto firstEffects = [&] {
                if (!prepare(take(order[6], [&](auto *name) { return p.catalog.firstSound(*name); }))) return false;
                std::unique_lock access(p.gate);
                p.samples.prioritize();
                while (!p.cancel.load() && p.samples.prepareNext()) p.yieldToGame(access);
                return !p.cancel.load();
            };
            auto blockImages = [&] {
                if (!prepare(take(order[2], [&](auto *name) { return p.catalog.firstImage(*name); }))) return false;
                p.catalog.firstImages.clear();
                return true;
            };
            // Scene and table records cover the common sounds. The
            // owner may already be creating models from publication 1.
            if (p.earlyEffects) {
                if (!prepare(order[3]) || !firstEffects()) return 0;
            } else if (!blockImages()) return 0;
            p.catalog.blockModels.clear();
            if (p.priority) {
                if (p.core && !p.earlyEffects && !prepare(order[3])) return 0;
                if (!prepare(order[1])) return 0;
            } else {
                publish(1);
                if (!prepare(order[2])) return 0;
            }
            if (!p.core && !prepare(order[3])) return 0;
            publish(2);
            if (p.core) {
                if (p.earlyEffects ? !blockImages() : !firstEffects()) return 0;
                // Road and pedestrian data are needed before Init.
                if (p.earlySceneFiles && !prepare(take(order[5], [](auto *name) {
                    return name->starts_with("missions\\") && name->ends_with(".bin");
                }))) return 0;
                if (p.cancel.load() || !prepare(order[4]) ||
                    !prepare(take(order[2], [&](auto *name) { return p.catalog.firstImage(*name); }))) return 0;
                p.catalog.firstImages.clear();
                p.coreReady.store(true, std::memory_order_release);
                HLOG("Hf1 inventory: mission resources at %u files, %llu bytes, %.3f ms",
                     p.files, p.bytes, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
                if (!prepare(take(order[5], [](auto *name) { return name->ends_with(".klz"); }))) return 0;
            }
            if ((p.priority && !prepare(order[2])) || (!p.core && !prepare(order[4]))) return 0;
            p.catalog.firstImages.clear();
            if (!p.catalog.looseImages.empty()) {
                HLOG("Hf1 inventory: %u speculative models skipped for %zu loose map names",
                     p.catalog.skippedModels, p.catalog.looseImages.size());
                p.catalog.looseImages.clear();
            }
            publish(3);
            for (unsigned group = 5; group < std::size(order); ++group)
                if (!prepare(order[group])) return 0;
            if (p.cancel.load()) return 0;
            stream.finish();
            {
                std::unique_lock access(p.gate);
                p.samples.prioritize();
                while (!p.cancel.load() && p.samples.prepareNext()) p.yieldToGame(access);
            }
            if (p.cancel.load()) return 0;
            HLOG("Hf1 RAM: %u empty, %u missing, %u unsupported, %u incomplete, %u duplicate or unstamped",
                 p.empty, p.missing, p.skipped, p.incomplete, p.duplicate);
            if (!p.files) {
                HWARN("Hf1 RAM: preload unavailable, no readable archive entries");
                return 0;
            }
            {
                std::lock_guard access(p.gate);
                if (soundDriver) HLOG("Hf1 samples: ready %zu/%u mono, %llu bytes, %u failed, %zu hints",
                                      p.samples.size(), p.samples.parsed, p.samples.bytes, p.samples.failed, p.catalog.effects.size());
                HLOG("Hf1 inventory: %u block lists, %u unsupported, %zu distinct models, %zu eligible of %zu, %zu materials",
                     p.cities, p.rejected, p.catalog.blocks.size(), p.catalog.props.size(), p.catalog.geometry.size(),
                     p.catalog.diffuse.size());
                HLOG("Hf1 inventory: %zu prepared placements in %zu blocks", p.catalog.records, p.catalog.placements.size());
                HLOG("Hf1 inventory: %u scene lists, %u unsupported, %zu objects, %zu eligible models",
                     p.scenes, p.unknownScenes, p.catalog.sceneRequests.size(), p.catalog.scenery.size());
                HLOG("Hf1 inventory: %zu eligible vehicle and pedestrian models", p.catalog.actors.size());
                if (music::enabledForLoad()) HLOG("Hf1 music: %u prepared streams", music::count());
            }
            const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
            p.preparedSamples = static_cast<unsigned>(p.samples.size());
            p.preparedMusic = music::count();
            p.ready.store(true, std::memory_order_release);
            HLOG("Hf1 RAM: ready %u/%zu entries, %llu bytes, %.3f ms", p.files, names.size(), p.bytes, elapsed.count());
            music::refill(p.cancel);
        } catch (...) {
            std::lock_guard lock(p.gate);
            p.ready = false;
            p.listed = false;
            p.samples.reset();
            music::reset();
            p.library.reset();
            HWARN("Hf1 RAM: preload unavailable, keeping the page reader");
        }
        return 0;
    }
    void start(HMODULE rw, const char *tier) {
        if (attempted) return;
        attempted = true;
        const bool streaming = strcmp(tier, "no-streaming") != 0;
        moreSamples = streaming && strcmp(tier, "no-extra-pcm");
        priority = streaming && strcmp(tier, "no-priority");
        earlyHud = priority && strcmp(tier, "no-early-ui");
        core = priority && strcmp(tier, "no-core");
        earlySceneFiles = core && strcmp(tier, "no-world-order");
        earlyEffects = earlySceneFiles && strcmp(tier, "no-early-effects");
        samples.wider(moreSamples);
        wchar_t dir[32768];
        const DWORD n = GetEnvironmentVariableW(L"MAFIA_RE_ROOT", dir, static_cast<DWORD>(std::size(dir)));
        if (!n || n >= std::size(dir)) {
            HWARN("Hf1 RAM: preload unavailable, missing asset root");
            return;
        }
        if (!room(4 * gib, true)) return;
        root = host::Utf8Of(dir) + "\\";
        open = reinterpret_cast<Open>(GetProcAddress(rw, "dtaOpen"));
        close = reinterpret_cast<Close>(GetProcAddress(rw, "dtaClose"));
        if (!open || !close) {
            HWARN("Hf1 RAM: preload unavailable, missing archive exports");
            return;
        }
        library = std::make_shared<pack::Library>();
        worker = CreateThread(nullptr, 0, run, this, 0, nullptr);
        if (!worker) {
            HWARN("Hf1 RAM: preload unavailable, cannot start worker (%lu)", GetLastError());
            library.reset();
        }
    }
    void stop() noexcept {
        cancel = true;
        entering = false;
        entering.notify_one();
        music::wake();
        if (worker) {
            WaitForSingleObject(worker, INFINITE);
            CloseHandle(worker);
            worker = nullptr;
        }
        ready = false;
        finished = false;
        blocksReady = false;
        coreReady = false;
        listed = false;
        samples.reset();
        music::reset();
        idleMaps.reset();
        catalog = {};
        cities = rejected = scenes = unknownScenes = 0;
        library.reset();
        attempted = false;
        cancel = false;
        files = 0;
        empty = missing = skipped = incomplete = duplicate = 0;
        bytes = 0;
    }
} preload;
pack::Stats lastReads{};

// A mutex alone allows the producer to reacquire the gate indefinitely.
// Announce the foreground request before waiting. Keep it announced until
// the cache and every scoped import have been retired.
struct Foreground {
    std::unique_lock<std::mutex> access{preload.gate, std::defer_lock};
    double waitMs = 0;
    explicit Foreground(bool announce) {
        if (!announce) return;
        auto start = std::chrono::steady_clock::now();
        preload.foreground = true;
        try { access.lock(); }
        catch (...) { resume(); throw; }
        waitMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
    static void resume() noexcept {
        preload.foreground = false;
        preload.foreground.notify_one();
    }
    ~Foreground() { if (access.owns_lock()) resume(); }
};

struct Context {
    explicit Context(bool worker = false) : pause(!worker) {}
    Foreground pause;
    const pack::Library *library = nullptr;
    bool preparing = false, idle = false, direct = false, trim = false;
    using Clock = std::chrono::steady_clock;
    const Clock::time_point start = Clock::now();
    maps::Catalog localMaps;
    maps::Catalog *catalog = &localMaps;
    bool verify = false, trace = false;
    Probe attributes, find, opens;
    Link lsFind, lsAttributes, rwAttributes;
    Link lsRead, gameRead;
    Link lsSeek, gameSeek, lsDone, gameDone;
    Link rwRead, rwClose, rwUnlock, rwSeek;
    pack::Mapping mapping;
    bool cacheReads = false;
    bool keepLarge = false;
    unsigned reused = 0, reusedChecks = 0, reusedWrong = 0;
    uint64_t reusedBytes = 0;
    bool nativeSeek = false;
    bool quick = false, auditQuick = false;
    bool early = false;
    bool sceneTried = false, linked = false, auditScene = false;
    loading::SceneCursor scene, model;
    loading::SceneCursor *cursor(uint32_t h) noexcept {
        if (scene.owns(h)) return &scene;
        if (model.owns(h)) return &model;
        return nullptr;
    }
    unsigned sceneReads = 0, sceneSeeks = 0, sceneChecks = 0, sceneErrors = 0, sceneFallbacks = 0;
    uint64_t sceneBytes = 0;
    // The chunk never gives its handle to another thread. Commit before
    // every native fallback or close. In audit mode the original calls
    // have already moved it, so compare without correcting any error.
    void finishScene(loading::SceneCursor &reader, bool fallback) noexcept {
        if (!reader.data) return;
        if (fallback) ++sceneFallbacks;
        const auto h = reader.handle, position = reader.position;
        reader = {};
        const auto original = auditScene ? api.seek(h, 0, FILE_CURRENT) :
                                           api.seek(h, static_cast<int32_t>(position), FILE_BEGIN);
        if (original != position) ++sceneErrors;
    }
    void checkScene(loading::SceneCursor &reader, bool same) noexcept {
        ++sceneChecks;
        if (!same) {
            ++sceneErrors;
            reader = {}; // leave the live reader at its actual position
        }
    }
    unsigned copiedLights = 0, copiedBytes = 0;
    unsigned quickChecks = 0, quickErrors = 0;
    unsigned samples = 0, served = 0, verified = 0, different = 0, hot = 0;
    uint64_t pcm = 0;
    unsigned cursorChecks = 0, cursorErrors = 0;
    bool advance(uint32_t h, uint32_t end) {
        // The archive lock is already held, the flags are zero and the
        // range has passed the same bounds checks as dtaSeek(FILE_BEGIN).
        // Hf1 updates exactly the logical offset and the in-page cursor.
        auto *record = api.handles[0] + api.stride * h;
        const uint32_t inBlock = end & 0x7fff;
        if (nativeSeek) {
            if (api.seek(h, static_cast<int32_t>(end), FILE_BEGIN) != end) return false;
            ++cursorChecks;
            if (memcmp(record + api.position, &end, sizeof end) ||
                memcmp(record + api.inBlock, &inBlock, sizeof inBlock)) ++cursorErrors;
        } else {
            memcpy(record + api.position, &end, sizeof end);
            memcpy(record + api.inBlock, &inBlock, sizeof inBlock);
        }
        return true;
    }
    pack::Cache cache;
    uint64_t generation = foreignCloses.load();
    void checkHandles() noexcept {
        const auto now = foreignCloses.load();
        if (generation == now) return;
        const auto error = GetLastError();
        mapping.forgetHandles();
        cache.forgetHandles();
        independent.forgetHandles();
        generation = now;
        SetLastError(error);
    }
    std::unordered_map<HANDLE, std::unordered_map<unsigned, Entry>> traffic;
    // The full library is immutable. Keep the native critical section,
    // re-read the descriptor and check for cross-thread closes every time.
    // The usual reader handles every miss and every partial library.
    uint32_t readReady(uint32_t h, void *dst, uint32_t n) {
        const auto error = GetLastError();
        {
            Locked lock;
            File f;
            if (generation == foreignCloses.load() && fileAt(h, f) && f.length <= INT32_MAX) {
                if (auto *src = cache.repeat(f, n)) {
                    if (auditQuick) {
                        // Compare against a separately indexed resident span,
                        // then let dtaSeek check both cursor fields.
                        ++quickChecks;
                        if (independent.resident(f, n) != src) ++quickErrors;
                    }
                    if (advance(h, f.position + n)) {
                        switch (n) {
                        case 1: std::memcpy(dst, src, 1); break;
                        case 2: std::memcpy(dst, src, 2); break;
                        case 4: std::memcpy(dst, src, 4); break;
                        case 8: std::memcpy(dst, src, 8); break;
                        case 12: std::memcpy(dst, src, 12); break;
                        case 16: std::memcpy(dst, src, 16); break;
                        default: std::memcpy(dst, src, n); break;
                        }
                        SetLastError(error);
                        return n;
                    }
                    ++quickErrors;
                }
            }
        }
        SetLastError(error);
        return observed(h, dst, n);
    }
    pack::Cache independent;
    uint32_t observed(uint32_t h, void *dst, uint32_t bytes) {
        const auto startRead = trace ? Clock::now() : Clock::time_point{};
        File file{};
        const auto before = GetLastError();
        const unsigned char *answer = nullptr;
        bool reusedEntry = false;
        {
            Locked lock;
            checkHandles();
            if (!fileAt(h, file)) return api.read(h, dst, bytes);
            if (cacheReads && keepLarge && bytes >= pack::Resident::minimum) {
                answer = resident.find(file, bytes);
                if (answer) {
                    reusedEntry = true;
                    ++reused;
                    reusedBytes += bytes;
                }
            }
            if (cacheReads && !answer) answer = cache.find(file, bytes);
            if (answer && !verify) {
                const uint32_t end = file.position + bytes;
                if (end <= INT32_MAX && advance(h, end)) {
                    memcpy(dst, answer, bytes);
                    if (keepLarge && !reusedEntry && bytes >= pack::Resident::minimum) resident.keep(file, dst, bytes);
                    SetLastError(before);
                    return bytes;
                }
            }
        }
        SetLastError(before);
        const uint32_t n = api.read(h, dst, bytes);
        const auto err = GetLastError();
        if (answer && verify) {
            const bool match = n == bytes && !memcmp(answer, dst, bytes);
            if (reusedEntry) {
                ++reusedChecks;
                if (!match) { ++reusedWrong; resident.reset(); }
            } else cache.checked(match);
        }
        if (cacheReads && keepLarge && !reusedEntry && n == bytes && bytes >= pack::Resident::minimum)
            resident.keep(file, dst, bytes);
        if (cacheReads && !verify && n <= bytes) cache.remember(file, dst, n);
        try {
            if (trace && n <= bytes && n <= file.length - file.position) {
                Entry &e = traffic[file.archive][file.offset];
                e.size = file.length;
                e.bytes += n;
                ++e.reads;
                if (file.position <= e.contiguous && file.position + n > e.contiguous)
                    e.contiguous = file.position + n;
                e.ms += std::chrono::duration<double, std::milli>(Clock::now() - startRead).count();
            }
        } catch (...) {}
        SetLastError(err);
        return n;
    }
    void archiveReport() const {
        for (auto &[h, entries] : traffic) {
            unsigned complete = 0, reads = 0;
            uint64_t bytes = 0, unique = 0, partial = 0;
            double ms = 0;
            for (auto &[key, e] : entries) {
                complete += e.contiguous == e.size;
                reads += e.reads;
                bytes += e.bytes;
                unique += e.size;
                if (e.contiguous != e.size) partial += e.size;
                ms += e.ms;
            }
            char path[MAX_PATH]{};
            auto n = GetFinalPathNameByHandleA(h, path, MAX_PATH, 0);
            const char *name = n && n < MAX_PATH ? strrchr(path, '\\') : nullptr;
            HLOG("Hf1 traffic %s: %zu entries (%u complete), %u reads, %llu bytes (%llu unique, %llu partial), %.3f ms",
                 name ? name + 1 : "?", entries.size(), complete, reads, bytes, unique, partial, ms);
        }
    }

    template<typename T, typename F>
    T run(const char *name, Probe &probe, T invalid, F read) noexcept {
        const auto saved = GetLastError();
        const auto t = Clock::now();
        ++probe.calls;
        DWORD error = 0;
        try { error = catalog->missing(name); } catch (...) {}
        const bool compare = error && verify;
        if (error) ++probe.misses;
        T result = invalid;
        DWORD actual = error;
        if (!error || verify) {
            SetLastError(saved);
            result = read();
            actual = GetLastError();
            if (compare) {
                ++probe.checked;
                if (result != invalid || actual != error) ++probe.different;
            }
        }
        probe.elapsed += std::chrono::duration<double, std::milli>(Clock::now() - t).count();
        if (trace && (probe.calls <= 4 || (compare && (result != invalid || actual != error) && probe.different <= 3)))
            HLOG("Hf1 file probe %s: %s predicted %lu actual %lu", &probe == &find ? "find" : &probe == &opens ? "open" : "stat",
                 name ? name : "", error, result == invalid ? actual : 0);
        SetLastError(actual);
        return result;
    }
    void report(const char *label, const Probe &p) const {
        if (p.calls) host::LoadReport(label, p.calls, p.misses, 0, p.misses, p.checked, p.different,
            p.elapsed, std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    }
};
thread_local Context *scope;
HANDLE onOpenRead(LPCSTR path) noexcept {
    auto read = [&] { return CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr); };
    if (!scope) return read();
    return scope->run(path, scope->opens, INVALID_HANDLE_VALUE, read);
}
void WINAPI onUnlock(LPCRITICAL_SECTION lock) {
    if (scope && lock == api.lock) scope->mapping.finish();
    LeaveCriticalSection(lock);
}
DWORD WINAPI onFileSeek(HANDLE f, LONG dist, PLONG high, DWORD whence) {
    if (scope) {
        scope->checkHandles();
        const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
        const bool header = caller > api.openEntry && caller < api.openEnd;
        if (header || (caller > reinterpret_cast<uintptr_t>(api.read) &&
                       caller < reinterpret_cast<uintptr_t>(api.seek)))
            return scope->mapping.seek(f, dist, high, whence, header, scope->verify);
        scope->mapping.finish();
    }
    return SetFilePointer(f, dist, high, whence);
}
BOOL WINAPI onFileRead(HANDLE f, LPVOID out, DWORD n, LPDWORD got, LPOVERLAPPED async) {
    if (scope) {
        if (out && n && got && !async) return scope->mapping.read(f, out, n, got);
        scope->mapping.finish();
    }
    return ReadFile(f, out, n, got, async);
}
BOOL WINAPI onFileClose(HANDLE f) {
    if (scope) {
        const auto error = GetLastError();
        scope->mapping.close(f);
        scope->cache.closed(f);
        scope->independent.closed(f);
        // While the worker is paused, retire just this handle in its
        // mapping too. A loose file need not flush both archive sets.
        if (scope->pause.access.owns_lock() && startupMapping) startupMapping->close(f);
        SetLastError(error);
    } else ++foreignCloses;
    return CloseHandle(f);
}
uint32_t onSceneSeek(uint32_t h, int32_t distance, int method) {
    auto *c = scope;
    if (auto *s = c ? c->cursor(h) : nullptr) {
        if (s->seek(distance, method)) {
            ++c->sceneSeeks;
            if (!c->auditScene) return s->position;
            const auto result = api.seek(h, distance, method);
            c->checkScene(*s, result == s->position);
            return result;
        }
        if (c->trace || c->auditScene)
            HLOG("Hf1 scene seek fallback at %u/%u distance %d method %d", s->position, s->size, distance, method);
        c->finishScene(*s, true);
    }
    return api.seek(h, distance, method);
}
bool onSceneClose(uint32_t h) {
    if (auto *s = scope ? scope->cursor(h) : nullptr) scope->finishScene(*s, false);
    return preload.close(h);
}
uint32_t onRead(uint32_t h, void *out, uint32_t size) {
    if (!scope) return api.read(h, out, size);
    if (auto *s = scope->cursor(h)) {
        if (const auto *p = out ? s->take(size) : nullptr) {
            ++scope->sceneReads;
            scope->sceneBytes += size;
            if (scope->auditScene) {
                const auto n = api.read(h, out, size);
                scope->checkScene(*s, n == size && !std::memcmp(p, out, size));
                return n;
            }
            std::memcpy(out, p, size);
            return size;
        }
        if (!size) {
            // Some scene records have an empty payload. The original
            // reader sees the request, and keeps ownership on any move.
            const auto position = s->position;
            if (!scope->auditScene && api.seek(h, static_cast<int32_t>(position), FILE_BEGIN) != position)
                ++scope->sceneErrors;
            const auto n = api.read(h, out, 0);
            if (n || api.seek(h, 0, FILE_CURRENT) != position) {
                ++scope->sceneFallbacks;
                *s = {};
            }
            return n;
        }
        if (scope->trace || scope->auditScene)
            HLOG("Hf1 scene read fallback at %u/%u request %u dst %u",
                 s->position, s->size, size, unsigned(out != nullptr));
        scope->finishScene(*s, true);
    }
    if (!out || !size) return api.read(h, out, size);
    if (scope->quick) return scope->readReady(h, out, size);
    return scope->observed(h, out, size);
}
HANDLE WINAPI onFind(LPCSTR path, LPWIN32_FIND_DATAA out) {
    auto read = [&] { return FindFirstFileA(path, out); };
    if (!scope || !out) return read();
    return scope->run(path, scope->find, INVALID_HANDLE_VALUE, read);
}
DWORD WINAPI onAttributes(LPCSTR path) {
    auto read = [&] { return GetFileAttributesA(path); };
    if (!scope) return read();
    return scope->run(path, scope->attributes, INVALID_FILE_ATTRIBUTES, read);
}
StartupReader::StartupReader() {
    char tier[32]{};
    if (!api.openEntry || scope || GetEnvironmentVariableA("MML_HF1_LOAD", tier, sizeof tier) >= sizeof tier ||
        !strcmp(tier, "pack") || !strcmp(tier, "native-stream")) return;
    const auto rw = discovery::archive();
    if (!rw) return;
    std::unique_lock access(preload.gate);
    preload.yieldToGame(access);
    if (preload.cancel || startupMapping) return;
    auto c = std::make_unique<Context>(true);
    c->verify = load_lookup::mode() == load_lookup::Mode::Verify;
    if (!c->rwClose.attach(rw, "CloseHandle", onFileClose) ||
        !c->rwUnlock.attach(rw, "LeaveCriticalSection", onUnlock) ||
        !c->rwRead.attach(rw, "ReadFile", onFileRead) ||
        !c->rwSeek.attach(rw, "SetFilePointer", onFileSeek)) return;
    startupMapping = &c->mapping;
    reader = std::move(c);
    scope = reader.get();
}
void StartupReader::finish() noexcept {
    if (!reader) return;
    std::lock_guard access(preload.gate);
    scope = nullptr;
    reader->mapping.finish();
    const auto &m = reader->mapping;
    HLOG("Hf1 startup stream: %u/%u reads, %llu bytes, %u checked, %u mismatches, %u failed",
         m.served, m.requests, m.bytes, m.checked, m.wrong, m.failed);
    startupMapping = nullptr;
    reader.reset();
}
} // namespace

void configureReader(Reader reader) noexcept { api = reader; }
void configureSamples(void *const *driver) noexcept { soundDriver = driver; }
// The first script update can start music through the ordinary game
// reader. Yield between chunks even after the save reader has returned.
// The update does not own the gate. A nested change reader can still
// take it and run with its own scope and native file cursors.
void entryTick(bool active) noexcept {
    if (active) {
        if (preload.worker && !preload.ready.load()) preload.entering = true;
    } else if (preload.entering.exchange(false)) preload.entering.notify_one();
}
// Resolve identity and length together under the native reader lock.
// The alias keeps immutable bytes alive through the final consumer.
static std::shared_ptr<const unsigned char> residentFile(unsigned handle, uint32_t &length) noexcept {
    if (!preload.ready.load(std::memory_order_acquire)) return {};
    try {
        pack::Cache cache;
        cache.start({}, nullptr, false, preload.library.get());
        Locked guard;
        File f{};
        if (fileAt(handle, f) && !f.position)
            if (const auto *data = cache.resident(f, f.length)) {
                length = f.length;
                return {preload.library, data};
            }
    } catch (...) {}
    return {};
}
std::shared_ptr<const unsigned char> music::resident(unsigned handle) noexcept {
    uint32_t length;
    return residentFile(handle, length);
}
void loadingInventory(MmlLoadingState &s) noexcept {
    s.read_bytes = lastReads.bytes;
    s.reads = lastReads.reads;
    s.ram_reads = lastReads.ram;
    s.catalog_stage = preload.listed.load(std::memory_order_acquire);
    s.ram_ready = preload.ready.load(std::memory_order_acquire);
    s.preparing = !s.ram_ready && preload.worker && !preload.finished.load(std::memory_order_acquire);
    if (!s.ram_ready) return;
    s.ram_files = preload.files;
    s.ram_bytes = preload.bytes;
    s.samples = preload.preparedSamples;
    s.music = preload.preparedMusic;
    s.cities = preload.cities;
    s.scenes = preload.scenes;
}

int loadingRead(const char *name, uint32_t offset, void *dst, uint32_t count, uint32_t *length) noexcept {
    if (scope || !preload.ready.load(std::memory_order_acquire) || !preload.open || !preload.close) return 0;
    // Resolve through the live namespace. A loose file or changed archive
    // cannot satisfy a resident lookup. Never fall back to reading the body.
    const auto h = preload.open(name, 1);
    if (h == UINT32_MAX) return 0;
    struct Close { uint32_t h; ~Close() { preload.close(h); } } close{h};
    uint32_t size = 0;
    auto bytes = residentFile(h, size);
    if (!bytes || offset > size || count > size - offset) return 0;
    if (count) std::memcpy(dst, bytes.get() + offset, count);
    *length = size;
    return 1;
}

void sceneReader(uint32_t handle, bool model) noexcept {
    auto *c = scope;
    if (!c) return;
    if (handle == UINT32_MAX) { c->finishScene(c->scene, true); return; }
    if (c->cursor(handle) || (model ? c->model.data : c->scene.data) || !c->cacheReads || !c->library || !preload.close ||
        c->library != preload.library.get() || c->nativeSeek || !(c->quick || c->early)) return;
    const unsigned char *data;
    File f{};
    {
        Locked guard;
        c->checkHandles();
        if (!fileAt(handle, f) || f.position || f.length > (128u << 20) ||
            !(data = c->cache.resident(f, f.length))) return;
    }
    // Link requires the exact original import. Partial installation
    // always forwards to the originals, including on all other threads.
    if (!c->sceneTried) {
        c->sceneTried = true;
        const auto game = GetModuleHandleW(nullptr), ls = discovery::scene();
        c->linked = ls && c->gameSeek.attach(game, "dtaSeek", onSceneSeek, discovery::live.archive.c_str()) &&
            c->gameDone.attach(game, "dtaClose", onSceneClose, discovery::live.archive.c_str()) &&
            c->lsSeek.attach(ls, "dtaSeek", onSceneSeek, discovery::live.archive.c_str()) &&
            c->lsDone.attach(ls, "dtaClose", onSceneClose, discovery::live.archive.c_str());
    }
    if (!c->linked) return;
    if (model) c->model.bindModel(handle, data, f.length);
    else c->scene.bind(handle, data, f.length);
}
bool preparedLight(uint32_t handle, uint32_t end, loading::LightData *out) noexcept {
    if (!scope || !scope->cacheReads || scope->verify || !out) return false;
    const auto &s = scope->scene;
    if (s.owns(handle)) {
        if (end > s.size || end <= s.position) return false;
        *out = {{preload.library, s.data + s.position}, end - s.position};
        return true;
    }
    Locked guard;
    scope->checkHandles();
    File f{};
    if (!fileAt(handle, f) || end > f.length || end <= f.position || end > INT32_MAX) return false;
    const uint32_t bytes = end - f.position;
    if (scope->library && preload.library.get() == scope->library) {
        if (const auto *p = scope->cache.resident(f, bytes)) {
            *out = {{preload.library, p}, bytes};
            return true;
        }
    }
    // The disk plan is local to this reader. Copy a complete, already
    // ready span before returning to the chunk parser. A late or partial
    // page leaves both the handle and the normal light reader untouched.
    if (!scope->early || bytes > (64u << 20) - scope->copiedBytes) return false;
    if (!out->snapshot(scope->cache.find(f, bytes), bytes)) return false;
    scope->copiedBytes += bytes;
    ++scope->copiedLights;
    return true;
}
const char *sceneModel(uint32_t handle, uint32_t end) noexcept {
    if (!scope || !scope->library || !scope->cacheReads || preload.listed.load(std::memory_order_acquire) < 2)
        return nullptr;
    const auto &s = scope->scene;
    const unsigned char *cursor;
    if (s.owns(handle)) {
        if (end > s.size || end <= s.position) return nullptr;
        cursor = s.data + s.position;
    } else {
        Locked guard;
        scope->checkHandles();
        File f{};
        if (!fileAt(handle, f) || end > f.length || end <= f.position) return nullptr;
        cursor = scope->cache.resident(f, end - f.position);
    }
    if (!cursor) return nullptr;
    const auto &objects = preload.catalog.sceneRequests;
    const auto it = objects.find(cursor);
    return it != objects.end() && it->second.end == end ? it->second.file.c_str() : nullptr;
}
const loading::Placements *preparedBlock(uint32_t handle, uint32_t end, bool advance) noexcept {
    if (!scope || !scope->library || !scope->cacheReads ||
        (!preload.listed.load(std::memory_order_acquire) &&
         !(scope->early && preload.blocksReady.load(std::memory_order_acquire)))) return nullptr;
    Locked guard;
    scope->checkHandles();
    File f{};
    if (!fileAt(handle, f) || end > f.length || end <= f.position || end > INT32_MAX) return nullptr;
    const auto *cursor = scope->cache.resident(f, end - f.position);
    if (!cursor) return nullptr;
    const auto &blocks = preload.catalog.placements;
    const auto found = blocks.find(cursor);
    if (found == blocks.end() || found->second.end != end) return nullptr;
    if (advance && (scope->verify || api.seek(handle, static_cast<int32_t>(end), FILE_BEGIN) != end)) return nullptr;
    return &found->second;
}
void *readySample(void *device, const void *descriptor, uint32_t handle, bool *spatial) noexcept {
    auto *c = scope;
    if (!c || !c->library || !descriptor || c->different || !device) return nullptr;
    const auto &desc = *static_cast<const DSBUFFERDESC *>(descriptor);
    if (!(desc.dwFlags & DSBCAPS_CTRL3D)) return nullptr;
    ++c->samples;
    File file{};
    const unsigned char *pcm;
    {
        Locked guard;
        c->checkHandles();
        if (!fileAt(handle, file)) return nullptr;
        pcm = c->cache.resident(file, desc.dwBufferBytes);
    }
    if (!pcm) return nullptr;
    bool different = false, hot = false;
    auto *buffer = preload.samples.get(static_cast<IDirectSound *>(device), desc, pcm, c->verify, different, hot, *spatial);
    if (different) ++c->different;
    if (!buffer) return nullptr;
    c->hot += hot;
    if (c->verify) { ++c->verified; return nullptr; }
    // Keep the cursor at the native end of the data chunk. No native
    // handle, archive or device is selected by the preloader.
    {
        Locked guard;
        File current{};
        if (fileAt(handle, current) && current.archive == file.archive && current.offset == file.offset &&
            current.length == file.length && current.position == file.position &&
            file.position + desc.dwBufferBytes <= INT32_MAX && c->advance(handle, file.position + desc.dwBufferBytes)) {
            ++c->served;
            c->pcm += desc.dwBufferBytes;
            return buffer;
        }
    }
    buffer->Release();
    return nullptr;
}
void drainArchives() noexcept {
    preload.stop();
    pack::Cache::drain();
}

const void *textureSource(pack::Archives *record) noexcept {
    if (!scope || !scope->cacheReads || !host::EngineFilesReady()) return nullptr;
    try {
        std::vector<std::pair<std::string, std::string>> files;
        host::FilesNames(&files);
        if (!files.empty()) return nullptr;
        if (record && !scope->cache.collect(*record)) return nullptr;
        return host::RenderDevice(8);
    } catch (...) { return nullptr; }
}

void closeArchives() noexcept { resident.reset(); }
void readChanges(const char *name) noexcept {
    if (!scope || !scope->cacheReads || !name || !*name) return;
    try {
        // A separate read plan, never the active world's collision data.
        // The key is hashed and is not interpreted as a filesystem path.
        const auto key = std::string(":changes:") + name;
        scope->keepLarge = false;
        scope->cache.start(host::Wide(host::MmlDir() + "cache-hf1"), key.c_str(), scope->verify, scope->library,
                           scope->preparing && !scope->direct, scope->trim);
    } catch (...) { HWARN("Hf1 change cache unavailable, using native reads"); }
}
void loadArchives(const char *mission) noexcept {
    closeArchives();
    try {
        if (scope && scope->cacheReads)
            scope->cache.start(host::Wide(host::MmlDir() + "cache-hf1"), mission, scope->verify, scope->library,
                               scope->preparing && !scope->direct, scope->trim);
    } catch (...) { HWARN("Hf1 archive cache unavailable, using native reads"); }
}

static void readerScope(bool begin, load_lookup::Mode mode, bool idle = false) noexcept {
    if (!begin) {
        std::unique_ptr<Context> c(scope);
        if (host::engineOpenRead == onOpenRead) host::engineOpenRead = nullptr;
        scope = nullptr;
        if (c) {
            c->finishScene(c->scene, true);
            c->finishScene(c->model, true);
            c->mapping.finish();
            if (c->idle) return;
            if (c->cacheReads) {
                if (c->samples) HLOG("Hf1 samples: %u/%u sources, %u ready, %llu bytes, %u checked, %u mismatches",
                                     c->served, c->samples, c->hot, c->pcm, c->verified, c->different);
                auto s = c->cache.finish();
                if (c->sceneReads) {
                    s.served += c->sceneReads;
                    s.ram += c->sceneReads;
                    s.reads += c->sceneReads;
                    s.bytes += c->sceneBytes;
                    if (c->trace || c->auditScene || c->sceneErrors || GetEnvironmentVariableW(L"MML_HF1_STATE", nullptr, 0))
                        HLOG("Hf1 scene cursor: %u reads, %u seeks, %llu bytes, %u checked, %u mismatches, %u fallbacks",
                             c->sceneReads, c->sceneSeeks, c->sceneBytes, c->sceneChecks, c->sceneErrors, c->sceneFallbacks);
                }
                lastReads = s;
                if (c->copiedLights && (c->trace || GetEnvironmentVariableW(L"MML_HF1_STATE", nullptr, 0)))
                    HLOG("Hf1 RAM: %u early lights, %u bytes", c->copiedLights, c->copiedBytes);
                if (s.repeated && (c->trace || c->auditQuick || c->quickErrors ||
                    GetEnvironmentVariableW(L"MML_HF1_STATE", nullptr, 0)))
                    HLOG("Hf1 RAM: %u repeated, %u checked, %u mismatches", s.repeated, c->quickChecks, c->quickErrors);
                if (c->preparing)
                    HLOG("Hf1 RAM: warming %u hits in %u requests, %u files ready, %.3f ms handoff",
                         s.ram, s.reads, preload.files, c->pause.waitMs);
                else if (c->library)
                    HLOG("Hf1 RAM: %u/%u reads, %llu bytes, %u checked, %u mismatches",
                         s.ram, s.reads, s.bytes, s.checked, s.wrong);
                if (c->keepLarge && (resident.size() || c->reused))
                    HLOG("Hf1 retained entries: %u held, %u reads, %llu bytes, %u checked, %u mismatches",
                         resident.size(), c->reused, c->reusedBytes, c->reusedChecks, c->reusedWrong);
                if (c->cursorChecks)
                    HLOG("Hf1 archive cursor: %u checked, %u mismatches", c->cursorChecks, c->cursorErrors);
                if (c->direct) HLOG("Hf1 RAM: early direct %u/%u reads", s.ram, s.reads);
                if (s.residentPages) HLOG("Hf1 RAM: %u pages resident, %u scheduled", s.residentPages, s.chunks);
                if (!c->library || (c->preparing && !c->direct)) HLOG("Hf1 archive cache: %u/%u reads, %llu bytes, %u checked, %u mismatches, %u late, %llu available, %u blocks, %u workers, %u failed, %.3f ms workers, %llu shared, %llu captured, %u plan, %u unplanned",
                    s.served, s.reads, s.bytes, s.checked, s.wrong, s.notReady, s.available,
                    s.chunks, s.workers, s.failed, s.elapsedMs, s.shared, s.captured, s.pages, s.unplanned);
            }
            if (c->trace) c->archiveReport();
            const auto &m = c->mapping;
            if (m.requests)
                HLOG("Hf1 mapped files: %u/%u reads, %llu bytes, %u checked, %u mismatches, %u failed, %u cursor updates",
                    m.served, m.requests, m.bytes, m.checked, m.wrong, m.failed, m.commits);
            c->report("texture_find", c->find);
            c->report("texture_stat", c->attributes);
            c->report("loose_open", c->opens);
        }
        return;
    }
    if (!idle) lastReads = {};
    if (!host::EngineFilesReady() || mode == load_lookup::Mode::Native || scope) return;
    try {
        auto c = std::make_unique<Context>();
        c->trace = GetEnvironmentVariableW(L"MML_HF1_TRACE", nullptr, 0) > 0;
        c->verify = mode == load_lookup::Mode::Verify;
        // The owner reuses watched directory listings across small
        // speculative batches. Each negative probe still checks its
        // watch. Real loads take private snapshots as before.
        if (idle) {
            if (!preload.idleMaps) {
                auto watched = std::make_unique<maps::Catalog>();
                watched->prepare();
                preload.idleMaps = std::move(watched);
            }
            c->catalog = preload.idleMaps.get();
        } else c->localMaps.prepare();
        auto ls = discovery::scene(), rw = discovery::archive();
        if (!ls || !rw || !c->lsFind.attach(ls, "FindFirstFileA", onFind) ||
            !c->lsAttributes.attach(ls, "GetFileAttributesA", onAttributes) ||
            !c->rwAttributes.attach(rw, "GetFileAttributesA", onAttributes)) {
            HWARN("Hf1 file reader unavailable, using native probes");
            return;
        }
        char tier[32]{};
        const DWORD length = GetEnvironmentVariableA("MML_HF1_LOAD", tier, sizeof tier);
        c->nativeSeek = length < sizeof tier && !strcmp(tier, "seek");
        c->auditScene = length < sizeof tier && !strcmp(tier, "check-scene-cursor");
        const bool mapped = api.openEntry && length < sizeof tier && strcmp(tier, "files") && strcmp(tier, "pack");
        c->cacheReads = api.read && length < sizeof tier && strcmp(tier, "files") && strcmp(tier, "mapped");
        c->keepLarge = c->cacheReads && strcmp(tier, "no-resident");
        // Both readers cache information by file handle. Even with
        // mapping disabled, observe close before accepting cache hits.
        if (!startupMapping && (mapped || c->cacheReads) && !c->rwClose.attach(rw, "CloseHandle", onFileClose)) {
            HWARN("Hf1 archive close observer unavailable, using native reads");
            c->cacheReads = false;
        } else if (!startupMapping && mapped && (!c->rwUnlock.attach(rw, "LeaveCriticalSection", onUnlock) ||
                       !c->rwRead.attach(rw, "ReadFile", onFileRead) ||
                       !c->rwSeek.attach(rw, "SetFilePointer", onFileSeek)))
            HWARN("Hf1 file mappings unavailable, using native reads");
        if ((c->trace || c->cacheReads) && api.read &&
            (!c->lsRead.attach(ls, "dtaRead", onRead, discovery::live.archive.c_str()) ||
             !c->gameRead.attach(GetModuleHandleW(nullptr), "dtaRead", onRead, discovery::live.archive.c_str()))) {
            c->cacheReads = false;
            HWARN("Hf1 archive cache unavailable");
        }
        if (c->cacheReads && strcmp(tier, "no-preload")) {
            preload.start(rw, tier);
            c->early = !idle && !c->verify && !c->nativeSeek && !preload.ready.load(std::memory_order_acquire) &&
                       strcmp(tier, "no-streaming") && strcmp(tier, "no-early-data");
            if (preload.library) preload.bindAudio();
            if (preload.library && preload.files) {
                c->library = preload.library.get();
                c->preparing = !preload.ready.load(std::memory_order_acquire);
                // A full disk plan starts six readers even if most of
                // its pages are already resident. After the mission
                // pass, leave any remaining misses to native dtaRead.
                c->direct = c->early && c->preparing && preload.coreReady.load(std::memory_order_acquire) &&
                            strcmp(tier, "no-early-direct");
                c->trim = c->early && c->preparing && !c->direct && strcmp(tier, "no-page-trim");
                if (!c->preparing || c->direct) c->keepLarge = false;
                c->quick = (!c->preparing || c->direct) && !c->verify && !c->nativeSeek && !idle &&
                           strcmp(tier, "no-streaming") && strcmp(tier, "no-repeat");
                if (c->quick && !strcmp(tier, "check-repeat")) {
                    c->independent.start({}, nullptr, false, c->library);
                    c->nativeSeek = c->auditQuick = true;
                }
            }
        }
        scope = c.release();
        if (!host::engineOpenRead && length < sizeof tier && strcmp(tier, "native-open"))
            host::engineOpenRead = onOpenRead;
    } catch (...) { HWARN("Hf1 file index unavailable, using native probes"); }
}
void loadIo(bool begin, load_lookup::Mode mode) noexcept { readerScope(begin, mode); }
// Short, silent reader scopes for the owner thread between frames. A
// partially populated library is enough. Never capture a new disk plan
// or retire a live scene's large-file cache for speculative work.
const loading::Catalog *propReader(unsigned stage) noexcept {
    if (!stage) {
        if (scope && scope->idle) loadIo(false, load_lookup::Mode::Fast);
        return nullptr;
    }
    if (scope || preload.listed.load(std::memory_order_acquire) < stage) return nullptr;
    readerScope(true, load_lookup::Mode::Fast, true);
    if (!scope) return nullptr;
    scope->idle = true;
    scope->trace = scope->keepLarge = false;
    if (scope->library) {
        try {
            scope->cache.start({}, nullptr, false, scope->library);
            return &preload.catalog;
        } catch (...) {}
    }
    loadIo(false, load_lookup::Mode::Fast);
    return nullptr;
}
} // namespace hf1
