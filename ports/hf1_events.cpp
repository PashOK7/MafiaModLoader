#include "hf1.h"
#include "hf1_window.h"
#include "hf1_sources.h"
#include "hf1_pacing.h"
#include "hf1_time.h"
#include "hf1_inventory.h"
#include "hf1_game_record.h"
#include "mml/engine_use.h"
#include "mml/engine_road.h"
#include "mml/engine_transport.h"
#include "mml/engine_animals.h"
#include "mml/engine_bullets.h"
#include "hf1_restore.h"
#include "hf1_voice.h"
#include "hf1_load.h"
#include "hf1_stream.h"
#include "hf1_walk.h"
#include "hf1_faces.h"
#include "hf1_scene_names.h"
#include "hf1_buffers.h"
#include "hf1_stock.h"
#include "hf1_textures.h"
#include "hf1_pixels.h"
#include "hf1_props.h"
#include "mml/engine_surface.h"
#include "mml/engine_recovery.h"
#include <windows.h>
#include "hf1_hooks.h"
#include <intrin.h>
#include <atomic>
#include <cstring>
#include <cstdio>
#include <memory>
#include <unordered_map>
#include <vector>

// The audio branch, inlined lens case and final culling plane copy are
// inside LS3DF functions. Resume at the original comparison in each case.
extern "C" {
void Hf1BulletGate(), Hf1TerminalGate(), Hf1PartGate();
void (*Hf1BulletOriginal)(), (*Hf1TerminalOriginal)(), (*Hf1PartOriginal)();
void *Hf1BulletReturn, *Hf1PartReturn;
void Hf1SupportGate();
void (*Hf1SupportOriginal)();
void *Hf1SupportPass;
void Hf1CacheScan();
void Hf1VerifyHit();
void Hf1VerifyMiss();
void (*Hf1ScanOriginal)(), (*Hf1CacheHit)(), (*Hf1CacheMiss)();
void Hf1SourceScan(), Hf1SourceVerifyHit(), Hf1SourceVerifyMiss();
void (*Hf1SourceOriginal)(), (*Hf1SourceHit)(), (*Hf1SourceMiss)();
void Hf1TextureScan();
void Hf1TextureVerifyHit();
void Hf1TextureVerifyMiss();
void (*Hf1TextureOriginal)(), (*Hf1TextureHit)(), (*Hf1TextureMiss)();
void Hf1FirstWaypoint();
void Hf1SecondWaypoint();
void Hf1CrouchAim();
void Hf1NormalAim();
void (*Hf1FirstOriginal)(), (*Hf1SecondOriginal)(), (*Hf1CrouchOriginal)(), (*Hf1NormalOriginal)();
void *Hf1FirstPoint, *Hf1SecondPoint, *Hf1CrouchResult, *Hf1NormalResult;
unsigned Hf1DirectPoints;
void Hf1SampleGate();
void (*Hf1SampleOriginal)();
void *Hf1SampleFinish;
void Hf1PropGate();
void (*Hf1PropOriginal)();
void *Hf1PropCreated;
void Hf1ActorGate();
void (*Hf1ActorOriginal)();
const void *Hf1ActorCalls[6];
int Hf1TrafficLocal;
const void *Hf1ChangeAfter;
void Hf1SceneGate();
void (*Hf1SceneOriginal)();
void *Hf1SceneCreated;
void Hf1PlacementGate(), Hf1PlacementCompare();
void (*Hf1PlacementOriginal)(), (*Hf1PlacementCommit)();
void Hf1DuplicateGate();
void (*Hf1DuplicateOriginal)();
void *Hf1AfterDuplicate;
void Hf1PresentGate();
void (*Hf1PresentOriginal)();
void *Hf1TestFrame;
unsigned char Hf1ShowFrame;
void Hf1LightGate();
void (*Hf1LightOriginal)();
void *Hf1AfterLight;
void Hf1VertexGate();
void (*Hf1VertexOriginal)();
void *Hf1VertexFirst, *Hf1VertexNew;
void Hf1IndexGate();
void (*Hf1IndexOriginal)();
void *Hf1IndexFirst, *Hf1IndexNew;
void Hf1AddSoundGate(), Hf1RemoveSoundGate(), Hf1PopSoundGate();
void (*Hf1AddSoundOriginal)(), (*Hf1RemoveSoundOriginal)(), (*Hf1PopSoundOriginal)();
void *Hf1AddMiss, *Hf1AddFound, *Hf1RemoveMiss, *Hf1RemoveFound, *Hf1PopMiss, *Hf1PopLast, *Hf1PopMiddle;
unsigned Hf1SectorActive;
void Hf1OmniGate();
void (*Hf1OmniOriginal)();
void Hf1SkidGate();
void (*Hf1SkidOriginal)();
void *Hf1SkidDone;
void Hf1TemplateGate();
void (*Hf1TemplateOriginal)();
void *Hf1TemplateStore;
void Hf1ViewAudio();
void Hf1ViewLens();
void Hf1ViewCull();
void (*Hf1OriginalCull)();
void *Hf1CullFlags, *Hf1CullNormals, *Hf1CullDistances, *Hf1ShadowPlanes;
void (*Hf1OriginalAudio)();
void (*Hf1OriginalLens)();
void *Hf1AfterAudio, *Hf1NextVisual;
const unsigned char *Hf1InCallback;
unsigned Hf1Auxiliary, Hf1AudioMain, Hf1AudioSkipped;
}

namespace hf1 {
// AISEG-V1.1-JIPO serializes two 56-byte records. Their in-memory
// pointers widen and acquire alignment padding in the 64-bit engine.
// A saved pointer is never a reference to an object in this process.
uint32_t readSegmentSpecial(ReadFn read, uint32_t handle, void *out, bool actor) {
    unsigned char disk[0x38];
    auto *dest = static_cast<unsigned char *>(out);
    std::memset(dest, 0, 0x40);
    const auto got = read(handle, disk, sizeof disk);
    if (got != sizeof disk) return got;
    if (actor) {
        std::memcpy(dest, disk, 0x2c); // position and name, then null actor at +30
        std::memcpy(dest + 0x38, disk + 0x30, 8); // radius and trailing field
    } else {
        std::memcpy(dest, disk, 0x30); // both claim time and owner start clear
    }
    return 0x40;
}

namespace {
// Hf1 writes the path index into the turn field, overwriting GetPathNode's
// result. Correct only its three stack displacements. The caller has already
// matched Game.exe, LS3DF and each surrounding instruction sequence.
bool pathStores(const Sites &sites, bool enable) {
    auto &p = sites.pathNodeStores;
    if (!p[0] && !p[1] && !p[2]) return true; // fixture without this optional group
    const auto lo = reinterpret_cast<uintptr_t>(p[0]);
    const auto mid = reinterpret_cast<uintptr_t>(p[1]);
    const auto hi = reinterpret_cast<uintptr_t>(p[2]);
    MEMORY_BASIC_INFORMATION region{};
    if (!lo || mid < lo + 3 || hi < mid + 3 || hi - lo > 0x1000 ||
        !VirtualQuery(p[0], &region, sizeof region) || region.State != MEM_COMMIT ||
        hi + 3 > reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize ||
        (region.Protect != PAGE_EXECUTE_READ && region.Protect != PAGE_EXECUTE_READWRITE)) return false;
    const unsigned char oldDisp = enable ? 0xa0 : 0x9c;
    for (auto *dest : p)
        if (dest[0] != 0x89 || dest[1] != 0x4d || dest[2] != oldDisp) return false;
    const auto length = hi - lo + 3;
    DWORD protection, unused;
    if (!VirtualProtect(p[0], length, PAGE_EXECUTE_READWRITE, &protection)) return false;
    for (auto *dest : p) dest[2] = enable ? 0x9c : 0xa0;
    if (!FlushInstructionCache(GetCurrentProcess(), p[0], length) ||
        !VirtualProtect(p[0], length, protection, &unused)) {
        for (auto *dest : p) dest[2] = oldDisp;
        FlushInstructionCache(GetCurrentProcess(), p[0], length);
        VirtualProtect(p[0], length, protection, &unused);
        return false;
    }
    return true;
}

using OpenFn = int (*)(void *, const char *, bool, unsigned, bool);
using CloseFn = void (*)(void *);
using TickFn = void (*)(void *, int);
using MenuFn = unsigned (*)(void *, bool, bool);
OpenFn openMission;
CloseFn closeMission;
TickFn tickMission;
MenuFn executeMenu;
using DrawAllFn = void (*)(void *);
DrawAllFn drawAll;
using TextFn = const char *(*)(void *, unsigned);
TextFn getText, getTextOrNull;
using RenderFn = int (*)(void *, void *);
using CallbackFn = unsigned (*)(unsigned, unsigned, unsigned);
RenderFn render;
using LodFn = int (*)(void *, float *);
LodFn selectLod;
struct SavedLod {
    void *visual;
    int level;
    unsigned changed;
};
std::vector<SavedLod> savedLods;
bool collectingSources;
CallbackFn callback;
using FogProcessFn = void (*)(unsigned char *, float *, unsigned, unsigned, void *, int);
FogProcessFn fogProcess;
using SectorFn = void *(*)(void *, const void *, void *);
SectorFn getSector;
using KeyboardFn = int (*)(void *);
using ControlsFn = void (*)(void *, bool);
KeyboardFn keyboardUpdate;
KeyboardFn mouseUpdate;
ControlsFn controlsUpdate;
using HitFn = bool (*)(void *, int, const float *, const float *, const float *, float, void *, unsigned, void *);
using HumanCtor = void *(*)(void *);
using ActorDtor = void (*)(void *);
using DeletingDtor = void *(*)(void *, unsigned);
// The two 12-byte vectors are by value in NewShoot. On MS x64 the caller
// passes addresses of private copies, which the shotgun path overwrites.
struct Vec { float v[3]; };
using ShootFn = bool (*)(void *, void *, Vec, Vec, float, int, void *, int);
using ExplosionFn = void (*)(void *, void *, const float *, float, float, bool, bool, bool, int);
using CarExplosionFn = bool (*)(void *, unsigned);
ShootFn shoot;
ExplosionFn explosion;
CarExplosionFn carExplosion;
HitFn hit;
void (*pedHit)(void *, int, const float *, unsigned, void *, float);
void (*humanMove)(void *, unsigned);
void (*humanJump)(void *);
HumanCtor humanCtor;
ActorDtor actorDtor;
DeletingDtor deleteActor;
struct Pass { void *scene; int world; bool sent; unsigned geometry = 0; };
Pass *outer;
unsigned renderDepth;
Sites sites{};
Sink sink{};
WindowClose exitWindow;

// Some Open calls never submit a frame. Check each way out of the
// native operation, including failure and restore without a new scene.
void resumeClose() noexcept {
    if (exitWindow.resume() && sink.loadTrace) sink.loadTrace("window close resumed after scene work");
}
struct CloseCheckpoint {
    ~CloseCheckpoint() { resumeClose(); }
};
std::atomic<DWORD> owner{};
void *tracking;
bool menuScene, paused;

// Measure across Close, Open, save replay, the first tick and the
// successful device submission. The engine can also reload in place.
loading::SceneNames startupNames;
// Capture the request before save callbacks. In-flight work keeps its
// semantics through a mod reload. Refill budgets can change between batches.
MmlLoadingPolicy activePolicy = host::loading::defaults;
MmlLoadingState loadStats{};
struct Transition {
    using Clock = std::chrono::steady_clock;
    Clock::time_point start{};
    const char *entry = nullptr;
    unsigned requested = 0, painted = 0, before = 0;
    unsigned waits = 0, clears = 0, timers = 0, savedMs = 0, reduced = 0;
    void *lastHidden = nullptr;
    unsigned firstSaved = 0;
    unsigned copied = 0, named = 0, inherited = 0, nameErrors = 0;
    void *awaitingName = nullptr;
    bool tick = false, rendered = false, audit = false, reuse = false;
    void releaseNames() {
        if (!reuse) return;
        reuse = false;
        startupNames.report(sink.loadReport);
        startupNames.reset();
    }
    void begin(const char *kind) {
        const auto requestedAt = Clock::now();
        releaseNames();
        *this = {};
        entry = kind;
        activePolicy = host::loading::service.policy;
        loadStats = {};
        start = requestedAt;
        reuse = sites.lookup.startup.reuseNames;
        if (reuse) startupNames.reset();
        if (!sink.loadTrace || (!GetEnvironmentVariableW(L"MML_HF1_STATE", nullptr, 0) &&
            !GetEnvironmentVariableW(L"MML_HF1_TRACE", nullptr, 0))) return;
        audit = true;
    }
} transition;

// Separate lifetimes: the first successful submission ends Transition,
// while the ordinary loop still decrements skip_frames and fills blocks.
struct Entry {
    using Clock = Transition::Clock;
    Clock::time_point start{}, first{}, last{}, control{};
    loading::BlockStream blocks;
    loading::LockedCountdown locked;
    const char *path = nullptr;
    unsigned ticks = 0, input = 0, frames = 0, atControl = 0;
    unsigned geometry = 0;
    double gap = 0, worst = 0, maxScan = 0;
    bool active = false, audit = false, ready = false, reported = false;
    void reset() {
        Hf1ShowFrame = 0;
        *this = {};
    }
    void begin() {
        reset();
        if (!transition.entry || !sites.lookup.startup.entry.complete() || menuScene ||
            *sites.lookup.capture) return;
        start = transition.start;
        blocks.nearRadius = activePolicy.near_m;
        blocks.growth = activePolicy.step_m;
        blocks.slice = std::chrono::microseconds(activePolicy.block_us);
        audit = transition.audit;
        active = true;
    }
    static double ms(Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    }
    void submit(Clock::time_point now) {
        if (!ready) return;
        ready = false;
        if (!frames) {
            first = now;
            loadStats.first_tick = ticks;
            loadStats.first_ms = ms(start, now);
        }
        if (frames == 1) gap = ms(last, now);
        if (frames && frames < 12) worst = (std::max)(worst, ms(last, now));
        last = now;
        ++frames;
        if (path && !loadStats.controlled_frame_ms) loadStats.controlled_frame_ms = ms(start, now);
        if (!audit) return;
        char line[208];
        if (!reported && path) {
            std::snprintf(line, sizeof line, "input %s %.3f ms tick %u frame %.3f ms controlled %.3f ms submissions %u",
                          path, ms(start, control), atControl, ms(start, first), ms(start, now), frames);
            sink.loadTrace(line);
            reported = true;
        }
        if (frames == 1 || frames == 12) {
            std::snprintf(line, sizeof line, "entry frames %u ticks %u input %u second %.3f ms worst %.3f ms blocks %u pending %u geometry %u locked %u saved %u combined %u",
                          frames, ticks, input, gap, worst, blocks.initial, blocks.running, geometry,
                          locked.calls, locked.saved, locked.coalesced);
            sink.loadTrace(line);
        }
    }
} entry;
loading::LightQueue lighting;

// Only script lookups and vehicle placement during the engine's initial
// countdown. The frame edit and release hooks stay in effect between
// ticks, including when a presented frame precedes the last startup tick.
struct StartupTick;
StartupTick *startupTick;
struct StartupTick {
    loading::SceneNames local;
    loading::SceneNames &frames = transition.reuse ? startupNames : local;
    bool trace = sink.loadTrace && GetEnvironmentVariableW(L"MML_HF1_TRACE", nullptr, 0);
    bool foreground = sink.entryTick && entry.active && !entry.frames;
    StartupTick() {
        startupTick = this;
        if (foreground) sink.entryTick(true);
    }
    ~StartupTick() {
        if (foreground) sink.entryTick(false);
        startupTick = nullptr;
        local.report(sink.loadReport);
    }
};

struct Load;
Load *loadingNow;
// The checked routine only describes, locks and unlocks an IDirect3DSurface8.
// Its source is the current mip's tightly packed ARGB, not an archive entry.
using WritePixels = bool (*)(const loading::Texture *, const unsigned char *, void *, unsigned, unsigned, unsigned);
WritePixels writePixels;
struct PixelStats {
    uint64_t converted = 0, reused = 0;
    unsigned maps = 0, hits = 0, checks = 0, wrong = 0;
    double ms = 0;
};
PixelStats pixelStats;
pixels::Cache pixelCache;
pixels::Rows pixelRows;
pixels::Team *pixelTeam();
bool auditPixels, nativePixels;
void reportPixels() {
    auto &s = pixelStats;
    if (s.maps && sink.loadTrace) {
        char msg[256];
        std::snprintf(msg, sizeof msg,
            "dither %u surfaces, %.2f MP converted, %u hits %.2f MP, %zu MiB held, %u checked, %u mismatches, %.3f ms",
            s.maps, s.converted / 1e6, s.hits, s.reused / 1e6, pixelCache.size() >> 20, s.checks, s.wrong, s.ms);
        sink.loadTrace(msg);
    }
    s = {};
}
size_t pixelBudget() {
    MEMORYSTATUSEX m{sizeof m};
    if (!GlobalMemoryStatusEx(&m)) return 0;
    return pixels::budget(m.ullTotalPhys, (std::min)(m.ullAvailPhys, m.ullAvailPageFile), pixelCache.size());
}
bool onWritePixels(const loading::Texture *t, const unsigned char *src, void *surface,
                   unsigned w, unsigned h, unsigned mode) {
    auto native = [&] { return writePixels(t, src, surface, w, h, mode); };
    if (owner != GetCurrentThreadId() || !loadingNow || nativePixels || mode || !t || !src || !surface ||
        !(t->actual & 0x80) || (activePolicy.disabled & MML_LOAD_MODELS) || size_t(w)*h < 4096) return native();
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    struct Desc { unsigned format, type, usage, pool, size, samples, width, height; } d{};
    struct Rect { int pitch; unsigned char *bits; } rect{};
    const auto vt = *static_cast<void ***>(surface);
    auto describe = reinterpret_cast<HRESULT (*)(void *, Desc *)>(vt[8]);
    auto lock = reinterpret_cast<HRESULT (*)(void *, Rect *, const RECT *, DWORD)>(vt[9]);
    auto unlock = reinterpret_cast<HRESULT (*)(void *)>(vt[10]);
    if (FAILED(describe(surface, &d)) || d.width != w || d.height != h) return native();
    pixels::Shape shape{w, h, d.format, _mm_getcsr() & 0xffc0u};
    if (!shape.supported()) return native();
    const auto n = shape.count();
    auto &s = pixelStats;
    std::vector<unsigned char> check;
    const unsigned char *cached = nullptr;
    unsigned char *output = nullptr;
    try {
        pixelRows.resize(pixels::workspace(w, pixels::large(shape)));
        if (auditPixels) {
            check.resize(n*2);
            output = check.data();
        } else if (n >= 16384) {
            const auto budget = pixelBudget();
            pixelCache.trim(budget);
            cached = pixelCache.find(shape, src);
            if (!cached) output = pixelCache.reserve(shape, src, budget);
        }
    } catch (...) {
        pixelCache.trim(0);
        return native();
    }
    if (output) pixels::convert(shape, src, output, w*2, pixelRows, pixelTeam());
    bool result = true;
    if (auditPixels) result = native();
    if (FAILED(lock(surface, &rect, nullptr, auditPixels ? 0x10u : 0))) return auditPixels ? result : native();
    if (!rect.bits || rect.pitch < int(w*2)) {
        unlock(surface);
        return auditPixels ? result : native();
    }
    if (auditPixels) {
        ++s.checks;
        for (unsigned y = 0; y < h; ++y)
            if (std::memcmp(rect.bits + size_t(y)*rect.pitch, output + size_t(y)*w*2, w*2)) {
                ++s.wrong;
                break;
            }
    } else if (const auto *data = cached ? cached : output) {
        for (unsigned y = 0; y < h; ++y)
            std::memcpy(rect.bits + size_t(y)*rect.pitch, data + size_t(y)*w*2, w*2);
    } else pixels::convert(shape, src, rect.bits, rect.pitch, pixelRows);
    unlock(surface);
    ++s.maps;
    if (cached) { ++s.hits; s.reused += n; }
    else s.converted += n;
    s.ms += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    return result;
}
std::unique_ptr<loading::TextureScene> sceneTextures;
std::atomic<bool> textureChange{};
loading::Props props;
loading::Stock stock;
loading::ModelOpen modelOpen;
int (*driverClose)(void *);
void (*graphClose)(void *);
struct Load {
    pixels::Team team;
    using Clock = std::chrono::steady_clock;
    Clock::time_point start = Clock::now();
    Clock::duration searchTime{};
    Load *previous = loadingNow;
    load_lookup::Mode mode = load_lookup::mode();
    loading::SceneNames local;
    loading::SceneNames &frames = !previous && transition.reuse ? startupNames : local;
    loading::Children children;
    loading::VertexIndex vertices;
    loading::IndexSearch indices;
    loading::ModelIndex modelIndex;
    loading::ModelTemplate cacheTemplate;
    loading::TextureIndex textureIndex;
    loading::TextureTransfer transfer;
    bool collecting = false;
    bool eligibleDevice() const {
        const auto &s = sites.lookup;
        return s.textureMethods && s.textureLock && s.afterCreateClose && s.textures.complete() &&
            sites.graph && *sites.graph && s.textureTable && s.capture && !*s.capture && sink.textureSource;
    }
    void takeTextures() noexcept {
        if (collecting) return;
        auto old = std::move(sceneTextures);
        if (previous || !restoring || !eligibleDevice()) return;
        try {
            auto next = std::make_unique<loading::TextureScene>();
            const auto *device = sink.textureSource(nullptr);
            auto *graph = *sites.graph;
            if (!next->begin(graph, device)) {
                if (trace) sink.loadTrace(device ? "texture source untracked" : "texture source unavailable");
                return;
            }
            const auto &s = sites.lookup;
            const auto &list = *static_cast<const loading::Textures *>(s.textureTable);
            // Transfers from small caches did not consistently recover
            // the cost of checking and retiring the extra references.
            if (!textureChange.exchange(false) && list.count >= 1024 && old &&
                old->matches(graph, device) && old->archives.current()) {
                transfer.take(graph, s.graphMethods, s.textureMethods, list, textureIndex, *old, *next);
                if (!old->stable() || !next->stable()) transfer.release();
            }
            sceneTextures = std::move(next);
            collecting = true;
        } catch (...) {
            collecting = false;
            transfer.release();
        }
    }
    void dropTextures() noexcept {
        if (!collecting) return;
        collecting = false;
        const auto total = transfer.size();
        const auto kept = transfer.release();
        try {
            if (!sceneTextures || textureChange || !eligibleDevice() || !sceneTextures->matches(*sites.graph,
                sink.textureSource(&sceneTextures->archives))) sceneTextures.reset();
        } catch (...) { sceneTextures.reset(); }
        if (sink.loadTrace && (trace || transition.audit)) {
            char msg[100];
            std::snprintf(msg, sizeof msg, "texture handover %zu retained %u valid %d", total, kept, int(bool(sceneTextures)));
            sink.loadTrace(msg);
        }
    }
    Clock::duration close{}, open{}, blocks{}, collision{}, init{};
    unsigned textureMisses = 0, preparedImages = 0;
    const char *forecast = nullptr;
    const char *actorForecast = nullptr;
    char actorName[128]{};
    unsigned actorRequests = 0, actorOffers = 0, actorUses = 0, checkedActors = 0, wrongActors = 0;
    void *issuedActor = nullptr;
    unsigned objectRequests = 0, projected = 0, offered = 0, consumed = 0, checkedNames = 0, wrongNames = 0;
    void *issuedObject = nullptr;
    const loading::Placements *comparison = nullptr;
    unsigned placementRows = 0, placementGroups = 0, applied = 0, compared = 0, wrongRows = 0;
    struct Series {
        unsigned calls = 0, served = 0, checked = 0, wrong = 0;
        Clock::duration work{};
        void report(const char *id, Clock::time_point begin) const {
            if (calls && sink.loadReport) sink.loadReport(id, calls, served, 0, 0, checked, wrong,
                std::chrono::duration<double, std::milli>(work).count(),
                std::chrono::duration<double, std::milli>(Clock::now() - begin).count());
        }
    } models, siblings, textures, sources;
    Clock::time_point sourceBegin{};
    Clock::duration sourceOriginal{};
    intptr_t predictedSource = loading::delegate;
    Clock::time_point textureBegin{};
    Clock::duration textureOriginal{};
    intptr_t predictedTexture = loading::delegate;
    VoiceBatch duplicates;
    const char *sampleName = nullptr;
    struct Voices {
        std::unordered_map<const void *, unsigned> sources;
        unsigned calls = 0, repeats = 0, frequent = 0, failed = 0;
        Clock::duration work{}, slowest{};
        Clock::time_point first{}, last{};
    } voices;
    intptr_t predicted = loading::delegate;
    static constexpr size_t slots = sizeof(MmlEngineProgress::garage) / sizeof(unsigned);
    void *created[slots]{};
    size_t createdCount = 0;
    RestoreCars savedCars;
    bool restoring = false;
    bool initializing = false, changeReader = false;
    bool awaitsPlacement(void *car) const {
        const auto &s = sites.saves;
        if (!s.manager || !s.garageStride) return false;
        for (size_t j = 0; j < createdCount; ++j) {
            if (created[j] != car) continue;
            auto *base = static_cast<char *>(s.manager) + s.garage + sites.lookup.settle.garageActor;
            for (size_t i = 0; i < slots; ++i)
                if (*reinterpret_cast<void **>(base + i * s.garageStride) == car) return true;
        }
        return false;
    }
    unsigned scans = 0, served = 0, missed = 0, checked = 0, mismatches = 0;
    unsigned requestedProps = 0, readyProps = 0, suppliedProps = 0;
    unsigned wheels = 0, skippedMarks = 0, checkedMarks = 0, badMarks = 0;
    unsigned gridCars = 0, gridRest = 0, gridSteps = 0;
    unsigned requests = 0, issued = 0, measured = 0, invalid = 0;
    struct Histogram {
        unsigned count[2049]{}, requests = 0;
        size_t bytes = 0;
        void record(size_t n) {
            ++requests;
            bytes += n;
            if (n < std::size(count)) ++count[n];
        }
        void report(unsigned module) {
            if (!requests) return;
            char msg[250];
            std::snprintf(msg, sizeof msg, "new %u total %u bytes %zu", module, requests, bytes);
            sink.loadTrace(msg);
            size_t pos = 0;
            for (size_t i = 1; i < std::size(count); ++i) {
                if (count[i] < 128) continue;
                if (!pos) pos = std::snprintf(msg, sizeof msg, "sizes %u", module);
                pos += std::snprintf(msg + pos, sizeof msg - pos, " %zu=%u", i, count[i]);
                if (pos > 220) { sink.loadTrace(msg); pos = 0; }
            }
            if (pos) sink.loadTrace(msg);
        }
    };
    std::unique_ptr<Histogram[]> allocations;
    std::unique_ptr<loading::CommandNames> instructions;
    Clock::duration modelTime{};
    unsigned modelLoads = 0;
    unsigned sectorScans = 0, sectorChecks = 0, sectorErrors = 0;
    unsigned walks = 0, comparedWalks = 0, wrongWalks = 0;
    uint64_t comparedFrames = 0;
    uint64_t sectorItems = 0;
    bool trace = GetEnvironmentVariableW(L"MML_HF1_TRACE", nullptr, 0) && sink.loadTrace;
    Load() {
        if (sites.lookup.startup.entry.entityDecode && !(activePolicy.disabled & MML_LOAD_COMMANDS))
            instructions.reset(new (std::nothrow) loading::CommandNames);
        if (trace && sites.lookup.startup.entry.gameNew) allocations.reset(new (std::nothrow) Histogram[2]);
        if (startupTick && &startupTick->frames != &frames) startupTick->frames.invalidate();
        if (previous) {
            previous->frames.invalidate();
            previous->children.invalidate();
            previous->modelIndex.reset();
            previous->textureIndex.reset();
        }
        else if (sink.io) {
            sink.io(true, mode);
            if (textureChange && props.available()) props.stop(&sink, "foreign texture change");
            else props.check(sites, sink);
        }
        loadingNow = this;
        Hf1SectorActive = 1;
    }
    ~Load() {
        Hf1SectorActive = previous != nullptr;
        loadingNow = previous;
        if (!previous) props.clearIssue();
        if (!previous) {
            reportPixels();
            if (!changeReader) pixelCache.nextLoad();
        }
        dropTextures();
        if (!previous && sink.io) sink.io(false, mode);
        if (!previous && !changeReader && transition.entry) {
            loadStats.models_used += readyProps + consumed;
            loadStats.actors_used += actorUses;
            loadStats.textures_used += preparedImages;
            loadStats.allocations_used += issued;
            loadStats.placements_used += placementRows;
            loadStats.templates_used += cacheTemplate.served;
            loadStats.commands_used += instructions ? instructions->hits : 0;
            loadStats.marks_saved += skippedMarks;
        }
        if (cacheTemplate.offered && sink.loadTrace && (trace || transition.audit || cacheTemplate.mismatch)) {
            const auto &t = cacheTemplate;
            char msg[128];
            std::snprintf(msg, sizeof msg, "model templates %u/%u checked %u mismatches %u",
                          t.served, t.offered, t.checked, t.mismatch);
            sink.loadTrace(msg);
        }
        if (instructions && instructions->calls && sink.loadTrace && (trace || transition.audit || instructions->wrong)) {
            char msg[128];
            std::snprintf(msg, sizeof msg, "opcodes %u/%u checked %u mismatches %u",
                          instructions->hits, instructions->calls, instructions->checked, instructions->wrong);
            sink.loadTrace(msg);
        }
        if (requests && sink.loadTrace && (trace || transition.audit || invalid)) {
            char msg[152];
            std::snprintf(msg, sizeof msg, "storage %u/%u checked %u invalid %u left %u",
                          issued, requests, measured, invalid, stock.stocked);
            sink.loadTrace(msg);
        }
        if (savedCars.claimed && sink.loadTrace && (trace || transition.audit || savedCars.claimed != savedCars.confirmed)) {
            char msg[100];
            std::snprintf(msg, sizeof msg, "vehicle placeholders %u matched %u", savedCars.claimed, savedCars.confirmed);
            sink.loadTrace(msg);
        }
        if (gridCars && sink.loadTrace && (trace || transition.audit)) {
            char msg[100];
            std::snprintf(msg, sizeof msg, "grid vehicles %u rested %u steps %u", gridCars, gridRest, gridSteps);
            sink.loadTrace(msg);
        }
        if (wheels && sink.loadTrace && (trace || transition.audit || badMarks)) {
            char msg[144];
            std::snprintf(msg, sizeof msg, "tyre marks %u wheels %u deferred %u checked %u failed",
                          wheels, skippedMarks, checkedMarks, badMarks);
            sink.loadTrace(msg);
        }
        if (walks && sink.loadTrace && (trace || transition.audit || comparedWalks || wrongWalks)) {
            char msg[132];
            std::snprintf(msg, sizeof msg, "frame walks %u checked %u matches %llu mismatches %u",
                          walks, comparedWalks, comparedFrames, wrongWalks);
            sink.loadTrace(msg);
        }
        if (sectorScans && sink.loadTrace && (trace || transition.audit || sectorChecks || sectorErrors)) {
            char msg[128];
            std::snprintf(msg, sizeof msg, "sector sounds %u lists %llu items checked %u mismatches %u",
                          sectorScans, sectorItems, sectorChecks, sectorErrors);
            sink.loadTrace(msg);
        }
        if (vertices.requests && sink.loadTrace && (trace || transition.audit || vertices.wrong)) {
            char msg[168];
            std::snprintf(msg, sizeof msg, "vertex candidates %u/%u rebuilds %u largest %u checked %u mismatches %u",
                          vertices.hits, vertices.requests, vertices.rebuilds, vertices.longest,
                          vertices.checked, vertices.wrong);
            sink.loadTrace(msg);
        }
        if (indices.requests && sink.loadTrace && (trace || transition.audit || indices.wrong)) {
            char msg[168];
            std::snprintf(msg, sizeof msg, "index candidates %u/%u rebuilds %u largest %u checked %u mismatches %u",
                          indices.hits, indices.requests, indices.rebuilds, indices.longest,
                          indices.checked, indices.wrong);
            sink.loadTrace(msg);
        }
        if (actorRequests && sink.loadTrace) {
            char msg[168];
            std::snprintf(msg, sizeof msg, "actor models %u/%u consumed of %u offered, %u checked, %u mismatches",
                          actorUses, actorRequests, actorOffers, checkedActors, wrongActors + (actorForecast != nullptr));
            sink.loadTrace(msg);
        }
        if (objectRequests && sink.loadTrace) {
            char msg[168];
            std::snprintf(msg, sizeof msg, "%s %u/%u consumed of %u offered, %u identified, %u checked, %u mismatches",
                          changeReader ? "change models" : "scenery", consumed, objectRequests, offered,
                          projected, checkedNames, wrongNames + (forecast != nullptr));
            sink.loadTrace(msg);
        }
        if (placementGroups && sink.loadTrace) {
            char msg[152];
            std::snprintf(msg, sizeof msg, "placements %u/%u blocks, %u rows, %u compared, %u mismatches",
                          applied, placementGroups, placementRows, compared, wrongRows);
            sink.loadTrace(msg);
        }
        if (preparedImages && sink.loadTrace && (trace || transition.audit)) {
            char msg[100];
            std::snprintf(msg, sizeof msg, "material hits %u", preparedImages);
            sink.loadTrace(msg);
        }
        if (requestedProps && sink.loadTrace) {
            char msg[100];
            std::snprintf(msg, sizeof msg, "props %u/%u consumed of %u offered", readyProps, requestedProps, suppliedProps);
            sink.loadTrace(msg);
        }
        if (trace) {
            const auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
            char msg[256];
            std::snprintf(msg, sizeof msg, "phases %.3f close %.3f open %.3f including blocks %.3f collision %.3f init %.3f ms textures %u misses %u",
                ms(Clock::now() - start), ms(close), ms(open), ms(blocks), ms(collision), ms(init),
                textures.calls, textureMisses);
            sink.loadTrace(msg);
            if (allocations) for (unsigned i = 0; i < 2; ++i) allocations[i].report(i);
            std::snprintf(msg, sizeof msg, "native models %u time %.3f ms", modelLoads, ms(modelTime));
            sink.loadTrace(msg);
        }
        local.report(sink.loadReport);
        models.report("model", start);
        sources.report("source", start);
        if (sources.checked && sink.loadTrace) {
            char msg[128];
            std::snprintf(msg, sizeof msg, "source reference %u original scans %.3f ms",
                sources.checked, std::chrono::duration<double, std::milli>(sourceOriginal).count());
            sink.loadTrace(msg);
        }
        textures.report("texture", start);
        if (textures.checked && sink.loadTrace) {
            char msg[128];
            std::snprintf(msg, sizeof msg, "texture reference %u original scans %.3f ms",
                textures.checked, std::chrono::duration<double, std::milli>(textureOriginal).count());
            sink.loadTrace(msg);
        }
        siblings.report("children", start);
        if (trace && voices.calls) {
            const auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
            const auto &v = voices;
            char msg[256];
            std::snprintf(msg, sizeof msg, "voices %u sources %zu repeated %u after second %u failed %u total %.3f ms max %.3f first %.3f last %.3f",
                v.calls, v.sources.size(), v.repeats, v.frequent, v.failed, ms(v.work), ms(v.slowest),
                ms(v.first - start), ms(v.last - start));
            sink.loadTrace(msg);
        }
        if (scans && sink.loadReport)
            sink.loadReport("resource", scans, served, 0, missed, checked, mismatches,
                std::chrono::duration<double, std::milli>(searchTime).count(),
                std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    }
};

pixels::Team *pixelTeam() { return &loadingNow->team; }

using Allocate = void *(*)(size_t);
Allocate allocateObject[2];
using BinNames = loading::BinNames;
thread_local BinNames *dictionary;
int (*openBin)(void *, const char *, unsigned);
int (*collectFrame)(void *, const void *);
BinNames::Result *(*frameSlot)(const void *, BinNames::Result *, const void *const *);

int onOpenBin(void *mission, const char *path, unsigned flags) {
    const auto &s = sites.lookup.startup.entry.scene;
    struct Restore {
        BinNames *prior = dictionary;
        ~Restore() { dictionary = prior; }
    } restore;
    dictionary = nullptr;
    if (owner != GetCurrentThreadId() || !loadingNow || *sites.lookup.capture || _ReturnAddress() != s.caller)
        return openBin(mission, path, flags);
    std::unique_ptr<BinNames> names(new (std::nothrow) BinNames);
    dictionary = names.get();
    int result = openBin(mission, path, flags);
    if (s.afterHeader && sink.sceneReader) sink.sceneReader(UINT32_MAX, false);
    dictionary = nullptr;
    if (names && sink.loadTrace && (names->wrong || names->checked || loadingNow->trace || transition.audit)) {
        char line[160];
        std::snprintf(line, sizeof line, "scene names %u probes %u distinct %u frames checked %u mismatches %u sealed %u",
                      names->calls, names->used, names->enumerated, names->checked, names->wrong, unsigned(names->sealed));
        sink.loadTrace(line);
    }
    return result;
}

int onCollectFrame(void *frame, const void *table) {
    auto *d = dictionary;
    if (d && frame) {
        ++d->enumerated;
        const char *name = nullptr;
        std::memcpy(&name, static_cast<const char *>(frame) + 0x110, sizeof name);
        if (sites.lookup.startup.entry.scene.verify) {
            d->checking = name ? name : "";
            const auto code = collectFrame(frame, table);
            d->checking = nullptr;
            if (code || (!d->sealed && (!d->last || d->last->original->frame != frame))) ++d->wrong;
            return code;
        }
        if (auto *n = d->slot(table, name).node) {
            n->frame = frame;
            return 0;
        }
    }
    return collectFrame(frame, table);
}
BinNames::Result *onFrameSlot(const void *table, BinNames::Result *out, const void *const *header) {
    auto *d = dictionary;
    if (d && out && header) {
        auto *key = BinNames::text(*header);
        if (d->checking && std::strcmp(d->checking, key)) ++d->wrong;
        auto found = d->slot(table, key);
        if (found.node) {
            if (!sites.lookup.startup.entry.scene.verify) {
                out->node = found.node;
                out->inserted = found.inserted;
                return out;
            }
            auto *result = frameSlot(table, out, header);
            d->compare(found, result->node, &result->inserted);
            return result;
        }
    }
    return frameSlot(table, out, header);
}
extern "C" BinNames::Node *Hf1SceneOmni(const void *table, const void *header, BinNames::Node *native) noexcept {
    if (auto *d = dictionary) {
        auto found = d->slot(table, BinNames::text(header));
        if (found.node) {
            if (!sites.lookup.startup.entry.scene.verify) return found.node;
            d->compare(found, native, nullptr);
        }
    }
    return native;
}

loading::FaceVisits::Grant grantFaces;
void onGrant(void *level) {
    const auto &s = sites.lookup.startup.entry;
    if (owner != GetCurrentThreadId() || !loadingNow || !level || *sites.lookup.capture ||
        _ReturnAddress() != s.afterGrant) return grantFaces(level);
    auto start = Load::Clock::now();
    loading::FaceVisits visits;
    bool compact = false;
    try {
        compact = s.compactFaces && !(activePolicy.disabled & MML_LOAD_FACES) && visits.collect(level);
        if (compact && s.checkFaces) visits.check(level, grantFaces);
        else if (compact) visits.compact(grantFaces);
    } catch (const std::bad_alloc &) {
        // All scratch allocations precede the first native write.
        compact = false;
    }
    if (!compact) grantFaces(level);
    if (sink.loadTrace && (transition.audit || loadingNow->trace || visits.checked)) {
        auto ms = std::chrono::duration<double, std::milli>(Load::Clock::now() - start).count();
        char text[164];
        std::snprintf(text, sizeof text, "triangle visits %zu unique %zu faces %u compared %u mismatches %u %.3f ms",
                      visits.references, visits.unique, visits.source.count, visits.checked, visits.mismatches, ms);
        sink.loadTrace(text);
    }
}

using FrameWalk = loading::FrameWalk;
FrameWalk::Enum enumerateFrames;
int onEnumerate(void *root, FrameWalk::Callback cb, void *data, unsigned flags, const char *name) {
    if (owner != GetCurrentThreadId() || !loadingNow || !root || !cb || *sites.lookup.capture)
        return enumerateFrames(root, cb, data, flags, name);
    auto &l = *loadingNow;
    const auto &s = sites.lookup.startup.entry.traversal;
    const auto descend = reinterpret_cast<FrameWalk::Enum>(s.node);
    ++l.walks;
    if (!s.verify) return FrameWalk::run(root, cb, data, flags, name, s.removed, descend);

    // Compare the entire match order with a non-mutating visitor.
    // The real callback, including cancellations, runs just once.
    struct Order {
        std::vector<void *> items;
        size_t used = 0;
        bool bad = false;
        static int append(void *p, void *ctx) {
            auto &o = *static_cast<Order *>(ctx);
            try { o.items.push_back(p); } catch (...) { o.bad = true; return 2; }
            return 0;
        }
        static int check(void *p, void *ctx) {
            auto &o = *static_cast<Order *>(ctx);
            if (o.used >= o.items.size() || o.items[o.used] != p) o.bad = true;
            ++o.used;
            return 0;
        }
    } sequence;
    auto *before = *s.removed;
    int a = enumerateFrames(root, Order::append, &sequence, flags, name);
    int b = FrameWalk::run(root, Order::check, &sequence, flags, name, s.removed, descend);
    *s.removed = before;
    l.comparedFrames += sequence.used;
    ++l.comparedWalks;
    l.wrongWalks += a != b || sequence.bad || sequence.used != sequence.items.size();
    return enumerateFrames(root, cb, data, flags, name);
}

extern "C" void *const *Hf1SectorProbe(void *const *items, unsigned count, void *sound) noexcept {
    auto *slot = loading::sectorSlot(items, count, sound);
    if (owner == GetCurrentThreadId() && loadingNow) {
        auto &l = *loadingNow;
        ++l.sectorScans;
        l.sectorItems += count;
        if (sites.lookup.startup.entry.sectors.verify) {
            ++l.sectorChecks;
            void *const *expected = nullptr;
            for (unsigned i = 0; i < count; ++i)
                if (items[i] == sound) { expected = items + i; break; }
            if (slot != expected) ++l.sectorErrors;
            return expected;
        }
    }
    return slot;
}

bool sameHeap(const Sites::Lookup::Startup::Entry &e) {
    // Both imports must still resolve to the original CRT. Do not
    // supply storage to an interposed allocator or hook the shared CRT.
    auto thunk = [](void *p) -> void * {
        const auto *code = static_cast<const unsigned char *>(p);
        if (!code || code[0] != 0xff || code[1] != 0x25) return nullptr;
        int32_t offset;
        void *target;
        std::memcpy(&offset, code + 2, 4);
        std::memcpy(&target, code + 6 + offset, sizeof target);
        return target;
    };
    auto crt = GetModuleHandleW(L"ucrtbase.dll");
    if (!crt || !e.gameNew || !e.engineNew) return false;
    auto *alloc = reinterpret_cast<void *>(GetProcAddress(crt, "malloc"));
    auto *release = reinterpret_cast<void *>(GetProcAddress(crt, "free"));
    auto *measure = reinterpret_cast<void *>(GetProcAddress(crt, "_msize"));
    if (!alloc || !release || (e.checkStock && !measure) ||
        alloc != thunk(e.gameMalloc) || alloc != thunk(e.engineMalloc) ||
        release != thunk(e.gameFree) || release != thunk(e.engineFree)) return false;
    stock.release = reinterpret_cast<loading::Stock::Free>(release);
    stock.measure = e.checkStock ? reinterpret_cast<loading::Stock::Measure>(measure) : nullptr;
    return true;
}
void prepareStock(bool menu) noexcept {
    if (!stock.release || stock.stopped || stock.ready()) return;
    MEMORYSTATUSEX m{sizeof m};
    constexpr auto bytes = loading::Stock::total(true) + 32 * loading::Stock::total(false);
    if (!GlobalMemoryStatusEx(&m) || m.ullAvailPhys <= (4ull << 30) + bytes ||
        m.ullAvailPageFile <= (2ull << 30) + bytes) {
        stock.stopped = true;
        return;
    }
    // Use spare menu time before model preparation begins. The normal
    // combined menu budget is unchanged once both have work to do.
    const bool spare = menuScene && sites.lookup.startup.entry.earlyStock && !props.available();
    const auto &p = host::loading::service.policy;
    if (p.disabled & MML_LOAD_STOCK) return;
    stock.prepare(allocateObject[0], std::chrono::microseconds(spare ? p.stock_start_us :
                                                             menu ? p.stock_menu_us : p.stock_play_us));
    if (stock.ready() && sink.loadTrace) {
        char line[128];
        std::snprintf(line, sizeof line, "storage ready %u in %u batches %.3f ms",
                      stock.stocked, stock.batches, std::chrono::duration<double, std::milli>(stock.work).count());
        sink.loadTrace(line);
        stock.work = {};
        stock.batches = 0;
    }
}
template<unsigned Module>
void *onAllocate(size_t n) {
    if (owner == GetCurrentThreadId() && loadingNow && !*sites.lookup.capture) {
        const auto &e = sites.lookup.startup.entry;
        if (_ReturnAddress() == static_cast<unsigned char *>(Module ? e.engineNew : e.gameNew) + 14) {
            auto &l = *loadingNow;
            if (l.allocations) l.allocations[Module].record(n);
            ++l.requests;
            if (auto *p = stock.take(n)) {
                if (stock.measure) {
                    ++l.measured;
                    if (stock.measure(p) != n || reinterpret_cast<uintptr_t>(p) % 16) {
                        ++l.invalid;
                        stock.release(p);
                        return allocateObject[Module](n);
                    }
                }
                ++l.issued;
                return p;
            }
        }
    }
    return allocateObject[Module](n);
}

std::atomic<uint64_t> indexGeneration{};
void (*destroyIndexBuffer)(void *);
void onDestroyIndexBuffer(void *buffer) {
    ++indexGeneration;
    destroyIndexBuffer(buffer);
}
extern "C" loading::IndexNode *Hf1PickIndexBuffer(const loading::IndexManager *manager,
                                                 unsigned usage, unsigned count) noexcept {
    if (owner != GetCurrentThreadId() || !loadingNow || *sites.lookup.capture) return nullptr;
    return loadingNow->indices.first(manager, 0, usage, count, indexGeneration.load(),
                                     sites.lookup.startup.entry.indices.verify);
}

std::atomic<uint64_t> vertexGeneration{};
void (*destroyBuffer)(void *);
void onDestroyBuffer(void *buffer) {
    ++vertexGeneration;
    destroyBuffer(buffer);
}
extern "C" loading::VertexNode *Hf1PickVertexBuffer(const loading::VertexManager *manager,
                                                   unsigned fvf, unsigned usage, unsigned count) noexcept {
    if (owner != GetCurrentThreadId() || !loadingNow || *sites.lookup.capture) return nullptr;
    return loadingNow->vertices.first(manager, fvf, usage, count, vertexGeneration.load(),
                                      sites.lookup.startup.entry.buffers.verify);
}

// Measure only synchronous calls inside an existing load. In particular
// a direct Open may create a new scope partway through its own call.
struct PhaseTime {
    Load *load;
    Load::Clock::duration Load::*member;
    Load::Clock::time_point start{};
    explicit PhaseTime(Load::Clock::duration Load::*field) :
        load(owner == GetCurrentThreadId() && loadingNow && loadingNow->trace ? loadingNow : nullptr),
        member(field) {
        if (load) start = Load::Clock::now();
    }
    ~PhaseTime() {
        if (load && loadingNow == load) load->*member += Load::Clock::now() - start;
    }
};

extern "C" intptr_t Hf1ResourceLookup(const loading::Cache *cache, const char *name) noexcept {
    if (owner != GetCurrentThreadId() || !loadingNow) return loading::delegate;
    Load &l = *loadingNow;
    if (l.actorForecast) {
        ++l.checkedActors;
        l.wrongActors += name != l.actorForecast || strcmp(l.actorName, name) != 0;
        l.actorForecast = nullptr;
    }
    if (l.forecast) {
        ++l.checkedNames;
        l.wrongNames += !name || _stricmp(l.forecast, name) != 0;
        l.forecast = nullptr;
    }
    ++l.scans;
    const auto start = Load::Clock::now();
    l.predicted = loading::search(cache, name);
    l.searchTime += Load::Clock::now() - start;
    if (l.predicted != loading::delegate) {
        ++l.served;
        if (l.predicted == loading::miss) ++l.missed;
    }
    return l.mode == load_lookup::Mode::Fast ? l.predicted : loading::delegate;
}
extern "C" void Hf1ResourceResult(intptr_t offset) noexcept {
    if (owner != GetCurrentThreadId() || !loadingNow) return;
    Load &l = *loadingNow;
    if (l.predicted == loading::delegate) return;
    ++l.checked;
    if (offset != l.predicted) ++l.mismatches;
    l.predicted = loading::delegate;
}

extern "C" intptr_t Hf1FindSource(const loading::SoundDriver *driver, const char *path) noexcept {
    if (owner != GetCurrentThreadId() || !loadingNow || *sites.lookup.capture) return loading::delegate;
    auto &l = *loadingNow;
    auto &s = l.sources;
    ++s.calls;
    const auto t = Load::Clock::now();
    l.predictedSource = s.wrong ? loading::delegate : loading::findSource(driver, path);
    s.work += Load::Clock::now() - t;
    if (l.predictedSource != loading::delegate) ++s.served;
    if (l.mode == load_lookup::Mode::Verify) l.sourceBegin = Load::Clock::now();
    return l.mode == load_lookup::Mode::Fast ? l.predictedSource : loading::delegate;
}
extern "C" void Hf1SourceResult(intptr_t actual) noexcept {
    if (owner != GetCurrentThreadId() || !loadingNow || loadingNow->predictedSource == loading::delegate) return;
    auto &l = *loadingNow;
    l.sourceOriginal += Load::Clock::now() - l.sourceBegin;
    ++l.sources.checked;
    l.sources.wrong += l.predictedSource != actual;
    l.predictedSource = loading::delegate;
}
void (*closeTexture)(const loading::Texture *);
void onCloseTexture(const loading::Texture *t) {
    if (owner == GetCurrentThreadId()) {
        if (props.available()) props.close(t, _ReturnAddress() == sites.lookup.afterCreateClose);
        if (loadingNow) loadingNow->textureIndex.close(t);
        if (sceneTextures) sceneTextures->note(t, loadingNow && loadingNow->collecting &&
                                               _ReturnAddress() == sites.lookup.afterCreateClose);
    } else textureChange = true;
    closeTexture(t);
}
void *(*lockTexture)(const loading::Texture *, RECT *, unsigned *, unsigned short);
void *onLockTexture(const loading::Texture *t, RECT *rect, unsigned *pitch, unsigned short level) {
    if (owner == GetCurrentThreadId()) {
        props.write(t);
        if (sceneTextures) sceneTextures->note(t, false);
        if (loadingNow && loadingNow->transfer.contains(t)) textureChange = true;
    } else textureChange = true;
    return lockTexture(t, rect, pitch, level);
}
extern "C" intptr_t Hf1TextureLookup(const char *name, const char *alpha, unsigned flags) noexcept {
    if (owner != GetCurrentThreadId()) return loading::delegate;
    if (props.staging())
        return props.texture(static_cast<const loading::Textures *>(sites.lookup.textureTable), name, alpha, flags);
    if (!loadingNow) {
        if (props.available() && (textureChange || !props.stable()))
            props.stop(&sink, "texture source changed");
        auto found = props.lookup(static_cast<const loading::Textures *>(sites.lookup.textureTable), name, alpha, flags);
        if (transition.entry && transition.audit && !flags && name && !_stricmp(name, "0mapar.bmp"))
            sink.loadTrace(props.held(found) ? "HUD map prepared" : "HUD map native");
        return found;
    }
    auto &l = *loadingNow;
    auto &count = l.textures;
    ++count.calls;
    const auto t = Load::Clock::now();
    l.predictedTexture = l.textureIndex.find(static_cast<const loading::Textures *>(sites.lookup.textureTable),
                                            name, alpha, flags);
    if (props.available() && (textureChange || !props.stable())) {
        props.stop(&sink, "texture source changed");
        l.textureIndex.reset();
        l.predictedTexture = loading::delegate;
    }
    if (props.held(l.predictedTexture)) ++l.preparedImages;
    // The transfer takes exactly one reference per winning slot. Only
    // when it is the sole owner can it turn an ordinary miss into a
    // hit. Before such a hit or an unknown scan, recheck both watches.
    // On a change, release the batch and let the native scan start over.
    if (l.collecting && l.transfer.size()) {
        const auto found = l.predictedTexture;
        const bool borrowed = found == loading::delegate ||
            (found > 0 && reinterpret_cast<const loading::Texture *>(found)->refs == 1);
        if (textureChange || !sceneTextures || (borrowed && !sceneTextures->stable())) {
            if (l.trace) sink.loadTrace(textureChange ? "texture writes during handover" : "texture files changed during handover");
            l.transfer.release();
            l.textureIndex.reset();
            sceneTextures.reset();
            l.predictedTexture = loading::delegate;
        }
    }
    if (l.predictedTexture == loading::miss) ++l.textureMisses;
    count.work += Load::Clock::now() - t;
    if (l.predictedTexture != loading::delegate) ++count.served;
    if (l.mode == load_lookup::Mode::Verify) l.textureBegin = Load::Clock::now();
    return l.mode == load_lookup::Mode::Fast ? l.predictedTexture : loading::delegate;
}
extern "C" void Hf1TextureResult(intptr_t result) noexcept {
    if (owner != GetCurrentThreadId() || !loadingNow) return;
    auto &l = *loadingNow;
    if (l.predictedTexture == loading::delegate) return;
    l.textureOriginal += Load::Clock::now() - l.textureBegin;
    ++l.textures.checked;
    if (result != l.predictedTexture) ++l.textures.wrong;
    l.predictedTexture = loading::delegate;
}

void invalidateNames() {
    if (owner == GetCurrentThreadId() && transition.reuse) startupNames.invalidate();
    if (owner == GetCurrentThreadId() && startupTick) startupTick->frames.invalidate();
    if (owner == GetCurrentThreadId() && loadingNow) {
        loadingNow->frames.invalidate();
        loadingNow->children.invalidate();
    }
}
extern "C" void *Hf1Sample(void *device, const void *descriptor, uint32_t handle, const void *caller) noexcept {
    if (owner != GetCurrentThreadId() || !loadingNow || caller != sites.lookup.samples.caller ||
        *sites.lookup.capture) return nullptr;
    bool spatial = false;
    void *result = sink.sample(device, descriptor, handle, &spatial);
    if (result && spatial) loadingNow->duplicates.confirm(static_cast<IDirectSoundBuffer8 *>(result));
    return result;
}
extern "C" HRESULT Hf1Duplicate(IDirectSound *driver, IDirectSoundBuffer *source,
                                IDirectSoundBuffer **out, unsigned flags) noexcept {
    if (owner == GetCurrentThreadId() && loadingNow && (flags & 0x200) && !*sites.lookup.capture)
        return loadingNow->duplicates.duplicate(driver, source, out, loadingNow->sampleName,
                                                sites.lookup.startup.entry.deferSpatial && !(activePolicy.disabled & MML_LOAD_SPATIAL),
                                                sites.lookup.startup.entry.shareSource);
    return driver->DuplicateSoundBuffer(source, out);
}
int (*openVoice)(void *, void *, unsigned);
int onOpenVoice(void *sound, void *source, unsigned flags) {
    if (owner != GetCurrentThreadId() || !loadingNow || !loadingNow->trace)
        return openVoice(sound, source, flags);
    auto &v = loadingNow->voices;
    const void *sample = nullptr;
    if (source) std::memcpy(&sample, static_cast<const char *>(source) + 0x28, sizeof sample);
    const char *path = nullptr;
    if (source) std::memcpy(&path, static_cast<const char *>(source) + 0x10, sizeof path);
    const auto *previousName = loadingNow->sampleName;
    loadingNow->sampleName = path ? path + 8 : "?";
    const auto t = Load::Clock::now();
    const auto result = openVoice(sound, source, flags);
    loadingNow->sampleName = previousName;
    v.last = Load::Clock::now();
    v.work += v.last - t;
    if (v.last - t > v.slowest) v.slowest = v.last - t;
    if (!v.calls++) v.first = t;
    v.failed += result != 0;
    try {
        unsigned n = ++v.sources[sample];
        v.repeats += n > 1;
        v.frequent += n > 2;
    } catch (...) {}
    return result;
}
extern "C" void *Hf1Prop(void *driver, const char *name) noexcept {
    if (owner != GetCurrentThreadId() || !loadingNow || *sites.lookup.capture) return nullptr;
    ++loadingNow->requestedProps;
    auto *frame = props.take(sites.lookup.props, driver, name);
    loadingNow->suppliedProps += frame != nullptr;
    return frame;
}
extern "C" void *Hf1ActorModel(void *driver, const char *name) noexcept {
    if (owner != GetCurrentThreadId() || !loadingNow || *sites.lookup.capture || !name || !*name) return nullptr;
    auto &l = *loadingNow;
    ++l.actorRequests;
    if (l.mode == load_lookup::Mode::Verify) {
        if (l.actorForecast) ++l.wrongActors;
        l.actorForecast = name;
        std::snprintf(l.actorName, sizeof l.actorName, "%s", name);
        return nullptr;
    }
    if (l.mode != load_lookup::Mode::Fast || !props.available()) return nullptr;
    l.issuedActor = props.take(sites.lookup.props, driver, name);
    l.actorOffers += l.issuedActor != nullptr;
    return l.issuedActor;
}
extern "C" void *Hf1SceneFrame(void *driver, const loading::BlockReader *chunk) noexcept {
    if (owner != GetCurrentThreadId() || !loadingNow || *sites.lookup.capture || !chunk->reading()) return nullptr;
    auto &l = *loadingNow;
    ++l.objectRequests;
    const auto *name = sink.scenery(chunk->handle, chunk->top[-1]);
    if (!name) return nullptr;
    ++l.projected;
    if (l.mode == load_lookup::Mode::Verify || (l.changeReader && sites.lookup.startup.entry.checkChanges)) {
        if (l.forecast) ++l.wrongNames;
        l.forecast = name;
    } else if (l.mode == load_lookup::Mode::Fast && props.available()) {
        l.issuedObject = props.take(sites.lookup.props, driver, name);
        if (l.issuedObject) ++l.offered;
        return l.issuedObject;
    }
    return nullptr;
}
extern "C" void *Hf1ModelTemplate(const void *cache, void *model) {
    if (owner != GetCurrentThreadId() || !loadingNow || *sites.lookup.capture || cache != sites.lookup.props.cache)
        return nullptr;
    return loadingNow->cacheTemplate.insert(sites.lookup, cache, model);
}
int onModelLoad(void *frame, const char *file, unsigned flags, void *handler, void *context) {
    if (owner == GetCurrentThreadId() && loadingNow && _ReturnAddress() == sites.lookup.props.caller &&
        props.consume(frame, file, flags, loadingNow->cacheTemplate)) {
        if (frame == loadingNow->issuedActor) {
            loadingNow->issuedActor = nullptr;
            ++loadingNow->actorUses;
        } else if (frame == loadingNow->issuedObject) {
            loadingNow->issuedObject = nullptr;
            ++loadingNow->consumed;
        } else ++loadingNow->readyProps;
        return 0;
    }
    if (owner != GetCurrentThreadId() || !loadingNow || !loadingNow->trace)
        return modelOpen(frame, file, flags, handler, context);
    auto &l = *loadingNow;
    auto start = Load::Clock::now();
    int result = modelOpen(frame, file, flags, handler, context);
    const auto elapsed = Load::Clock::now() - start;
    l.modelTime += elapsed;
    ++l.modelLoads;
    if (elapsed >= std::chrono::microseconds(250)) {
        char line[236];
        std::snprintf(line, sizeof line, "native %.3f ms flags %x cache %u %s %.160s",
                      std::chrono::duration<double, std::milli>(elapsed).count(), flags,
                      unsigned(_ReturnAddress() == sites.lookup.props.caller), props.status(file), file ? file : "-");
        sink.loadTrace(line);
    }
    return result;
}
int onDriverClose(void *driver) {
    // Init itself calls Close before creating the first graph.
    if (owner == GetCurrentThreadId() && props.available()) props.stop(&sink, "driver closed");
    return driverClose(driver);
}
uint16_t (*openModel)(const loading::Models *, const char *);
uint16_t onOpenModel(const loading::Models *table, const char *name) {
    if (owner != GetCurrentThreadId() || !loadingNow) return openModel(table, name);
    auto &l = *loadingNow;
    auto &s = l.models;
    const auto t = Load::Clock::now();
    ++s.calls;
    int predicted = s.wrong ? -1 : l.modelIndex.find(table, name);
    s.work += Load::Clock::now() - t;
    if (predicted < 0) {
        const auto result = openModel(table, name);
        props.clearIssue();
        return result;
    }
    ++s.served;
    if (l.mode == load_lookup::Mode::Fast) return static_cast<uint16_t>(predicted);
    const auto result = openModel(table, name);
    ++s.checked;
    s.wrong += result != predicted;
    return result;
}
size_t blockNumber(const loading::Models *table) {
    const auto first = reinterpret_cast<uintptr_t>(table->reserved[0]);
    const auto last = reinterpret_cast<uintptr_t>(table->reserved[1]);
    return first <= last && !((last - first) % 0x90) ? (last - first) / 0x90 : SIZE_MAX;
}
extern "C" bool Hf1PlacementBegin(const loading::Models *table, const loading::BlockReader *chunk,
                                  loading::PlacementList *list) {
    if (owner != GetCurrentThreadId() || !loadingNow || !table || !chunk || !chunk->reading() ||
        list->first || list->last || list->limit || *sites.lookup.capture ||
        (activePolicy.disabled & MML_LOAD_PLACEMENTS)) return false;
    auto &l = *loadingNow;
    ++l.placementGroups;
    l.comparison = nullptr;
    const auto end = chunk->top[-1];
    const auto *group = sink.block(chunk->handle, end, false);
    if (!group || l.wrongRows) return false;
    if (l.mode == load_lookup::Mode::Verify) {
        l.comparison = group;
        return false;
    }
    if (l.mode != load_lookup::Mode::Fast || !group->resolve(table, blockNumber(table), onOpenModel) ||
        sink.block(chunk->handle, end, true) != group) return false;
    list->assign(group->items, reinterpret_cast<loading::PlacementList::Grow>(sites.lookup.placements.grow));
    l.placementRows += static_cast<unsigned>(group->items.size());
    ++l.applied;
    return true;
}
extern "C" void Hf1PlacementFinish(const loading::Models *table, const loading::PlacementList *list) {
    if (owner != GetCurrentThreadId() || !loadingNow || !loadingNow->comparison) return;
    auto &l = *loadingNow;
    const auto *group = l.comparison;
    l.comparison = nullptr;
    ++l.compared;
    l.placementRows += static_cast<unsigned>(group->items.size());
    if (!group->matches(table, blockNumber(table)) || !group->equal(*list)) ++l.wrongRows;
}
void *(*getChild)(void *, int);
void *onGetChild(void *p, int index) {
    if (_ReturnAddress() != sites.lookup.afterChild || owner != GetCurrentThreadId() || !loadingNow)
        return getChild(p, index);
    auto &l = *loadingNow;
    auto &s = l.siblings;
    ++s.calls;
    void *child = s.wrong ? nullptr : l.children.prior(p, index);
    if (child) ++s.served;
    if (!child || l.mode != load_lookup::Mode::Fast) {
        auto *native = getChild(p, index);
        if (child) {
            ++s.checked;
            s.wrong += child != native;
        }
        child = native;
    }
    if (index > 0) l.children.slot(p) = {p, child, index, l.children.epoch};
    return child;
}
int (*linkFrame)(void *, void *, unsigned);
void *(*unlinkFrame)(void *, void *);
int (*setFrameName)(void *, const char *), (*setModelName)(void *, const char *);
int (*resetName)(void *), (*copyFrame)(void *, void *);
void (*readImage)(void *);
struct FrameEdit {
    void *p;
    bool branch;
    Load *load = owner == GetCurrentThreadId() ? loadingNow : nullptr;
    loading::SceneNames *frames = owner != GetCurrentThreadId() ? nullptr :
        load ? &load->frames : startupTick ? &startupTick->frames : transition.reuse ? &startupNames : nullptr;
    FrameEdit(void *f, bool tree = false) : p(f), branch(tree) {
        if (load && branch) load->children.invalidate();
        if (frames) frames->before(p, branch);
    }
    ~FrameEdit() { if (frames) frames->after(p, branch); }
};
int onLink(void *p, void *f, unsigned flags) { FrameEdit edit(p, true); return linkFrame(p, f, flags); }
void *onUnlink(void *p, void *f) { FrameEdit edit(f, true); return unlinkFrame(p, f); }
// DuplicateHierarchy normally registers the root and its children
// with the source instance's names. This single block call immediately
// renames every one of them. Preserve the final native registration.
template<typename T> T frameField(const void *p, size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const char *>(p) + offset, sizeof value);
    return value;
}
bool copyingBlock;
int (*modelDuplicate)(void *, void *);
int onBlockDuplicate(void *dst, void *src) {
    if (_ReturnAddress() != sites.lookup.afterBlockDuplicate || owner != GetCurrentThreadId() ||
        !transition.entry || copyingBlock || transition.nameErrors || transition.awaitingName ||
        !dst || !src || *sites.lookup.capture) return modelDuplicate(dst, src);
    const auto &s = sites.lookup;
    auto *driver = *s.props.driver;
    const auto *name = frameField<const char *>(src, 0x110);
    constexpr int fastFind = 49;
    if (!driver || *static_cast<const void *const *>(driver) != s.props.driverTable ||
        *static_cast<const void *const *>(src) != s.props.modelTable ||
        frameField<void *>(src, 0x198) || frameField<void *>(dst, 0x110) ||
        frameField<void *>(dst, 0x140) || !loading::blockBase(name) ||
        s.startup.getState(driver, fastFind) != 1 || s.startup.setState(driver, fastFind, 0))
        return modelDuplicate(dst, src);
    struct Restore {
        void *driver;
        ~Restore() {
            copyingBlock = false;
            sites.lookup.startup.setState(driver, 49, 1);
        }
    } restore{driver};
    copyingBlock = true;
    const int result = modelDuplicate(dst, src);
    if (result >= 0) {
        ++transition.copied;
        transition.awaitingName = dst;
    }
    return result;
}
int onName(void *p, const char *s) {
    FrameEdit edit(p);
    const int result = setFrameName(p, s);
    if (owner == GetCurrentThreadId() && p && p == transition.awaitingName) {
        transition.awaitingName = nullptr;
        const auto *label = frameField<const char *>(p, 0x110);
        if (result || !s || !label || strcmp(label, s) || loading::blockBase(s) ||
            !(frameField<unsigned>(p, 0xbc) & 0x20000000)) ++transition.nameErrors;
        else ++transition.named;
    }
    return result;
}
int onModelName(void *p, const char *s) {
    if (owner == GetCurrentThreadId() && copyingBlock && p && !(frameField<unsigned>(p, 0xbc) & 0x20000000) &&
        loading::inherited(s, frameField<const char *>(p, 0x110), frameField<const char *>(p, 0x118))) {
        ++transition.inherited;
        return 0;
    }
    FrameEdit edit(p);
    return setModelName(p, s);
}
int onResetName(void *p) { FrameEdit edit(p); return resetName(p); }
int onCopyFrame(void *p, void *f) { FrameEdit edit(p); return copyFrame(p, f); }
void onReadImage(void *p) { FrameEdit edit(p); readImage(p); }
// A bridge owns the two steamship horns. LinkTo does not transfer
// the reference returned by CreateFrame. Observe this ownership only
// for a matching Init/Done pair and forget any frame retired earlier.
struct ShipSounds {
    void *bridge = nullptr;
    void *sounds[2]{};
} shipSounds;
void retireName(void *p) {
    if (owner != GetCurrentThreadId()) return;
    lighting.retire(p);
    for (auto &sound : shipSounds.sounds) if (sound == p) sound = nullptr;
    if (loadingNow) {
        loadingNow->children.invalidate();
        loadingNow->frames.retiring(p);
    } else if (startupTick) startupTick->frames.retiring(p);
    else if (transition.reuse) startupNames.retiring(p);
}

// The two AddActor calls in SaveGameLoad only insert missing models.
// The first also writes a garage slot. The second keeps the new frame
// at its temporary pose until the vehicle record is replayed after Init.
bool savedCar(void *actor, bool remember) {
    const auto &s = sites.lookup.settle;
    if ((activePolicy.disabled & MML_LOAD_VEHICLES) || !s.afterSaved || !actor || !loadingNow || !loadingNow->restoring ||
        !sites.lookup.capture || *sites.lookup.capture || frameField<unsigned>(actor, s.type) != 4) return false;
    auto *frame = frameField<unsigned char *>(actor, s.frame);
    if (!frame) return false;
    const char *name = frameField<const char *>(frame, s.name);
    auto &list = loadingNow->savedCars;
    if (!remember) return list.claim(actor, frame, name, frame + s.local);
    list.remember(actor, frame, name, frame + s.local);
    return false;
}
void (*missionAdd)(void *, void *, bool);
void onMissionAdd(void *mission, void *actor, bool owned) {
    missionAdd(mission, actor, owned);
    if (owner != GetCurrentThreadId() || !loadingNow || !loadingNow->restoring) return;
    const auto &s = sites.lookup.settle;
    if (_ReturnAddress() == s.afterGarage && owned && loadingNow->createdCount < Load::slots)
        loadingNow->created[loadingNow->createdCount++] = actor;
    if (s.afterSaved && _ReturnAddress() == s.afterSaved && !owned && !loadingNow->initializing)
        savedCar(actor, true);
}

// GameInit calls CalmVehicle(20) on every car. It asks for a wake-up
// before the first Tick but only calls Update (which acknowledges it)
// after the entire loop. Let Move use its own rest test once the
// springs have settled. Keep the final Update, wake and native timeout.
struct Settlement {
    void *vehicle;
    load_lookup::Mode mode;
    bool trace;
    unsigned steps = 0;
    float velocity[3]{}, spin[3]{};
    loading::Suspension suspension;
};
Settlement *settling;
bool (*calmVehicle)(void *, unsigned);
void (*vehicleTick)(void *, unsigned);
void onVehicleTick(void *v, unsigned ms) {
    const auto &s = sites.lookup.settle;
    if (_ReturnAddress() != s.afterStep || owner != GetCurrentThreadId() ||
        !settling || settling->vehicle != v) return vehicleTick(v, ms);
    auto *data = static_cast<unsigned char *>(v);
    auto &wake = data[s.wake];
    const auto before = wake;
    auto &spring = settling->suspension;
    const auto *xyz = reinterpret_cast<const float *>(data + s.position);
    const float height = xyz[1];
    if (spring.stable() && settling->mode == load_lookup::Mode::Fast) wake = 0;
    vehicleTick(v, ms);
    spring.observe(height, xyz[1], ms);
    wake |= before;
    ++settling->steps;
    if (settling->trace) {
        memcpy(settling->velocity, data + s.velocity, 12);
        memcpy(settling->spin, data + s.turn, 12);
    }
}
bool onCalm(void *v, unsigned limit) {
    const auto &s = sites.lookup.settle;
    if (owner != GetCurrentThreadId() || (!loadingNow && !startupTick) || settling ||
        (activePolicy.disabled & MML_LOAD_VEHICLES)) return calmVehicle(v, limit);
    const void *from = _ReturnAddress();
    const bool script = (loadingNow ? loadingNow->initializing : startupTick != nullptr) &&
                        (from == s.afterScript[0] || from == s.afterScript[1]);
    // GarageGameInit places both newly made and reused cars on actual
    // parking frames. Both must settle at their new pose, even for a
    // car that previously had a placeholder during save restoration.
    const bool parking = loadingNow && loadingNow->initializing && limit == 40 &&
                         (from == s.afterParking[0] || from == s.afterParking[1]);
    // PlaceCars uses the same timed CalmVehicle loop, but creates
    // temporary cars after the ordinary actors have been initialized.
    // Keep the racing poses, contacts, final Update and engine start.
    const bool grid = loadingNow && loadingNow->initializing && limit == 20 && s.afterGrid &&
                      from == s.afterGrid && sites.lookup.capture && !*sites.lookup.capture;
    if (!script && !parking && !grid && (!loadingNow || from != s.afterInit))
        return calmVehicle(v, limit);
    Settlement state{v, loadingNow ? loadingNow->mode : sites.lookup.startup.mode,
                     loadingNow ? loadingNow->trace : startupTick->trace};
    auto *car = static_cast<char *>(v) - s.vehicle;
    const bool pendingSave = !script && !parking && !grid && (loadingNow->awaitsPlacement(car) ||
        (limit == 20 && loadingNow->initializing && loadingNow->mode == load_lookup::Mode::Fast && savedCar(car, false)));
    // A zero time budget keeps native flag handling, Update and the final
    // velocity reset. Do not integrate gravity at the placeholder transform.
    if (pendingSave && loadingNow->mode == load_lookup::Mode::Fast) limit = 0;
    auto *pos = reinterpret_cast<const float *>(static_cast<char *>(v) + s.position);
    float initial[3];
    memcpy(initial, pos, 12);
    settling = &state;
    struct Reset { ~Reset() { settling = nullptr; } } reset;
    auto start = Load::Clock::now();
    const bool result = calmVehicle(v, limit);
    if (grid) {
        ++loadingNow->gridCars;
        loadingNow->gridRest += result;
        loadingNow->gridSteps += state.steps;
    }
    if (state.trace) {
        char line[384];
        auto *a = state.velocity, *b = state.spin;
        snprintf(line, sizeof line, "car %.4f %.4f %.4f -> %.4f %.4f %.4f steps %u rest %d ms %.3f saved %d v %.4f %.4f %.4f w %.4f %.4f %.4f script %d parking %d",
                 initial[0], initial[1], initial[2], pos[0], pos[1], pos[2], state.steps, result,
                 std::chrono::duration<double, std::milli>(Load::Clock::now() - start).count(), pendingSave,
                 a[0], a[1], a[2], b[0], b[1], b[2], script, parking);
        sink.loadTrace(line);
    }
    return result;
}

// Init inlines Compile(false) on Hf1. It skips malformed instructions and
// keeps going. Record the first rejected source line for SDK programs only.
// Mission scripts continue to use their normal decoder and error policy.
struct Compilation {
    void *program;
    int index;
    int failed;
};
Compilation *compiling;
int (*decodeInstruction)(void *, char *, int *);
int (*decodeEntity)(void *, char *, int *);
bool (*decodeParams)(void *, char *, MmlEngineCommand *);
void (*nextCommand)(void *, const char *);
template<bool Entity>
int command(void *p, char *line, int *length) {
    auto decode = [&] { return (Entity ? decodeEntity : decodeInstruction)(p, line, length); };
    if (owner != GetCurrentThreadId() || compiling || !loadingNow || !loadingNow->instructions ||
        *sites.lookup.capture) return decode();
    return loadingNow->instructions->lookup(Entity, line, length, sites.lookup.startup.entry.checkCommands, decode);
}
int onDecode(void *p, char *line, int *length) {
    const auto custom = sink.debugName(line, length);
    const int opcode = custom ? custom : command<false>(p, line, length);
    if (owner == GetCurrentThreadId() && compiling && compiling->program == p) {
        ++compiling->index;
        if (opcode < 0 && compiling->failed < 0) compiling->failed = compiling->index;
    }
    return opcode;
}
bool onParams(void *p, char *args, MmlEngineCommand *cmd) {
    const bool ok = cmd && cmd->opcode == MML_ENGINE_DEBUG_TEXT ?
        sink.debugParams(args, &cmd->operand) != 0 : decodeParams(p, args, cmd);
    if (!ok && owner == GetCurrentThreadId() && compiling && compiling->program == p && compiling->failed < 0)
        compiling->failed = compiling->index;
    return ok;
}
void onNext(void *p, const char *label) {
    // The verified default switch arm advances exactly once. The shared
    // interpreter extension checks the actual opcode before reading operands.
    if (_ReturnAddress() == sites.scripts.afterAdvance) sink.debugExecute(p);
    nextCommand(p, label);
}

// Release can inline the destructor, and LS3D also destroys embedded
// frames directly. A watcher is consumed on the earliest notification.
using Release = int (*)(void *);
Release releaseFrame, releaseMesh, releaseLevel;
ActorDtor destroyFrame;
DeletingDtor deleteFrame;
void reportFinal(void *obj) {
    if (obj && *reinterpret_cast<const int *>(static_cast<char *>(obj) + sizeof(void *)) == 1 &&
        owner == GetCurrentThreadId()) sink.release(obj);
}
bool (*solve)(void *, float, float, float, float, float, float);
bool onSolve(void *v, float dt, float drag, float front, float rear, float f, float r) {
    const bool record = owner == GetCurrentThreadId() && sink.moveBegin(v, dt);
    const auto caller = _ReturnAddress();
    const auto &m = sites.pacing.motion;
    const bool result = (caller == m.singleSolve || caller == m.repeatedSolve)
        ? motion::integrate(v, dt, drag, front, rear, f, r, solve)
        : solve(v, dt, drag, front, rear, f, r);
    if (record) sink.moveEnd(v, result);
    return result;
}

using Collision = void (*)(void *, const void *, const void *, const void *, float, const void *,
                            void *, const void *, bool);
Collision collision;
void onContact(void *car, const void *impulse, const void *normal, const void *point, float f, const void *vel,
               void *other, const void *primitive, bool flag) {
    collision(car, impulse, normal, point, f, vel, other, primitive, flag);
    if (owner == GetCurrentThreadId()) sink.contact(car, impulse, point, other, primitive);
}

bool (*vehicleEngine)(void *, float, float, float);
bool onVehicle(void *v, float seconds, float front, float rear) {
    if (owner == GetCurrentThreadId()) {
        const bool atDrive = _ReturnAddress() == sites.pacing.motion.drive.end;
        if (atDrive ? motion::vehicleStep(v, seconds, sink.vehicle) : sink.vehicle(v, seconds)) return true;
    }
    return vehicleEngine(v, seconds, front, rear);
}
int onFrameRelease(void *obj) {
    if (obj && *reinterpret_cast<const int *>(static_cast<char *>(obj) + sizeof(void *)) == 1) retireName(obj);
    reportFinal(obj);
    return releaseFrame(obj);
}
int onMeshRelease(void *obj) { reportFinal(obj); return releaseMesh(obj); }
int onLevelRelease(void *obj) { reportFinal(obj); return releaseLevel(obj); }
void onFrameDestroy(void *obj) {
    retireName(obj);
    if (owner == GetCurrentThreadId()) sink.release(obj);
    destroyFrame(obj);
}
void *onFrameDelete(void *obj, unsigned flags) {
    retireName(obj);
    if (owner == GetCurrentThreadId()) sink.release(obj);
    return deleteFrame(obj, flags);
}

ReadFn gameRead;
uint32_t onGameRead(uint32_t handle, void *out, uint32_t size) {
    // Only the first RAscend of OpenBin's private scene chunk.
    if (size == 6 && out && _ReturnAddress() == sites.lookup.startup.entry.scene.afterHeader &&
        dictionary && sink.sceneReader) sink.sceneReader(handle, false);
    // The actor call also loads pointer-free types 4 and 8 (24 and 44 bytes).
    if (size == 0x40 && out) {
        const void *caller = _ReturnAddress();
        if (caller == sites.segments.afterActor || caller == sites.segments.afterCorner)
            return readSegmentSpecial(gameRead, handle, out, caller == sites.segments.afterActor);
    }
    return gameRead(handle, out, size);
}

using LoadFn = void (*)(void *);
using SaveFn = void (*)(void *, bool);
using DeleteFn = void (*)(void *, unsigned);
using QuickFn = bool (*)(bool);
LoadFn loadGame, newGame;
SaveFn saveGame;
DeleteFn deleteProfile;
QuickFn quickGame;
using GuidFn = void (*)(void *, void **);
using InventoryFn = bool (*)(void *, void **);
GuidFn readGuid;
InventoryFn readInventory;
bool (*readState)(void *, void **);
void *(*resolveGuid)(void *, unsigned);
struct LoadRecords {
    unsigned stride = 0, converted = 0, missing = 0, aliases = 0;
    bool audit = GetEnvironmentVariableW(L"MML_HF1_STATE", nullptr, 0) != 0;
    RestoreIds ids;
};
LoadRecords *reading;

void *onResolve(void *game, unsigned id) {
    void *result = resolveGuid(game, id);
    if (result || owner != GetCurrentThreadId() || !reading) return result;
    result = reading->ids.missing(id, sites.saves.playerNumber);
    if (result) ++reading->aliases;
    return result;
}

extern "C" void Hf1MissingAim(unsigned id) noexcept {
    if (owner != GetCurrentThreadId() || !reading || ++reading->missing > 4 || !sink.loadTrace) return;
    char msg[64];
    std::snprintf(msg, sizeof msg, "unresolved aim %u", id);
    sink.loadTrace(msg);
}

// SaveGameLoad first resolves GUIDs for every actor. At this specific
// call the address of the record pointer is followed by the actor header
// on the caller's stack. Inspect the decoded player record before the game
// reads its inventory stack and before any actor consumes inventory bytes.
void onGuid(void *actor, void **data) {
    if (owner == GetCurrentThreadId() && reading && data && *data &&
        _ReturnAddress() == sites.saves.afterGuid) {
        const auto *header = reinterpret_cast<const unsigned char *>(data) + sites.saves.actorHead;
        const auto *record = static_cast<const unsigned char *>(*data);
        const unsigned size = recordWord(header + 0x84);
        if (loadingNow && loadingNow->savedCars.claimed && recordWord(header + 0x80) == 4 &&
            size >= 13 && record[0] == 3)
            loadingNow->savedCars.record(actor, reinterpret_cast<const char *>(header));
        const unsigned width = recordWord(header + 0x80) == 2 ? playerItemSize(record, size) : 0;
        if (width) reading->stride = width;
        if (size >= 13 && record[0] == 3)
            reading->ids.remember(recordWord(record + 2), width ? actor : nullptr,
                                  reinterpret_cast<const char *>(header));
    }
    readGuid(actor, data);
}
bool onState(void *game, void **data) {
    if (owner != GetCurrentThreadId() || !reading || !data || !*data ||
        _ReturnAddress() != sites.saves.afterState) return readState(game, data);
    auto *src = static_cast<unsigned char *>(*data);
    const unsigned size = recordWord(reinterpret_cast<unsigned char *>(data) + sites.saves.stateSize);
    GameRecord shape;
    if (!shape.identify(src, size, reading->stride)) {
        if (sink.loadTrace) sink.loadTrace("invalid game record layout");
        return false;
    }
    if (shape.width) reading->stride = shape.width;
    if (!shape.nodes && !shape.count) return readState(game, data);
    std::vector<unsigned char> expanded;
    if (!shape.prepare(src, expanded)) return false;
    void *cursor = expanded.data();
    const bool ok = readState(game, &cursor) && cursor == expanded.data() + expanded.size();
    if (ok) *data = src + shape.consumed;
    if (sink.loadTrace && (reading->audit || !ok)) {
        char msg[128];
        std::snprintf(msg, sizeof msg, "game record %u bytes stride %u paths %zu weapons %zu complete %d",
                      size, shape.width, shape.nodes, shape.count, ok);
        sink.loadTrace(msg);
    }
    return ok;
}

bool onInventory(void *bag, void **data) {
    if (owner != GetCurrentThreadId() || !reading || reading->stride != item32 || !data || !*data)
        return readInventory(bag, data);
    auto *src = static_cast<unsigned char *>(*data);
    alignas(8) unsigned char native[bag64];
    widenInventory(native, src);
    void *buffer = native;
    if (!readInventory(bag, &buffer) || buffer != native + bag64) return false;
    *data = src + bag32;
    ++reading->converted;
    return true;
}

template<typename T>
T &field(void *object, size_t offset) {
    return *reinterpret_cast<T *>(static_cast<unsigned char *>(object) + offset);
}
ActorDtor bridgeInit, bridgeDone;
void onBridgeInit(void *bridge) {
    bridgeInit(bridge);
    if (owner != GetCurrentThreadId() || field<unsigned>(bridge, 0x1a0) != 1) return;
    const auto &s = sites.ships;
    shipSounds = {bridge};
    for (unsigned i = 0; i < 2; ++i) {
        auto *model = field<void *>(s.table, i * 0x38 + 0x10);
        auto *sound = field<void *>(s.table, i * 0x38 + 0x30);
        if (sound && model && field<const void *>(sound, 0) == s.soundMethods &&
            field<unsigned>(sound, 0x130) == 4 && field<void *>(sound, 0x140) == model &&
            field<int>(sound, 8) > 0) shipSounds.sounds[i] = sound;
    }
}
void onBridgeDone(void *bridge) {
    bridgeDone(bridge);
    if (owner != GetCurrentThreadId() || !bridge || shipSounds.bridge != bridge) return;
    const auto &s = sites.ships;
    shipSounds.bridge = nullptr;
    unsigned released = 0;
    for (unsigned i = 0; i < 2; ++i) {
        void *sound = shipSounds.sounds[i];
        shipSounds.sounds[i] = nullptr;
        auto &slot = field<void *>(s.table, i * 0x38 + 0x30);
        if (!sound || sound != slot || field<const void *>(sound, 0) != s.soundMethods ||
            field<int>(sound, 8) <= 0) continue;
        slot = nullptr;
        // Enter through the ordinary frame release callback, including
        // host teardown, child unlinking and release of the 3D voice.
        onFrameRelease(sound);
        ++released;
    }
    if (sink.loadTrace && (transition.audit || GetEnvironmentVariableW(L"MML_HF1_TRACE", nullptr, 0))) {
        char msg[72];
        std::snprintf(msg, sizeof msg, "steamship sound releases %u", released);
        sink.loadTrace(msg);
    }
}
int profile() { return field<int>(sites.saves.manager, sites.saves.profile); }
int progress(MmlEngineProgress *out) {
    const auto &s = sites.saves;
    if (!out || profile() < 0 || !s.garageStride) return 0;
    std::memcpy(out->name, static_cast<char *>(s.manager) + s.name, sizeof out->name);
    out->raceCars = field<unsigned>(s.manager, s.raceCars);
    out->stealCars = field<unsigned>(s.manager, s.stealCars);
    out->freeCars = field<unsigned>(s.manager, s.freeCars);
    out->freeLevel = field<unsigned>(s.manager, s.freeLevel);
    for (size_t i = 0; i != sizeof out->garage / sizeof out->garage[0]; ++i)
        out->garage[i] = field<unsigned>(s.manager, s.garage + i * s.garageStride);
    return 1;
}

int slot() { return field<int>(sites.saves.manager, sites.saves.slot); }
void selectSlot(int n) { field<int>(sites.saves.manager, sites.saves.slot) = n; }
void resumeSaving() { field<unsigned char>(sites.saves.manager, sites.saves.skipSave) = 0; }
int loadState(int request) {
    if (!*sites.active) return -1;
    auto game = field<void *>(*sites.active, sites.saves.game);
    if (!game) return -1;
    int &state = field<int>(game, sites.saves.missionEnd);
    int old = state;
    if (!old && request) state = 3; // MISSION_END_RETRY, handled by the next game tick
    return old;
}
bool ownsManager(void *manager) {
    return owner == GetCurrentThreadId() && manager == sites.saves.manager;
}
// A direct mission has no SaveGameLoad on the stack. Its owner goes through
// Open, the collision reader and (sometimes) SaveGameNew before C_game::Init.
// Only Open's internal Close may start this scope. Never start one on sync
// of a scene that is already running. A different manager can nest a load.
Load *direct = nullptr;
void endDirect() {
    if (!direct || loadingNow != direct) return;
    std::unique_ptr<Load> done(direct);
    direct = nullptr;
}
void onLoad(void *manager) {
    if (!ownsManager(manager)) return loadGame(manager);
    CloseCheckpoint checkpoint;
    entry.reset();
    transition.begin("restore");
    endDirect();
    const int p = profile(), n = slot();
    const char *path = *sites.saves.alternate;
    const char *alt = path ? strrchr(path, '\\') : nullptr;
    if (alt) ++alt;
    else alt = path;
    const int announced = sink.saveEvent(MML_SAVE_READING, p, n, alt);
    LoadRecords records;
    auto *parent = reading;
    reading = &records;
    {
        Load load;
        load.restoring = true;
        loadGame(manager);
    }
    reading = parent;
    if (records.audit && sink.loadTrace) {
        char msg[80];
        std::snprintf(msg, sizeof msg, "player references %u unresolved aims %u", records.aliases, records.missing);
        sink.loadTrace(msg);
    }
    if (sink.saveFormat) sink.saveFormat(records.stride, records.converted);
    if (announced) sink.saveEvent(MML_SAVE_READ, p, n, alt);
}
void onNew(void *manager) {
    if (!ownsManager(manager)) return newGame(manager);
    CloseCheckpoint checkpoint;
    if (!transition.entry) transition.begin("new");
    const int p = profile();
    sink.saveEvent(MML_SAVE_STARTING, p, -1, nullptr);
    if (loadingNow) newGame(manager);
    else {
        Load load;
        newGame(manager);
    }
    sink.saveEvent(MML_SAVE_STARTED, p, -1, nullptr);
}
void onSave(void *manager, bool full) {
    if (!ownsManager(manager) || *sites.saves.alternate) return saveGame(manager, full);
    const int p = profile(), n = slot();
    sink.saveEvent(MML_SAVE_WRITING, p, n, nullptr);
    saveGame(manager, full);
    sink.saveEvent(MML_SAVE_WRITTEN, p, n, nullptr);
}
void writeFull() { onSave(sites.saves.manager, true); }
// The port commits its own quick save via a temporary file. Publish the
// sidecar only after the wrapper confirms the rename succeeded.
bool onQuick(bool writing) {
    if (!writing || owner != GetCurrentThreadId() || !*sites.active) return quickGame(writing);
    const char *mission = field<const char *>(*sites.active, sites.name);
    if (!mission || strnlen(mission, 65) > 64) return quickGame(writing);
    char file[80];
    snprintf(file, sizeof file, "%s64.sav", mission);
    const int p = profile(), n = slot();
    sink.saveEvent(MML_SAVE_WRITING, p, n, file);
    const bool saved = quickGame(true);
    if (saved) sink.saveEvent(MML_SAVE_WRITTEN, p, n, file);
    return saved;
}
void onDelete(void *manager, unsigned index) {
    if (!ownsManager(manager)) return deleteProfile(manager, index);
    auto list = field<unsigned char *>(manager, 0), end = field<unsigned char *>(manager, sizeof(void *));
    int number = list && end > list && index < static_cast<size_t>(end - list) / 0x54
        ? field<int>(list + index * 0x54, 8) : -1;
    deleteProfile(manager, index);
    if (number >= 0) sink.saveEvent(MML_SAVE_DELETED, number, -1, nullptr);
}

bool current(void *mission) {
    return owner == GetCurrentThreadId() && mission && mission == *sites.active;
}

// C_Vehicle::GameInit creates a line and a join per ring element.
// Only Slaif advances into a new element. SlaifEnd advances once on
// finishing an active line. Grow before either can wrap a short ring.
struct WheelMarks {
    loading::SkidRing *ring = nullptr;
    unsigned cursor = 0, target = 0;
    WheelMarks(void *car, unsigned index) {
        if (!car || index >= frameField<unsigned>(car, 0x5ac)) return;
        auto **wheels = frameField<void **>(car, 0xe70);
        if (!wheels || !wheels[index]) return;
        auto *wheel = static_cast<unsigned char *>(wheels[index]);
        ring = reinterpret_cast<loading::SkidRing *>(wheel + 0x138);
        cursor = frameField<unsigned>(wheel, 0x184);
        target = frameField<unsigned>(car, 0x338);
    }
    // Same driver, model cache, sector, methods and vector growth as
    // Game+0xc7950. No delayed pointer or reference survives this call.
    bool extend() const {
        const auto &s = sites.lookup.startup.entry.skids;
        const auto &p = sites.lookup.props;
        auto *driver = *p.driver, *scene = *s.scene;
        if (!driver || !scene || frameField<const void *>(driver, 0) != p.driverTable) return false;
        auto *sector = frameField<void *>(scene, 0x278);
        if (!sector) return false;
        using Create = void *(*)(void *, int);
        using Release = int (*)(void *);
        using Link = int (*)(void *, void *, unsigned);
        using Child = void *(*)(void *, unsigned);
        using Show = void (*)(void *, bool);
        using Refresh = void (*)(void *);
        const auto create = frameField<Create>(p.driverTable, 0xa0);
        loading::SkidPair pair;
        pair.first = create(driver, 9);
        pair.second = create(driver, 9);
        auto open = [&](void *f, const char *name) {
            return f && frameField<const void *>(f, 0) == p.modelTable &&
                !s.open(const_cast<void *>(p.cache), f, name, 0, nullptr, nullptr, nullptr);
        };
        auto prepare = [&](void *f) {
            frameField<Link>(p.modelTable, 0x58)(f, sector, 0);
            void *child = frameField<Child>(p.modelTable, 0x60)(f, 0);
            frameField<Show>(p.modelTable, 0x48)(f, false);
            frameField<Refresh>(p.modelTable, 0x30)(f);
            return child;
        };
        if (open(pair.first, "shlaif01.i3d") && open(pair.second, "shlaif02.i3d")) {
            pair.line = prepare(pair.first);
            pair.join = prepare(pair.second);
            if (pair.line && pair.join) {
                ring->append(pair, s.grow);
                return true;
            }
        }
        for (void *f : {pair.first, pair.second})
            if (f) frameField<Release>(frameField<const void *>(f, 0), 0)(f);
        return false;
    }
};
extern "C" bool Hf1SkidLimit(void *car, unsigned index) {
    if (!current(tracking) || !loadingNow || menuScene || *sites.lookup.capture ||
        (activePolicy.disabled & MML_LOAD_SKIDS)) return false;
    WheelMarks w(car, index);
    if (!w.ring || w.cursor || w.ring->count() != 2 || !w.ring->needs(0, w.target)) return false;
    auto &l = *loadingNow;
    ++l.wheels;
    l.skippedMarks += w.target - 2;
    if (sites.lookup.startup.entry.skids.verify) {
        for (unsigned n = 2; n < w.target; ++n) {
            // Exercise the real on-demand path without driving the car.
            if (!w.ring->needs(n - 2, w.target) || !w.extend() || w.ring->count() != n + 1) {
                ++l.badMarks;
                break;
            }
            ++l.checkedMarks;
        }
    }
    return true;
}
void (*nativeMark)(void *, unsigned);
void onSkid(void *car, unsigned index) {
    if (current(tracking) && !menuScene) {
        WheelMarks w(car, index);
        if (w.ring && w.ring->needs(w.cursor, w.target)) w.extend();
    }
    nativeMark(car, index);
}

void finish() {
    pacing::reset();
    lighting = {};
    entry.reset();
    endDirect();
    if (!tracking) return;
    tracking = nullptr;
    menuScene = false;
    paused = false;
    sink.end();
}

void begin(void *mission, const char *name, bool opening = false) {
    finish();
    if (!name || !*name) return;
    tracking = mission;
    menuScene = !_stricmp(name, "00menu");
    Hf1DirectPoints = 0;
    if (opening && sites.lookup.gameInit && !loadingNow)
        direct = new (std::nothrow) Load;
    sink.begin(mission, name);
}

// The game's Open calls Close even if nothing is open. Notify MML after
// that close, before Open starts loading the scene. The caller retains the
// input string until Open returns. A failed Open has no matching game Close.
struct Pending { void *mission; const char *name; bool sent; };
Pending *pending;

using LightLoad = int (*)(void *, uint32_t);
ReadFn lightRead;
int (*lightClear)(void *, unsigned);
int (*lightCopy)(void *, void *);
thread_local loading::LightReader *lightReader;

uint32_t onLightRead(uint32_t handle, void *out, uint32_t size) {
    if (handle == loading::LightReader::token && lightReader) return lightReader->read(out, size);
    if (size == 4 && out && _ReturnAddress() == sites.lookup.startup.entry.scene.afterModelHeader &&
        owner == GetCurrentThreadId() && loadingNow && !*sites.lookup.capture && sink.sceneReader)
        sink.sceneReader(handle, true);
    return lightRead(handle, out, size);
}
int onLightClear(void *object, unsigned flags) {
    if (owner == GetCurrentThreadId()) lighting.retire(object);
    return lightClear(object, flags);
}
void applyLight(void *object) {
    // Drop the weak reference before entering Load. Its first call
    // clears the old level and would otherwise cancel our own job.
    auto job = lighting.take(object);
    if (!job.mesh) return;
    if (job.mesh != frameField<void *>(object, 0x228) || frameField<int>(object, 0x290)) {
        ++lighting.discarded;
        return;
    }
    loading::LightReader reader{job.source};
    auto *prior = lightReader;
    lightReader = &reader;
    auto load = reinterpret_cast<LightLoad>(sites.lookup.startup.entry.lighting.load);
    const int result = load(object, loading::LightReader::token);
    lightReader = prior;
    if (result || reader.failed || reader.cursor != job.source.size) ++lighting.failed;
    else ++lighting.loaded;
}
int onLightCopy(void *object, void *source) {
    if (owner == GetCurrentThreadId() && !lighting.pending.empty() &&
        lighting.pending.find(source) != lighting.pending.end()) {
        ++lighting.copies;
        applyLight(source);
    }
    return lightCopy(object, source);
}
extern "C" int Hf1Light(void *frame, uint32_t handle, const loading::BlockReader *chunk, LightLoad load) {
    const auto &s = sites.lookup.startup.entry.lighting;
    if (owner == GetCurrentThreadId() && pending && !menuScene && tracking == pending->mission &&
        !(activePolicy.disabled & MML_LOAD_LIGHTMAPS) &&
        loadingNow && transition.entry && !*sites.lookup.capture && chunk->reading() && handle == chunk->handle &&
        load == reinterpret_cast<LightLoad>(s.load) && !frameField<int>(frame, 0x290) &&
        !frameField<unsigned char>(frame, 0x298)) {
        loading::LightData data;
        if (sink.light(handle, chunk->top[-1], &data) &&
            lighting.add(frame, frameField<void *>(frame, 0x228), std::move(data)))
            return 0; // the caller always seeks to the enclosing chunk end
    }
    return load(frame, handle);
}
void reportLights() {
    if (lighting.queued && !lighting.reported && lighting.pending.empty() &&
        sink.loadTrace && (entry.audit || lighting.failed)) {
        lighting.reported = true;
        char line[192];
        std::snprintf(line, sizeof line, "lights %u queued %u loaded %u retired %u failed %u copies %u batches max %.3f ms",
                      lighting.queued, lighting.loaded, lighting.discarded, lighting.failed, lighting.copies,
                      lighting.batches, lighting.longest);
        sink.loadTrace(line);
    }
}
void pumpLights() {
    const auto start = Entry::Clock::now();
    ++lighting.batches;
    do {
        applyLight(lighting.pending.begin()->first);
    } while (!lighting.pending.empty() && Entry::Clock::now() - start < std::chrono::microseconds(activePolicy.light_us));
    const auto end = Entry::Clock::now();
    lighting.longest = (std::max)(lighting.longest, Entry::ms(start, end));
}

int onOpen(void *mission, const char *name, bool log, unsigned flags, bool progress) {
    if (!current(mission)) return openMission(mission, name, log, flags, progress);
    CloseCheckpoint checkpoint;
    if (!pending && !loadingNow && !reading) transition.begin("open");
    Pending next{mission, name, false};
    struct Restore {
        Pending *previous;
        ~Restore() { pending = previous; }
    } restore{pending};
    pending = &next;
    PhaseTime timing(&Load::open);
    const int result = openMission(mission, name, log, flags, progress);
    if (!result && !next.sent) begin(mission, name);
    if (result && tracking == mission) finish();
    if (result && !restore.previous) {
        transition.releaseNames();
        transition = {};
    }
    return result;
}

// Optional counters from the same process at presentation, after a few
// seconds of gameplay and after the engine has closed the old scene.
unsigned voiceCheck = 0;
void reportVoices(const char *phase) noexcept {
    char msg[168];
    const auto v = voiceStats();
    std::snprintf(msg, sizeof msg, "voice copies %u opened %u plays %u failed %u released %u %s",
                  v.created, v.opened, v.played, v.failed, v.retired, phase);
    sink.loadTrace(msg);
    if (v.retired != v.created && !std::strcmp(phase, "closed")) {
        const auto info = outstandingVoice();
        if (info.refs) {
            std::snprintf(msg, sizeof msg, "remaining voice %s refs %u opened %d", info.name, info.refs, info.active);
            sink.loadTrace(msg);
        }
    }
}
void onClose(void *mission) {
    if (!current(mission)) return closeMission(mission);
    const bool report = voiceCheck != 0;
    voiceCheck = 0;
    invalidateNames();
    if (tracking == mission) {
        motion::finishTrials(sink.loadTrace);
        finish();
        if (loadingNow) loadingNow->takeTextures();
        else sceneTextures.reset();
    } else if (pending && pending->mission == mission && loadingNow) {
        // The menu can close before SaveGameLoad starts. In that case
        // Open's own Close starts tracking the first gameplay scene.
        loadingNow->takeTextures();
    }
    PhaseTime timing(&Load::close);
    closeMission(mission);
    if (report) reportVoices("closed");
    if (pending && !pending->sent && pending->mission == mission) {
        pending->sent = true;
        begin(mission, pending->name, true);
    }
}

bool sceneBusy() noexcept {
    return pending || loadingNow || reading || outer || renderDepth;
}

void onGraphClose(void *graph) {
    if (owner == GetCurrentThreadId()) {
        // The LS3DF window procedure skips main's Close and goes straight
        // to graph->Close(), exit(0). Otherwise the mission's static
        // destructor calls both Game::Done and scene->Release on a null
        // device. Use main's Close / UnInit order while it is live.
        // The native calls clear opened and scene. Leave resets alone.
        if (_ReturnAddress() == sites.afterWindowClose && sites.graph && graph && graph == *sites.graph &&
            sites.uninit && !sceneBusy() && *sites.active) {
            auto *mission = *sites.active;
            if (field<unsigned char>(mission, sites.opened)) onClose(mission);
            sites.uninit(mission);
            if (sink.loadTrace) sink.loadTrace("mission closed before graphics on window exit");
        }
        // The graph drains all references before notifying the D3D adapter.
        if (props.available()) props.stop(&sink, "graph closing");
    }
    graphClose(graph);
}

bool (*gameInit)(void *);
bool onInit(void *game) {
    if (owner != GetCurrentThreadId() || pending || !loadingNow || loadingNow->initializing ||
        !current(tracking) || field<void *>(tracking, sites.saves.game) != game)
        return gameInit(game);
    CloseCheckpoint checkpoint;
    std::unique_ptr<Load> done;
    if (direct == loadingNow) {
        done.reset(direct);
        direct = nullptr;
    }
    struct Active {
        Load &load;
        ~Active() { load.initializing = false; }
    } reset{*loadingNow};
    loadingNow->initializing = true;
    entry.begin();
    PhaseTime timing(&Load::init);
    return gameInit(game);
}

// The three consumers have one caller each, after the dead and
// controls_locked checks in C_player::AI. Require a fresh sample from
// this game loop, not an update issued by a menu or SaveGameLoad.
using PlayerStep = void (*)(void *, unsigned, float *, float *);
PlayerStep playerSteps[3];
template<unsigned Kind>
void onPlayerStep(void *actor, unsigned time, float *values, float *pressed) {
    if (owner == GetCurrentThreadId() && entry.active && !entry.path && entry.input &&
        !pending && !loadingNow && !reading && current(tracking) && actor && values && pressed) {
        void *game = field<void *>(tracking, sites.saves.game);
        if (game && actor == field<void *>(game, sites.lookup.startup.entry.player)) {
            entry.control = Entry::Clock::now();
            entry.atControl = entry.ticks + 1;
            loadStats.control_tick = entry.atControl;
            loadStats.control_ms = Entry::ms(entry.start, entry.control);
            entry.path = Kind == 0 ? "walk" : Kind == 1 ? "drive" : "passenger";
        }
    }
    if constexpr (Kind == 1) {
        if (sink.driver) return sink.driver(actor, time, values, pressed, playerSteps[Kind]);
    }
    playerSteps[Kind](actor, time, values, pressed);
}

void (*blockTick)(void *, unsigned);
bool (*blockRange)(void *, unsigned, uint64_t, float);
bool onBlockRange(void *cache, unsigned index, uint64_t pos, float radius) {
    if (!blockRange(cache, index, pos, radius)) return false;
    auto &b = entry.blocks;
    if (owner != GetCurrentThreadId() || !b.inScan || _ReturnAddress() != sites.lookup.startup.entry.afterInner ||
        field<unsigned char>(field<void *>(cache, 0), size_t(index) * 0x90 + 8)) return true;
    return b.allow(radius, entry.frames != 0, Entry::Clock::now(),
                   [&](float r) { return blockRange(cache, index, pos, r); });
}
void onBlockTick(void *cache, unsigned time) {
    const auto &s = sites.lookup.startup.entry;
    const void *from = _ReturnAddress();
    auto &b = entry.blocks;
    if (owner != GetCurrentThreadId() || !entry.active || !s.stream || b.inScan || !current(tracking) ||
        (activePolicy.disabled & MML_LOAD_BLOCKS) ||
        *sites.lookup.capture || (from != s.afterInit && from != s.afterLoop && from != s.afterScript) ||
        (from == s.afterInit && (!loadingNow || !loadingNow->initializing)) ||
        (from != s.afterInit && !b.running)) return blockTick(cache, time);
    const bool shown = entry.frames != 0;
    b.begin(shown, Entry::Clock::now());
    // Tick uses time solely to decide whether to scan after 100 ms.
    // Once visible, ask for a fresh camera scan each frame until drained.
    blockTick(cache, shown && time < 100 ? 100 : time);
    const auto now = Entry::Clock::now();
    if (shown) entry.maxScan = (std::max)(entry.maxScan, Entry::ms(b.start, now));
    if (b.end(shown) && shown && entry.audit) {
        char line[160];
        std::snprintf(line, sizeof line, "stream blocks %u delayed %u batches %u after %.3f ms max %.3f ms",
                      b.initial, b.accepted, b.batches, Entry::ms(entry.first, now), entry.maxScan);
        sink.loadTrace(line);
    }
}

// A script or the race setup can load a change file on a later tick.
// Only the synchronous reader owns the scratch tables, never the tick
// or a whole stretch of gameplay. Nested reads use the active session.
void (*loadDiff)(void *, const char *);
void onDiff(void *game, const char *name) {
    if (owner != GetCurrentThreadId() || loadingNow || !name || !*name || !game ||
        !current(tracking) || field<void *>(tracking, sites.saves.game) != game)
        return loadDiff(game, name);
    Load load;
    load.changeReader = true;
    if (sink.readChanges) sink.readChanges(name);
    loadDiff(game, name);
    if (sink.loadTrace) {
        char line[224];
        std::snprintf(line, sizeof line, "changes %.128s %.3f ms", name,
            std::chrono::duration<double, std::milli>(Load::Clock::now() - load.start).count());
        sink.loadTrace(line);
    }
}

// Scripted sequences can start just after the mission reader has
// closed. Borrow the isolated resident reader only around that load.
// The scene, its timeline and its control lock stay with the game.
bool (*loadSequence)(void *, const char *);
bool onSequence(void *scene, const char *path) {
    if (owner != GetCurrentThreadId() || loadingNow || pending || !current(tracking) ||
        !entry.active || entry.frames >= 12 || !path || !*path || *sites.lookup.capture ||
        _ReturnAddress() != sites.lookup.startup.entry.afterSequence || !sink.props(1))
        return loadSequence(scene, path);
    struct Close { ~Close() { sink.props(0); } } close;
    const auto start = Entry::Clock::now();
    const bool ok = loadSequence(scene, path);
    if (entry.audit && sink.loadTrace) {
        char line[180];
        std::snprintf(line, sizeof line, "sequence %.112s %d %.3f ms", path, ok, Entry::ms(start, Entry::Clock::now()));
        sink.loadTrace(line);
    }
    return ok;
}

bool startupCountdown() {
    const auto &st = sites.lookup.startup;
    if ((!transition.entry && !(st.entry.early && entry.active && entry.frames && entry.frames < 10)) ||
        !st.hidden || !current(tracking) || pending || loadingNow || reading ||
        !sites.lookup.capture || *sites.lookup.capture) return false;
    int remaining = field<int>(tracking, st.hidden);
    return remaining > 0 && remaining <= 10;
}
bool hiddenTick() { return transition.entry && startupCountdown(); }

bool playerStillLocked() {
    const auto &s = sites.lookup.startup.entry;
    if (!s.playerLock || !entry.active || entry.path || transition.entry || pending || paused ||
        menuScene || loadingNow || reading || !current(tracking) || *sites.lookup.capture) return false;
    auto *game = field<void *>(tracking, sites.saves.game);
    auto *actor = game ? field<void *>(game, s.player) : nullptr;
    return actor && field<unsigned char>(actor, s.playerLock) == 1;
}

bool canPace(unsigned loop, void *graph) {
    if (!current(tracking) || !graph || graph != *sites.graph || *sites.pacing.capture ||
        pending || loadingNow || reading || startupTick || transition.entry || renderDepth) return false;
    return loop == MML_PACE_MENU ||
        (!paused && !menuScene && field<int>(tracking, 0xb8) <= 0);
}
unsigned (*graphTimer)(void *, unsigned, unsigned);
unsigned onTimer(void *graph, unsigned minimum, unsigned maximum) {
    // Keep the native time base and both simulation clamps. The timer
    // following the last discarded render otherwise paces that invisible
    // frame too. Consume the marker once, before the first submission.
    const auto &st = sites.lookup.startup;
    if (owner != GetCurrentThreadId()) return graphTimer(graph, minimum, maximum);
    const void *from = _ReturnAddress();
    const auto &p = sites.pacing;
    if (from == p.menuClock && minimum == 16 && maximum == 249)
        return pacing::step(MML_PACE_MENU, graph, maximum, graphTimer, canPace(MML_PACE_MENU, graph));
    if (from == p.raceClock && minimum == 1 && maximum == 83)
        return pacing::step(MML_PACE_GAME, graph, maximum, graphTimer, canPace(MML_PACE_GAME, graph), true);
    if (from == p.creditsClock && minimum == 1 && maximum == 200)
        return pacing::credits(graph, graphTimer);
    auto play = [&] {
        if (from == p.gameClock && minimum == 16 && maximum == 83)
            return pacing::step(MML_PACE_GAME, graph, maximum, graphTimer, canPace(MML_PACE_GAME, graph));
        return graphTimer(graph, minimum, maximum);
    };
    if (!st.timer || from != st.afterTimer) return play();
    auto *prior = transition.lastHidden;
    transition.lastHidden = nullptr;
    // Keep pacing on every playable frame. Before the first dispatch
    // a script can still hold the live player through the native startup
    // countdown. The old invisible ticks already used this same minimum
    // step without the timer sleep. Recheck the live lock on every call.
    auto &locked = entry.locked;
    if (locked.expected >= 0) {
        const bool blocked = minimum == 16 && maximum == 83 && playerStillLocked();
        const int left = blocked ? field<int>(tracking, st.hidden) : -1;
        if (locked.consume(left, blocked)) {
            const auto elapsed = graphTimer(graph, 0, maximum);
            if (elapsed < minimum) locked.saved += minimum - elapsed;
            return elapsed < minimum ? minimum : elapsed;
        }
    }
    if (minimum != 16 || maximum != 83) return graphTimer(graph, minimum, maximum);
    const bool first = prior && prior == tracking && current(tracking) && transition.entry &&
        !transition.before && transition.rendered && !pending && !loadingNow && !reading &&
        sites.lookup.capture && !*sites.lookup.capture && !field<int>(tracking, st.hidden);
    if (!first && !hiddenTick()) return play();
    const auto elapsed = graphTimer(graph, 0, maximum);
    if (first) {
        transition.firstSaved = elapsed < minimum ? minimum - elapsed : 0;
        return elapsed < minimum ? minimum : elapsed;
    }
    ++transition.timers;
    if (elapsed < minimum) transition.savedMs += minimum - elapsed;
    return elapsed < minimum ? minimum : elapsed;
}

void onTick(void *mission, int ms) {
    if (!current(mission)) return tickMission(mission, ms);
    CloseCheckpoint checkpoint;
    paused = false;
    if (!pending) endDirect(); // a mission without an Init still cannot reach play with open readers
    sync();
    const unsigned before = Hf1DirectPoints;
    const bool starting = !startupTick && sites.lookup.changes.complete() && startupCountdown();
    if (!starting && !startupTick && !loadingNow && !pending) transition.releaseNames();
    if (starting) {
        StartupTick tick;
        tickMission(mission, ms);
    } else motion::tick(mission, ms, tickMission);
    if (!before && Hf1DirectPoints && sink.loadTrace && GetEnvironmentVariableW(L"MML_HF1_STATE", nullptr, 0))
        sink.loadTrace("direct waypoint used for avoidance");
    if (tracking == mission && !pending && ms >= 0) {
        if (entry.active && !loadingNow && !reading) ++entry.ticks;
        if (transition.entry) transition.tick = true;
        if (voiceCheck > 1 && --voiceCheck == 1) reportVoices("playing");
        sink.update(ms);
    }
}

using CarrierHit = bool (*)(void *, int, const void *, const void *, const void *, float, void *, unsigned, void *);
bool (*usable)(void *, unsigned);
bool withSupport(void *car, unsigned checks, unsigned mask) {
    // Limit the temporary bits to the original read-only query. No wheel
    // addresses are held across a provider call or a solver step.
    const auto &s = sites.support;
    auto *p = static_cast<unsigned char *>(car);
    const auto n = *reinterpret_cast<unsigned *>(p + s.count);
    auto **wheels = *reinterpret_cast<unsigned char ***>(p + s.array);
    if (!n || n > 32 || !wheels) return usable(car, checks);
    unsigned *added[32]{}, count = 0;
    __try {
        for (unsigned i = 0; i != n; ++i) {
            if (!(mask & (1u << i)) || !wheels[i]) continue;
            auto *flags = reinterpret_cast<unsigned *>(wheels[i] + s.flags);
            if (*flags & (0x40000000u | 8u)) continue;
            added[count++] = flags;
            *flags |= 8;
        }
        return usable(car, checks);
    } __finally {
        for (unsigned i = 0; i < count; ++i) *added[i] &= ~8u;
    }
}
bool onUsable(void *car, unsigned checks) {
    const unsigned mask = (checks & 6) ? mml_engine_car_support(car, checks) : 0;
    return mask ? withSupport(car, checks, mask) : usable(car, checks);
}
// C_car::Update inlines the stationary three-wheel test. If the provider
// has no support to add, let that exact instruction sequence run.
extern "C" int Hf1SupportForEntry(void *car) {
    const unsigned mask = mml_engine_car_support(car, 2);
    return mask && withSupport(car, 2, mask);
}

void (*bodyUpdate)(void *);
void onBodyUpdate(void *who) {
    if (!mml_engine_body_update(who)) bodyUpdate(who);
}

void (*dogAi)(void *, unsigned);
CarrierHit dogHit;
void onDogAi(void *actor, unsigned ms) {
    if (owner == GetCurrentThreadId() && mml_engine_dog_ai(actor, ms)) return;
    dogAi(actor, ms);
}
bool onDogHit(void *actor, int type, const void *dir, const void *from, const void *p,
              float damage, void *attacker, unsigned part, void *frame) {
    const bool notify = owner == GetCurrentThreadId();
    const float hp = notify ? *reinterpret_cast<float *>(static_cast<char *>(actor) + sites.animals.health) : 0;
    auto r = dogHit(actor, type, dir, from, p, damage, attacker, part, frame);
    if (notify) mml_engine_dog_hit(actor, type, hp, damage, attacker, from, dir);
    return r;
}

CarrierHit hitCar, hitRail;
void (*killTraffic)(void *, void *);
void (*killRail)(void *, void *);
void *(*selectDriver)(void *);
int (*setCloneSector)(void *, void *);
template<unsigned Kind> bool onCarrierHit(void *car, int type, const void *dir, const void *from, const void *p,
                                          float damage, void *attacker, unsigned part, void *frame) {
    auto original = Kind == MML_ENGINE_TRAFFIC_HIT ? hitCar : hitRail;
    MmlTransportScope shot(Kind, car, type, dir, from, damage, attacker);
    return original(car, type, dir, from, p, damage, attacker, part, frame);
}
void onTrafficKill(void *car, void *model) {
    mml_engine_occupant(MML_ENGINE_TRAFFIC_HIT, car, model, nullptr);
    killTraffic(car, model);
}
void onRailKill(void *record, void *rail) {
    mml_engine_occupant(MML_ENGINE_RAIL_HIT, rail, record, nullptr);
    killRail(record, rail);
}
// This selection has a single native caller. A non-null model reaches
// SetFrameSector on the new duplicate before the entity gets the frame.
// Capture both addresses on that path only. No actor is retained by it.
struct DriverCopy { void *car, *model; };
thread_local DriverCopy copyingDriver;
void *onSelectDriver(void *car) {
    void *model = selectDriver(car);
    if (_ReturnAddress() == sites.transport.selected && owner == GetCurrentThreadId())
        copyingDriver = model ? DriverCopy{car, model} : DriverCopy{};
    return model;
}
int onCloneSector(void *scene, void *copy) {
    auto result = setCloneSector(scene, copy);
    if (_ReturnAddress() == sites.transport.cloned && owner == GetCurrentThreadId()) {
        auto source = copyingDriver;
        copyingDriver = {};
        if (copy && source.model) mml_engine_occupant(MML_ENGINE_TRAFFIC_HIT, source.car, source.model, copy);
    }
    return result;
}

// Capture only the Use_Actor invocation whose traffic conversion can be
// vetoed. Returning null at this call site takes the game's own abort path.
struct EntryAttempt {
    void *human, *car;
    int seat, alternate;
};
thread_local EntryAttempt *attemptingEntry;
void (*useActor)(void *, void *, int, int, int);
void *(*resolveCar)(void *);
bool (*slideSeat)(void *);
void (*finishEntry)(void *, bool);
struct ActionItem { uint16_t id, clipOut; int command, count; void *record; };
struct ActionList { ActionItem *begin, *end, *capacity; };
static_assert(sizeof(ActionItem) == 24 && offsetof(ActionItem, record) == 16);
void (*findChoices)(void *, const void *, const void *, ActionList *, void *);
void onUseActor(void *human, void *target, int how, int seat, int alternate) {
    EntryAttempt current{human, target, seat, alternate};
    auto *previous = attemptingEntry;
    attemptingEntry = how == 1 && owner == GetCurrentThreadId() ? &current : nullptr;
    __try { useActor(human, target, how, seat, alternate); }
    __finally { attemptingEntry = previous; }
}
void *onResolveCar(void *car) {
    void *resolved = resolveCar(car);
    auto *a = attemptingEntry;
    if (resolved && a && a->car == car && _ReturnAddress() == sites.entry.resolved &&
        sites.entry.notify(MML_ENGINE_CAR_RESOLVED, a->human, resolved, a->seat, a->alternate)) return nullptr;
    return resolved;
}
bool onSlideSeat(void *human) {
    if (owner == GetCurrentThreadId() && sites.entry.notify(MML_ENGINE_CAR_SLIDE, human, nullptr, 0, 0))
        return false;
    return slideSeat(human);
}
void onFinishEntry(void *human, bool entering) {
    if (owner == GetCurrentThreadId() &&
        sites.entry.notify(entering ? MML_ENGINE_CAR_ENTER : MML_ENGINE_CAR_LEAVE, human, nullptr, 0, 0)) return;
    finishEntry(human, entering);
}
void onFindChoices(void *registry, const void *pos, const void *dir, ActionList *items, void *sector) {
    findChoices(registry, pos, dir, items, sector);
    if (owner != GetCurrentThreadId() || !items || !items->begin) return;
    // FindNearObjects has already sorted by distance. Compact its POD
    // result in place, keeping order and allocation ownership unchanged.
    auto *begin = items->begin;
    auto *end = items->end;
    if (end < begin || end > items->capacity || end - begin > 65536) return;
    for (auto *i = begin; i < end; ) {
        if (i->id != 1 || i->command != 2015 || !i->record) { ++i; continue; }
        auto *record = i->record;
        void *car = nullptr;
        std::memcpy(&car, static_cast<unsigned char *>(record) + 0x28, sizeof car);
        bool veto = sites.entry.notify(MML_ENGINE_CAR_CHOICE, record, car, 0, 0) != 0;
        if (items->begin != begin || items->end != end || i->record != record) return;
        if (!veto) { ++i; continue; }
        std::memmove(i, i + 1, (end - i - 1) * sizeof *i);
        items->end = --end;
    }
}

// The flying pickup lives inside C_drop_in_weapon. ChangeState replaces it
// with a separately allocated record. SaveGameLoad inlines AddObject.
void (*addDrop)(void *, void *);
void (*eraseDrop)(void *, void *);
void (*clearDrops)(void *);
void (*changeDrop)(void *);
bool (*readDrops)(void *, void **);
bool changingDrop = false;

void onAddDrop(void *registry, void *record) {
    auto *caller = _ReturnAddress();
    addDrop(registry, record);
    const auto &d = sites.drops;
    if (owner != GetCurrentThreadId() || registry != d.registry()) return;
    if (caller == d.flightReturn) d.notify(MML_ENGINE_DROP_FLIGHT, record, 0);
    else if (changingDrop) d.notify(MML_ENGINE_DROP_SETTLED, record, 0);
}
void onEraseDrop(void *registry, void *record) {
    const auto &d = sites.drops;
    if (record && owner == GetCurrentThreadId() && registry == d.registry())
        d.notify(MML_ENGINE_DROP_ERASE, record, 0);
    eraseDrop(registry, record);
}
void onClearDrops(void *registry) {
    const auto &d = sites.drops;
    if (owner == GetCurrentThreadId() && registry == d.registry())
        d.notify(MML_ENGINE_DROP_CLEAR, nullptr, 0);
    clearDrops(registry);
}
void onChangeDrop(void *actor) {
    if (owner != GetCurrentThreadId()) return changeDrop(actor);
    auto notify = sites.drops.notify;
    const auto previous = notify(MML_ENGINE_DROP_BEGIN, actor, 0);
    const bool outer = changingDrop;
    changingDrop = true;
    changeDrop(actor);
    changingDrop = outer;
    notify(MML_ENGINE_DROP_END, nullptr, previous);
}
bool onReadDrops(void *registry, void **cursor) {
    const auto &d = sites.drops;
    if (owner != GetCurrentThreadId() || registry != d.registry()) return readDrops(registry, cursor);
    // Keep an index as the native vector may reallocate on any insertion.
    auto count = [&]() -> size_t {
        uintptr_t list[3]{};
        std::memcpy(list, registry, sizeof list);
        if (!list[0] || list[0] > list[1] || list[1] > list[2] || (list[1] - list[0]) % sizeof(void *)) return 0;
        return (list[1] - list[0]) / sizeof(void *);
    };
    const auto start = count();
    const auto result = readDrops(registry, cursor);
    const auto end = count();
    auto **records = *static_cast<void ***>(registry);
    for (auto k = start; k < end; ++k)
        d.notify(MML_ENGINE_DROP_RESTORED, records[k], 0);
    return result;
}

unsigned onMenu(void *menu, bool tick, bool flag) {
    if (owner == GetCurrentThreadId()) pacing::reset();
    if (menu && !tick && owner == GetCurrentThreadId() && tracking && !pending) {
        paused = true;
        sink.pause();
    }
    // Do_AB_OwnerNULL keeps the item vector on its stack. ExecuteMenu
    // deletes the menu, so borrow only the vector across that call.
    void *items = nullptr;
    if (menu && owner == GetCurrentThreadId() && sink.pick && _ReturnAddress() == sites.pickupReturn)
        std::memcpy(&items, static_cast<unsigned char *>(menu) + sites.pickupItems, sizeof items);
    unsigned result = executeMenu(menu, tick, flag);
    if (owner == GetCurrentThreadId()) pacing::reset();
    if (items) {
        uintptr_t list[2];
        std::memcpy(list, items, sizeof list);
        unsigned choice = result - 0xa9;
        void *record = nullptr;
        if (choice <= 100 && list[0] && list[1] > list[0] && (list[1] - list[0]) % 24 == 0 &&
            choice < (list[1] - list[0]) / 24) {
            const auto *item = reinterpret_cast<const unsigned char *>(list[0]) + 24 * choice;
            unsigned short id;
            std::memcpy(&id, item, sizeof id);
            if (id == 1) std::memcpy(&record, item + 16, sizeof record);
        }
        sink.pick(record);
    }
    return result;
}

void (*graphPresent)(void *);
void onGraphPresent(void *graph) {
    const auto &st = sites.lookup.startup;
    const void *from = _ReturnAddress();
    // Native Done and GarageGameDone submit their own wait text. Init
    // submits a separate cleared buffer before the actor state pass.
    // Keep the sound cleanup performed by IGraph::Present in every case.
    if (st.present && owner == GetCurrentThreadId() && !*sites.lookup.capture &&
        (from == st.wait || from == st.garage || (from == st.clear && transition.entry))) {
        if (from == st.clear) ++transition.clears;
        else ++transition.waits;
        return st.voices();
    }
    if (owner == GetCurrentThreadId()) {
        const auto &p = sites.pacing;
        const auto loop = from == p.gameDisplay || from == p.raceDisplay ? MML_PACE_GAME :
                          from == p.menuDisplay || from == p.creditsDisplay ? MML_PACE_MENU : 0u;
        if (pacing::present(loop, graph, graphPresent)) return;
    }
    graphPresent(graph);
}
// The art and draw hooks must agree even if the requesting mod unloads
// between them. Transition::begin snapshots the policy for this load.
bool hideProgress() {
    return sites.lookup.skipProgress && !(transition.entry && (activePolicy.disabled & MML_LOAD_HIDE_PROGRESS));
}
int (*createProgressArt)(void *);
int onProgressArt(void *screen) {
    const auto &s = sites.lookup;
    // GM_LoadProgress::OnCreate only populates the hidden artwork and
    // labels. Its base menu and bar already exist. Preserve titled
    // dialogs, capture, the bar updates, input, and native teardown.
    if (owner == GetCurrentThreadId() && screen && loadingNow && hideProgress() &&
        !*s.capture && !field<unsigned>(screen, 0x50)) {
        if (sink.loadTrace && (transition.audit || loadingNow->trace)) sink.loadTrace("progress artwork skipped");
        return 0;
    }
    return createProgressArt(screen);
}
void (*presentProgress)(void *);
void onProgress(void *screen) {
    const auto &lookup = sites.lookup;
    if (owner != GetCurrentThreadId()) return presentProgress(screen);
    if (transition.entry) ++transition.requested;
    // Present is purely a progress draw and optional capture.
    // Leave the previous frame visible until the game submits its own.
    if (hideProgress() && !*lookup.capture) {
        if (lookup.startup.voices) lookup.startup.voices();
        return;
    }
    const void *from = _ReturnAddress();
    bool boundary = true;
    for (auto *step : lookup.intermediate)
        if (from == step) { boundary = false; break; }
    if (*lookup.capture || load_lookup::paint(screen, boundary)) {
        if (transition.entry) ++transition.painted;
        presentProgress(screen);
    }
}
bool (*loadProgram)(void *, void **);
bool onProgram(void *program, void **data) {
    if (owner == GetCurrentThreadId() && loadingNow && sites.lookup.changes.complete())
        return loadProgram(program, data);
    load_lookup::Scope scope(sites.lookup.afterProgram, load_lookup::nativeLayout(), nullptr, 0xffff,
                             "script", sink.loadReport);
    return loadProgram(program, data);
}
load_lookup::Find originalFind;
int (*loadCache)(void *, void *, void *);
void (*loadCollision)(void *, void *, size_t, void *, void *);

void *findFrame(void *scene, const char *name, unsigned flags) {
    const void *from = _ReturnAddress();
    if (owner == GetCurrentThreadId() && startupTick && !loadingNow && from == sites.lookup.startup.afterFind)
        return startupTick->frames.find(scene, name, flags, originalFind, sites.lookup.startup.mode, true);
    if (owner == GetCurrentThreadId() && loadingNow && sites.lookup.changes.complete() &&
        (!load_lookup::Scope::active || load_lookup::Scope::active->caller != from))
        return loadingNow->frames.find(scene, name, flags, originalFind, loadingNow->mode,
                                        from == sites.lookup.afterProgram);
    return load_lookup::Scope::resolve(from, scene, name, flags, originalFind);
}
int onCache(void *reader, void *chunk, void *scene) {
    PhaseTime timing(&Load::blocks);
    if (owner == GetCurrentThreadId() && loadingNow) loadingNow->modelIndex.reset();
    load_lookup::Scope lookup(sites.lookup.afterCache, load_lookup::nativeLayout(), scene, 1, "cache", sink.loadReport);
    return loadCache(reader, chunk, scene);
}
void onCollision(void *reader, void *data, size_t size, void *scene, void *driver) {
    PhaseTime timing(&Load::collision);
    load_lookup::Scope lookup(sites.lookup.afterCollision, load_lookup::nativeLayout(), scene, 0x4ffff,
                              "collision", sink.loadReport);
    loadCollision(reader, data, size, scene, driver);
}

void onDraw(void *hud) {
    bool ours = owner == GetCurrentThreadId() && hud && hud == sites.hud && sink.draw;
    if (!ours || !sink.hideHud || !sink.hideHud()) drawAll(hud);
    if (ours) sink.draw();
}
const char *onText(void *db, unsigned id) {
    if (owner == GetCurrentThreadId()) if (auto *s = sink.text(id)) return s;
    return getText(db, id);
}
const char *onTextOrNull(void *db, unsigned id) {
    if (owner == GetCurrentThreadId()) if (auto *s = sink.text(id)) return s;
    return getTextOrNull(db, id);
}

int onKeyboard(void *graph) {
    int hr = keyboardUpdate(graph);
    if (owner == GetCurrentThreadId() && graph && *sites.graph == graph && hr >= 0)
        sink.keys(sites.keyboard);
    return hr;
}
int onMouse(void *graph) {
    int result = mouseUpdate(graph);
    if (owner == GetCurrentThreadId() && graph && *sites.graph == graph)
        sink.mouse(sites.mouse);
    return result;
}
void onControls(void *p, bool update) {
    controlsUpdate(p, update);
    if (owner == GetCurrentThreadId() && p == sites.controls) {
        if (entry.active && !update && _ReturnAddress() == sites.lookup.startup.entry.afterControls)
            ++entry.input;
        sink.actions();
    }
}

void *onSector(void *scene, const void *eye, void *hint) {
    if (owner == GetCurrentThreadId())
        if (void *sector = sink.sector(scene, eye)) return sector;
    return getSector(scene, eye, hint);
}

int selectSourceLod(void *object, float *squared) {
    auto &flags = field<unsigned>(object, 0xbc);
    const auto callbackBit = flags & 0x400u;
    flags &= ~0x400u;
    *squared = 0;
    __try { return selectLod(object, squared); }
    __finally { flags |= callbackBit; }
}

int onSelectLod(void *object, float *squared) {
    if (collectingSources && owner == GetCurrentThreadId()) {
        // Let the game select and prepare the actual buffers. A forced
        // return value would leave RenderFGroup reading an older level.
        savedLods.push_back({object, field<int>(object, 0x280), field<unsigned>(object, 0x21c) & 0x2000000u});
        return selectSourceLod(object, squared);
    }
    // All six native callers use a stack local, also consumed by fade.
    if (Hf1Auxiliary == 2 && owner == GetCurrentThreadId()) *squared = 0;
    return selectLod(object, squared);
}
void __cdecl orthoLens(void *camera, float halfX, float halfY, float nearZ, float farZ) {
    auto **table = *static_cast<void ***>(camera);
    using Scalar = void (*)(void *, float);
    reinterpret_cast<void (*)(void *, bool)>(table[25])(camera, true);
    reinterpret_cast<Scalar>(table[24])(camera, 1.f / halfX);
    reinterpret_cast<Scalar>(table[26])(camera, halfX / halfY);
    reinterpret_cast<void (*)(void *, float, float)>(table[22])(camera, nearZ, farZ);
    Hf1ShadowPlanes = static_cast<unsigned char *>(camera) + sites.views.shadow.layout.planes;
}
int auxiliaryRenderImpl(void *driver, void *scene, unsigned kind) {
    if (owner != GetCurrentThreadId() || renderDepth != 1 || Hf1Auxiliary || !driver || !scene) return -1;
    Pass pass{scene, true, true};
    Pass *previous = outer;
    Hf1Auxiliary = kind;
    outer = &pass;
    __try { return render(driver, scene); }
    __finally { outer = previous; Hf1Auxiliary = 0; }
}
int __stdcall auxiliaryRender(void *driver, void *scene) { return auxiliaryRenderImpl(driver, scene, 1); }
int __stdcall shadowRender(void *driver, void *scene) { return auxiliaryRenderImpl(driver, scene, 2); }
void (*updateWeather)(void *);
void onWeather(void *scene) {
    const auto &w = sites.pacing.motion.weather;
    if (owner != GetCurrentThreadId() || !outer || !outer->world || outer->scene != scene ||
        _ReturnAddress() != w.caller) return updateWeather(scene);
    motion::weather(w, scene, paused || Hf1Auxiliary != 0, updateWeather);
}
int onRender(void *driver, void *scene) {
    if (owner != GetCurrentThreadId() || !scene) return render(driver, scene);
    struct Guard {
        Guard() { ++renderDepth; }
        ~Guard() {
            if (!--renderDepth) {
                outer = nullptr;
                resumeClose();
            }
        }
    } guard;
    if (renderDepth != 1) return render(driver, scene);
    auto mission = static_cast<unsigned char *>(*sites.active);
    Pass frame{scene, mission && *reinterpret_cast<void **>(mission + sites.scene) == scene, false};
    const auto &st = sites.lookup.startup;
    const bool main = st.afterRender && _ReturnAddress() == st.afterRender;
    if (main) Hf1ShowFrame = 0;
    if (!sink.render(MML_RENDER_BEGIN, scene, frame.world)) return render(driver, scene);
    outer = &frame;
    const bool observe = main && frame.world && entry.active && entry.ticks && !pending && !loadingNow &&
                         !reading && mission == tracking && !*sites.lookup.capture;
    const bool show = observe && st.entry.early && !(activePolicy.disabled & MML_LOAD_PRESENT) &&
                      entry.input && field<int>(mission, st.hidden) > 0 &&
                      field<int>(mission, st.hidden) <= 10;
    int result;
    if (frame.world && st.entry.afterInitRender && _ReturnAddress() == st.entry.afterInitRender &&
        loadingNow && loadingNow->initializing && entry.active && !*sites.lookup.capture) {
        // C_game::Init mutes sound and renders once for the listener.
        // Keep the entire sound/callback pass at this undisplayed site.
        loading::HiddenVisuals scope(driver, 10, st.getState, st.setState);
        result = render(driver, scene);
    } else if (frame.world && main && !show && transition.tick && hiddenTick()) {
        const auto remaining = field<int>(mission, st.hidden);
        loading::HiddenVisuals scope(driver, remaining, st.getState, st.setState);
        if (scope.changed()) ++transition.reduced;
        result = render(driver, scene);
        if (st.firstFrame && st.timer && remaining == 1 && result >= 0 && current(mission) &&
            transition.entry && !transition.before) transition.lastHidden = mission;
    } else result = render(driver, scene);
    outer = nullptr;
    sink.render(MML_RENDER_END, scene, frame.world);
    if (observe && entry.active && result == 0 && current(mission) && tracking == mission) {
        // The first world frame and the first unlocked update always
        // reach Present. For intervening locked ticks only, the original
        // countdown can still discard a render if the last submission is
        // less than one engine interval old. Keep all ticks and rendering.
        const int remaining = field<int>(mission, st.hidden);
        const bool combine = show && st.entry.combineLocked && !(activePolicy.disabled & MML_LOAD_CLOCK) &&
            entry.frames && !entry.path &&
            entry.input >= entry.ticks && entry.locked.canCombine(remaining, entry.ticks,
                Entry::Clock::now() - entry.last) && playerStillLocked();
        if (combine) entry.locked.completed(remaining - 1, entry.ticks, false);
        Hf1ShowFrame = show && !combine;
        entry.geometry = frame.geometry;
        entry.ready = Hf1ShowFrame || remaining <= 0;
    }
    if (frame.world && transition.tick) transition.rendered = true;
    return result;
}

unsigned onCallback(unsigned stage, unsigned first, unsigned second) {
    if (owner == GetCurrentThreadId() && stage == 1 && renderDepth == 1 && outer && !outer->sent) {
        outer->sent = true;
        sink.render(MML_RENDER_WORLD, outer->scene, outer->world);
    }
    if (owner == GetCurrentThreadId() && stage == 2 && renderDepth == 1 && outer &&
        sink.render(MML_RENDER_UI_BEGIN, outer->scene, outer->world)) {
        const auto result = callback(stage, first, second);
        sink.render(MML_RENDER_UI_END, outer->scene, outer->world);
        return result;
    }
    return callback(stage, first, second);
}

using FaceFn = void (*)(void *, void *);
FaceFn face[4];
using CopyFn = void (*)(void *, unsigned char *, unsigned, int);
CopyFn copyPositions;
template<int Kind>
void onFace(void *visual, void *entry) {
    auto draw = face[Kind - 1];
    if (owner != GetCurrentThreadId() || renderDepth != 1 || !outer || !outer->world)
        return draw(visual, entry);
    const int action = sink.groupBegin(Kind, visual, entry);
    if (action == MML_GROUP_SKIP) return;
    // Count only non-skipped object and lightmapped geometry of the
    // primary world pass. A menu overlay or a shadow is not a scene.
    if constexpr (Kind == MML_GROUP_OBJECT || Kind == MML_GROUP_LIT) ++outer->geometry;
    if (action != MML_GROUP_OBSERVE) return draw(visual, entry);
    __try { draw(visual, entry); }
    __finally { sink.groupEnd(); }
}
void onCopyPositions(void *visual, unsigned char *dest, unsigned stride, int lod) {
    const bool main = owner == GetCurrentThreadId();
    if (main && sites.groups.gpuLod && sites.groups.gpuLod(visual, lod)) return;
    copyPositions(visual, dest, stride, lod);
    if (main && !collectingSources) sink.skinCopy(visual, dest, stride, lod);
}

void onFogProcess(unsigned char *dst, float *src, unsigned stride, unsigned count, void *light, int mode) {
    if (light && owner == GetCurrentThreadId() && renderDepth == 1 && outer && outer->world &&
        sink.vertexFog(dst, stride, count, mode)) return;
    fogProcess(dst, src, stride, count, light, mode);
}

bool onShoot(void *game, void *actor, Vec pos, Vec dir, float damage, int particle, void *frame, int count) {
    bool result = shoot(game, actor, pos, dir, damage, particle, frame, count);
    if (owner == GetCurrentThreadId()) {
        MmlEngineEffect event{MML_EFFECT_SHOT, actor, {}, {}, damage, 0, count};
        memcpy(event.pos, pos.v, sizeof event.pos);
        memcpy(event.dir, dir.v, sizeof event.dir);
        sink.effect(&event);
    }
    return result;
}
void onExplosion(void *game, void *actor, const float *pos, float range, float damage,
                 bool world, bool big, bool smoke, int sound) {
    explosion(game, actor, pos, range, damage, world, big, smoke, sound);
    if (owner == GetCurrentThreadId()) {
        MmlEngineEffect event{MML_EFFECT_EXPLOSION, actor, {}, {}, damage, range, 0};
        if (pos) memcpy(event.pos, pos, sizeof event.pos);
        sink.effect(&event);
    }
}
bool onCarExplosion(void *car, unsigned flags) {
    bool result = carExplosion(car, flags);
    if (owner == GetCurrentThreadId()) {
        MmlEngineEffect event{MML_EFFECT_CAR_EXPLODED, car};
        sink.effect(&event);
    }
    return result;
}

void *onHumanCtor(void *h) {
    auto *result = humanCtor(h);
    if (owner == GetCurrentThreadId() && result) sink.actor(result, 1);
    return result;
}
void onActorDtor(void *a) {
    if (owner == GetCurrentThreadId()) {
        if (loadingNow) loadingNow->savedCars.forget(a);
        sink.actor(a, 0);
    }
    actorDtor(a);
}
void *onDeletingDtor(void *a, unsigned flags) {
    if (owner == GetCurrentThreadId()) sink.actor(a, 0);
    return deleteActor(a, flags);
}
void onHumanMove(void *h, unsigned dt) {
    if (owner != GetCurrentThreadId()) return humanMove(h, dt);
    if (!sink.holdMotion(h, 0)) motion::move(h, dt, humanMove);
}
void onHumanJump(void *h) {
    if (owner != GetCurrentThreadId() || !sink.holdMotion(h, 1)) humanJump(h);
}
struct WalkerScope {
    void *token;
    WalkerScope(unsigned op, void *p) : token(owner == GetCurrentThreadId() ? sink.walkerBegin(op,p) : nullptr) {}
    ~WalkerScope() { if (token) sink.walkerEnd(token); }
};
void (*walkerTick)(void *, unsigned);
bool (*walkerContact)(void *, void *, const float *, const float *, const float *, float, void *);
bool (*walkerSweep)(void *, void *, Vec, Vec, float, float *, void **);
uintptr_t (*walkerSphere)(void *, const float *, const float *, float, float *, float *, unsigned, unsigned);

void onWalkerTick(void *e, unsigned ms) {
    WalkerScope scope(MML_WALKER_TICK,e);
    walkerTick(e,ms);
}
bool onWalkerContact(void *self, void *a, const float *v1, const float *v2, const float *v3, float f, void *model) {
    WalkerScope scope(MML_WALKER_CONTACT,model);
    return walkerContact(self,a,v1,v2,v3,f,model);
}
bool onWalkerSweep(void *self, void *a, Vec p, Vec d, float r, float *distance, void **target) {
    WalkerScope scope(MML_WALKER_SWEEP,nullptr);
    return walkerSweep(self,a,p,d,r,distance,target);
}
uintptr_t onWalkerSphere(void *self, const float *p, const float *d, float r, float *point, float *n, unsigned m, unsigned l) {
    const void *ret = _ReturnAddress();
    if (owner == GetCurrentThreadId() && (ret == sites.afterStep[0] || ret == sites.afterStep[1])) {
        Vec start, move;
        std::memcpy(&start,p,sizeof start);
        std::memcpy(&move,d,sizeof move);
        if (!sink.walkerStep(start.v,move.v)) return 0;
        return walkerSphere(self,start.v,move.v,r,point,n,m,l);
    }
    return walkerSphere(self,p,d,r,point,n,m,l);
}

void onPedHit(void *e, int type, const float *dir, unsigned part, void *attacker, float damage) {
    if (owner != GetCurrentThreadId() || !e) return pedHit(e, type, dir, part, attacker, damage);
    MmlEngineHit record{e, attacker, type, static_cast<int>(part), {}, {}, damage};
    if (dir) memcpy(record.dir, dir, sizeof record.dir);
    memcpy(record.pos, static_cast<unsigned char *>(e) + sites.pedPosition, sizeof record.pos);
    int status = sink.pedHit(&record, 0);
    if (status < 0) return;
    if (!status) return pedHit(e, type, dir, part, attacker, damage);
    pedHit(e, record.type, dir ? record.dir : nullptr, static_cast<unsigned>(record.part), record.attacker, record.damage);
    sink.pedHit(&record, 1);
}
bool onHit(void *h, int type, const float *dir, const float *pos, const float *normal,
           float damage, void *attacker, unsigned part, void *frame) {
    if (owner != GetCurrentThreadId())
        return hit(h, type, dir, pos, normal, damage, attacker, part, frame);
    MmlEngineHit event{h, attacker, type, static_cast<int>(part), {}, {}, damage};
    if (dir) memcpy(event.dir, dir, sizeof event.dir);
    if (pos) memcpy(event.pos, pos, sizeof event.pos);
    int status = sink.hit(&event, 0);
    if (status < 0) return false;
    if (!status) return hit(h, type, dir, pos, normal, damage, attacker, part, frame);
    bool result = hit(h, event.type, dir ? event.dir : nullptr, pos ? event.pos : nullptr, normal,
                      event.damage, event.attacker, static_cast<unsigned>(event.part), frame);
    sink.hit(&event, 1);
    return result;
}

template<typename F>
bool add(void *site, F detour, F *original) {
    return queueEntry(site, detour, original);
}
} // namespace

namespace sources {
Binding bound;
bool ready() noexcept {
    return renderReady() && fogReady() && sites.views.shadow.lod && sites.groups.object &&
           bound.helper && bound.scene && bound.vbUnlock && bound.vbManager && bound.ibUnlock && bound.ibManager;
}
void begin() noexcept {
    savedLods.clear();
    collectingSources = true;
}
void end() noexcept {
    collectingSources = false;
    for (auto it = savedLods.rbegin(); it != savedLods.rend(); ++it) {
        field<int>(it->visual, 0x280) = it->level;
        auto &flags = field<unsigned>(it->visual, 0x21c);
        flags = (flags & ~0x2000000u) | it->changed;
    }
    savedLods.clear();
}
void draw(unsigned kind, void *visual, void *group) {
    // Use the original group renderer without changing the displayed
    // world's geometry count or running motion or shader producers.
    if (collectingSources && kind >= 1 && kind <= 3) face[kind - 1](visual, group);
}
} // namespace sources

bool bindWindowClose(void *window) noexcept {
    return owner == GetCurrentThreadId() && sites.graphClose && sites.afterWindowClose && sites.uninit &&
           exitWindow.attach(static_cast<HWND>(window), sceneBusy);
}

void presented() noexcept {
    if (owner != GetCurrentThreadId()) return;
    resumeClose();
    const auto submitted = (entry.ready || transition.entry) ? Transition::Clock::now() : Transition::Clock::time_point{};
    if (entry.ready) {
        entry.submit(submitted);
        const auto &st = sites.lookup.startup;
        if (st.entry.playerLock && !(activePolicy.disabled & MML_LOAD_CLOCK) && Hf1ShowFrame && !entry.path &&
            entry.input >= entry.ticks && current(tracking) && !paused && !*sites.lookup.capture)
            entry.locked.completed(field<int>(tracking, st.hidden), entry.ticks);
        if (entry.frames == 1 && entry.audit && lighting.queued) {
            char line[96];
            std::snprintf(line, sizeof line, "first lighting %u queued %zu pending", lighting.queued, lighting.pending.size());
            sink.loadTrace(line);
        }
        // A cutscene can release the player well after the first 12
        // submissions. The public measurement also works without tracing.
        if (entry.frames >= 12 && !entry.blocks.running && entry.path)
            entry.active = false;
    }
    if (!lighting.pending.empty() && !transition.entry && !menuScene && !paused &&
        current(tracking) && !loadingNow && !pending && !reading && !startupTick && !*sites.lookup.capture)
        pumpLights();
    if (entry.frames && !lighting.reported && lighting.queued) reportLights();
    if (stock.release && !transition.entry && current(tracking) && !loadingNow && !pending && !reading &&
        !startupTick && !*sites.lookup.capture && (menuScene || paused || entry.frames >= 12))
        prepareStock(menuScene || paused);
    if (sites.lookup.props.complete() && lighting.pending.empty() && !entry.blocks.running &&
        (!transition.entry || transition.before) &&
        current(tracking) && !loadingNow && !pending && !reading && !startupTick && !hiddenTick()) {
        if (textureChange) props.stop(&sink, "foreign texture change");
        else if (!(host::loading::service.policy.disabled & MML_LOAD_MODELS))
            props.pump(sites, sink, modelOpen, menuScene || paused);
    }
    if (!transition.entry) {
        if (transition.reuse && !loadingNow && !pending && !startupTick && (paused || !startupCountdown()))
            transition.releaseNames();
        return;
    }
    // Sample before logging and cleanup. Menu-only scenes such as the
    // showroom submit a frame without a gameplay tick. Keep both metrics.
    const double ms = std::chrono::duration<double, std::milli>(submitted - transition.start).count();
    if (!transition.before && sink.loadTrace && hideProgress() &&
        sites.lookup.capture && !*sites.lookup.capture) {
        char line[96];
        std::snprintf(line, sizeof line, "first submission %s %.3f ms", transition.entry, ms);
        sink.loadTrace(line);
    }
    if (!transition.rendered) {
        if (!loadingNow && !pending && !reading) transition.releaseNames();
        ++transition.before;
        return;
    }
    // Do not pay for rebuilding a city-wide name index on every tick.
    // Keep only this scratch state. Frame pacing and the entry timer
    // end at the first real submission.
    const bool retain = transition.reuse && sites.lookup.startup.entry.early && entry.active &&
        entry.frames && !paused && startupCountdown();
    if (!retain) transition.releaseNames();
    if (!transition.audit) { transition = {}; transition.reuse = retain; return; }
    char msg[208];
    if (transition.copied) {
        std::snprintf(msg, sizeof msg, "block copies %u registered %u inherited %u mismatches %u",
                      transition.copied, transition.named, transition.inherited, transition.nameErrors);
        sink.loadTrace(msg);
    }
    std::snprintf(msg, sizeof msg, "transition %s %.3f ms progress %u painted %u earlier presents %u waits %u clears %u timers %u pacing %u reduced %u first %u",
                  transition.entry, ms, transition.requested, transition.painted, transition.before,
                  transition.waits, transition.clears, transition.timers, transition.savedMs, transition.reduced, transition.firstSaved);
    transition = {};
    transition.reuse = retain;
    sink.loadTrace(msg);
    if (sites.lookup.startup.duplicate) {
        reportVoices("presented");
        voiceCheck = 181;
    }
}

void sync() {
    if (owner != GetCurrentThreadId() || pending) return;
    void *mission = *sites.active;
    if (tracking != mission || (mission && !static_cast<const unsigned char *>(mission)[sites.opened])) finish();
    // First Present can come after the 00menu mission was opened.
    if (!mission || tracking) return;
    const auto *bytes = static_cast<const unsigned char *>(mission);
    if (bytes[sites.opened]) begin(mission, *reinterpret_cast<const char *const *>(bytes + sites.name));
}

int compileProgram(void *p, char *source, int *offset, int *length, void (*init)(void *)) {
    if (!p || !source || !init || owner != GetCurrentThreadId()) return 1;
    Compilation *previous = compiling;
    Compilation current{p, -1, -1};
    compiling = &current;
    __try { init(p); }
    __finally { compiling = previous; }
    if (current.failed < 0) return 0;
    const char *begin = source;
    for (int i = 0; i < current.failed; ++i) {
        const auto *newline = strchr(begin, '\n');
        if (!newline) break;
        begin = newline + 1;
    }
    *offset = static_cast<int>(begin - source);
    *length = static_cast<int>(strcspn(begin, "\r\n"));
    return 1;
}

static void loadingSnapshot(MmlLoadingState &s) {
    s.active_disabled = activePolicy.disabled & ~(MML_LOAD_MODELS | MML_LOAD_STOCK);
    s.active_disabled |= s.policy.disabled & (MML_LOAD_MODELS | MML_LOAD_STOCK);
    if (sink.inventory) sink.inventory(s);
    props.snapshot(s);
    s.stock = stock.stocked;
    s.models_used = loadStats.models_used;
    s.actors_used = loadStats.actors_used;
    s.textures_used = loadStats.textures_used;
    s.allocations_used = loadStats.allocations_used;
    s.placements_used = loadStats.placements_used;
    s.templates_used = loadStats.templates_used;
    s.commands_used = loadStats.commands_used;
    s.marks_saved = loadStats.marks_saved;
    s.first_tick = loadStats.first_tick;
    s.first_ms = loadStats.first_ms;
    s.control_tick = loadStats.control_tick;
    s.control_ms = loadStats.control_ms;
    s.controlled_frame_ms = loadStats.controlled_frame_ms;
    s.frames = entry.frames;
    s.locked_ticks = entry.locked.calls;
    s.combined = entry.locked.coalesced;
    s.blocks_initial = entry.blocks.initial;
    s.blocks_loaded = entry.blocks.accepted;
    s.blocks_pending = entry.blocks.pending;
    s.block_batches = entry.blocks.batches;
    s.lights_queued = lighting.queued;
    s.lights_pending = static_cast<unsigned>(lighting.pending.size());
    s.lights_loaded = lighting.loaded;
    s.lights_retired = lighting.discarded;
    s.lights_failed = lighting.failed;
}

bool install(const Sites &addresses, Sink callbacks) {
    if (owner || !addresses.active || !callbacks.begin || !callbacks.end || !callbacks.update ||
        !callbacks.pause || MH_Initialize() != MH_OK) return false;
    sites = addresses;
    sink = callbacks;
    const auto &life = sites.lifetime;
    const auto &c = sites.lookup.changes;
    const auto &search = sites.lookup.search;
    const auto &settle = sites.lookup.settle;
    const auto &ai = sites.ai;
    const auto &st = sites.lookup.startup;
    Hf1AfterDuplicate = st.duplicate ? static_cast<unsigned char *>(st.duplicate) + 6 : nullptr;
    const auto &e = st.entry;
    Hf1TestFrame = e.complete() ? static_cast<unsigned char *>(e.presentSkip) + 12 : nullptr;
    const auto &lm = e.lighting;
    const auto &vb = e.buffers;
    const auto &ib = e.indices;
    const auto &sectors = e.sectors;
    Hf1AddMiss = sectors.addMiss;
    Hf1AddFound = sectors.addFound;
    Hf1RemoveMiss = sectors.removeMiss;
    Hf1RemoveFound = sectors.removeFound;
    Hf1PopMiss = sectors.popMiss;
    Hf1PopLast = sectors.popLast;
    Hf1PopMiddle = sectors.popMiddle;
    const auto &skids = e.skids;
    Hf1TemplateStore = e.templates.complete() ? static_cast<unsigned char *>(e.templates.insert) + 28 : nullptr;
    Hf1SkidDone = skids.complete() ? static_cast<unsigned char *>(skids.loop) + 13 : nullptr;
    Hf1VertexFirst = vb.first;
    Hf1VertexNew = vb.create;
    Hf1IndexFirst = ib.first;
    Hf1IndexNew = ib.create;
    Hf1AfterLight = lm.complete() ? static_cast<unsigned char *>(lm.call) + 6 : nullptr;
    const auto &samples = sites.lookup.samples;
    Hf1SampleFinish = samples.finish;
    Hf1BulletReturn = sites.bullets.result;
    Hf1PartReturn = sites.bullets.partResult;
    Hf1SupportPass = sites.support.pass;
    const auto &prop = sites.lookup.props;
    const auto &actors = sites.lookup.actors;
    static_assert(sizeof Hf1ActorCalls == sizeof actors.calls);
    std::memcpy(Hf1ActorCalls, actors.calls, sizeof Hf1ActorCalls);
    Hf1TrafficLocal = actors.trafficLocal;
    Hf1ChangeAfter = sink.scenery && sites.lookup.sceneFrame ? e.changeCreate : nullptr;
    const auto &placements = sites.lookup.placements;
    Hf1PropCreated = prop.complete() ? static_cast<unsigned char *>(prop.create) + 14 : nullptr;
    Hf1SceneCreated = sites.lookup.sceneFrame ? static_cast<unsigned char *>(sites.lookup.sceneFrame) + 8 : nullptr;
    Hf1FirstPoint = ai.firstPoint;
    Hf1SecondPoint = ai.secondPoint;
    Hf1CrouchResult = ai.crouchResult;
    Hf1NormalResult = ai.normalResult;
    Hf1CacheHit = reinterpret_cast<void (*)()>(search.hit);
    Hf1CacheMiss = reinterpret_cast<void (*)()>(search.miss);
    const auto &sources = sites.lookup.sources;
    Hf1SourceHit = reinterpret_cast<void (*)()>(sources.hit);
    Hf1SourceMiss = reinterpret_cast<void (*)()>(sources.miss);
    const auto &textures = sites.lookup.textures;
    Hf1TextureHit = reinterpret_cast<void (*)()>(textures.hit);
    Hf1TextureMiss = reinterpret_cast<void (*)()>(textures.miss);
    const auto &groups = sites.groups;
    const auto &views = sites.views;
    Hf1AfterAudio = views.afterAudio;
    Hf1NextVisual = views.next;
    Hf1InCallback = views.callback;
    const auto &shadow = views.shadow;
    Hf1CullFlags = shadow.flags;
    Hf1CullNormals = shadow.normals;
    Hf1CullDistances = shadow.distances;
    // Optional converter. A conflicting hook must not take the other
    // loading services away from a compatible game.
    if (textures.complete() && sites.lookup.textureTable && sites.lookup.textureClose &&
        sites.lookup.pixelWriter && !add(sites.lookup.pixelWriter, onWritePixels, &writePixels)) {
        if (sink.loadTrace) sink.loadTrace("dither hook unavailable, keeping the native converter");
    }
    if (!add(sites.open, onOpen, &openMission) || !add(sites.close, onClose, &closeMission) ||
        !add(sites.tick, onTick, &tickMission) || !add(sites.menu, onMenu, &executeMenu) ||
        (sites.bullets.cast && (!add(sites.bullets.cast, Hf1BulletGate, &Hf1BulletOriginal) ||
            !add(sites.bullets.terminal, Hf1TerminalGate, &Hf1TerminalOriginal) ||
            !add(sites.bullets.part, Hf1PartGate, &Hf1PartOriginal))) ||
        (sites.bodyUpdate && !add(sites.bodyUpdate, onBodyUpdate, &bodyUpdate)) ||
        (sites.support.usable && (!add(sites.support.usable, onUsable, &usable) ||
            !add(sites.support.wheels, Hf1SupportGate, &Hf1SupportOriginal))) ||
        (sites.animals.ai && (!add(sites.animals.ai, onDogAi, &dogAi) ||
            !add(sites.animals.hit, onDogHit, &dogHit))) ||
        (sites.transport.car && (!add(sites.transport.car, onCarrierHit<MML_ENGINE_TRAFFIC_HIT>, &hitCar) ||
            !add(sites.transport.rail, onCarrierHit<MML_ENGINE_RAIL_HIT>, &hitRail) ||
            !add(sites.transport.trafficKill, onTrafficKill, &killTraffic) ||
            !add(sites.transport.railKill, onRailKill, &killRail) ||
            !add(sites.transport.select, onSelectDriver, &selectDriver) ||
            !add(sites.transport.sector, onCloneSector, &setCloneSector))) ||
        (sites.entry.notify && (!sites.entry.resolved || !add(sites.entry.use, onUseActor, &useActor) ||
             !add(sites.entry.resolve, onResolveCar, &resolveCar) || !add(sites.entry.slide, onSlideSeat, &slideSeat) ||
             !add(sites.entry.finish, onFinishEntry, &finishEntry) || !add(sites.entry.choices, onFindChoices, &findChoices))) ||
        (sites.drops.notify && (!sites.drops.registry || !sites.drops.flightReturn ||
             !add(sites.drops.add, onAddDrop, &addDrop) || !add(sites.drops.erase, onEraseDrop, &eraseDrop) ||
             !add(sites.drops.clear, onClearDrops, &clearDrops) || !add(sites.drops.state, onChangeDrop, &changeDrop) ||
             !add(sites.drops.read, onReadDrops, &readDrops))) ||
        (!ai.empty() && (!ai.complete() ||
            !add(ai.first, Hf1FirstWaypoint, &Hf1FirstOriginal) ||
            !add(ai.second, Hf1SecondWaypoint, &Hf1SecondOriginal) ||
            !add(ai.crouch, Hf1CrouchAim, &Hf1CrouchOriginal) ||
            !add(ai.normal, Hf1NormalAim, &Hf1NormalOriginal))) ||
        (sites.lookup.progress && !add(sites.lookup.progress, onProgress, &presentProgress)) ||
        (sites.lookup.progress && sites.lookup.capture && e.progressArt &&
            !add(e.progressArt, onProgressArt, &createProgressArt)) ||
        (st.present && (!sites.lookup.capture || !st.voices || !st.wait || !st.garage || !st.clear)) ||
        (st.timer && (!st.afterTimer || !st.hidden)) ||
        (sites.pacing.timer && (!sites.pacing.complete() || !sites.graph || !sites.menu ||
            (st.timer && sites.pacing.timer != st.timer) || (st.present && sites.pacing.present != st.present))) ||
        (sites.pacing.motion.movement && (!sites.humanMove || !motion::install(sites.pacing.motion) ||
            !add(sites.pacing.motion.weather.update, onWeather, &updateWeather))) ||
        ((st.present || sites.pacing.present) &&
            !add(st.present ? st.present : sites.pacing.present, onGraphPresent, &graphPresent)) ||
        ((st.timer || sites.pacing.timer) && !add(st.timer ? st.timer : sites.pacing.timer, onTimer, &graphTimer)) ||
        (e.sequence && (!e.afterSequence || !sink.props || !sites.lookup.capture ||
            !add(e.sequence, onSequence, &loadSequence))) ||
        (e.templates.complete() && (!prop.complete() || !st.getState || !sites.lookup.capture ||
            !add(e.templates.insert, Hf1TemplateGate, &Hf1TemplateOriginal))) ||
        (e.entityDecode && (!sites.scripts.decode || !sites.lookup.capture ||
            !add(e.entityDecode, command<true>, &decodeEntity))) ||
        (e.stock && (!sites.lookup.capture || !sameHeap(e) ||
            !add(e.gameMalloc, onAllocate<0>, &allocateObject[0]) ||
            !add(e.engineMalloc, onAllocate<1>, &allocateObject[1]))) ||
        (e.traversal.complete() && (!sites.lookup.capture || !add(e.traversal.frames, onEnumerate, &enumerateFrames))) ||
        (e.grant && (!sites.lookup.capture || !add(e.grant, onGrant, &grantFaces))) ||
        (e.scene.complete() && (!sites.lookup.capture || !add(e.scene.open, onOpenBin, &openBin) ||
            !add(e.scene.slot, onFrameSlot, &frameSlot) || !add(e.scene.collect, onCollectFrame, &collectFrame) ||
            !add(e.scene.omni, Hf1OmniGate, &Hf1OmniOriginal))) ||
        (sectors.complete() && (!add(sectors.add, Hf1AddSoundGate, &Hf1AddSoundOriginal) ||
            !add(sectors.remove, Hf1RemoveSoundGate, &Hf1RemoveSoundOriginal) ||
            !add(sectors.pop, Hf1PopSoundGate, &Hf1PopSoundOriginal))) ||
        (skids.complete() && (!prop.complete() || !sites.lookup.capture ||
            !add(skids.loop, Hf1SkidGate, &Hf1SkidOriginal) || !add(skids.mark, onSkid, &nativeMark))) ||
        (vb.complete() && (!sites.lookup.capture || !add(vb.scan, Hf1VertexGate, &Hf1VertexOriginal) ||
            !add(vb.destroy, onDestroyBuffer, &destroyBuffer))) ||
        (ib.complete() && (!sites.lookup.capture || !add(ib.scan, Hf1IndexGate, &Hf1IndexOriginal) ||
            !add(ib.destroy, onDestroyIndexBuffer, &destroyIndexBuffer))) ||
        (lm.complete() && (!life.frame || !life.destroy || !life.deleting || !sink.light || !e.complete() ||
            !add(lm.call, Hf1LightGate, &Hf1LightOriginal) || !add(lm.read, onLightRead, &lightRead) ||
            !add(lm.clear, onLightClear, &lightClear) || !add(lm.copy, onLightCopy, &lightCopy))) ||
        (e.complete() && (!sites.lookup.capture || !st.hidden || !st.afterRender || !sites.controlsUpdate ||
            !add(e.walk, onPlayerStep<0>, &playerSteps[0]) || !add(e.drive, onPlayerStep<1>, &playerSteps[1]) ||
            !add(e.passenger, onPlayerStep<2>, &playerSteps[2]) ||
            (e.early && !add(e.presentSkip, Hf1PresentGate, &Hf1PresentOriginal)) ||
            (e.stream && (!add(e.blockTick, onBlockTick, &blockTick) || !add(e.blockRange, onBlockRange, &blockRange))))) ||
        (st.duplicate && (!sites.lookup.capture || !add(st.duplicate, Hf1DuplicateGate, &Hf1DuplicateOriginal))) ||
        (samples.create && (!sites.lookup.capture || !sink.sample || !samples.finish || !samples.caller ||
            !add(samples.create, Hf1SampleGate, &Hf1SampleOriginal))) ||
        (sources.complete() && (!sites.lookup.capture || !add(sources.scan, Hf1SourceScan, &Hf1SourceOriginal) ||
            (load_lookup::mode() == load_lookup::Mode::Verify &&
             (!add(sources.hit, Hf1SourceVerifyHit, &Hf1SourceHit) ||
              !add(sources.miss, Hf1SourceVerifyMiss, &Hf1SourceMiss))))) ||
        (sites.lookup.modelSlot && !add(sites.lookup.modelSlot, onOpenModel, &openModel)) ||
        (sites.lookup.blockDuplicate && (!c.complete() || !prop.complete() || !st.getState || !st.setState ||
             !sites.lookup.afterBlockDuplicate || !add(sites.lookup.blockDuplicate, onBlockDuplicate, &modelDuplicate))) ||
        (actors.create && (!sites.lookup.capture || !search.complete() || !add(actors.create, Hf1ActorGate, &Hf1ActorOriginal))) ||
        (sites.lookup.sceneFrame && (!sink.scenery || !sites.lookup.capture || !search.complete() ||
            !add(sites.lookup.sceneFrame, Hf1SceneGate, &Hf1SceneOriginal))) ||
        (placements.complete() && (!sites.lookup.capture || !sink.block || !sites.lookup.modelSlot ||
            !add(placements.begin, Hf1PlacementGate, &Hf1PlacementOriginal) ||
            !add(placements.finish, Hf1PlacementCompare, &Hf1PlacementCommit))) ||
        (sites.graphClose && !add(sites.graphClose, onGraphClose, &graphClose)) ||
        (prop.complete() && (!sites.graphClose || !sites.lookup.capture || !sink.props || !sink.textureSource ||
            !add(prop.create, Hf1PropGate, &Hf1PropOriginal) || !add(prop.open, onModelLoad, &modelOpen) ||
            !add(prop.close, onDriverClose, &driverClose))) ||
        (sites.lookup.gameInit && !add(sites.lookup.gameInit, onInit, &gameInit)) ||
        (sites.lookup.diff && !add(sites.lookup.diff, onDiff, &loadDiff)) ||
        (sites.lookup.soundOpen && !add(sites.lookup.soundOpen, onOpenVoice, &openVoice)) ||
        (c.complete() && sites.lookup.child && sites.lookup.afterChild &&
         !add(sites.lookup.child, onGetChild, &getChild)) ||
        (settle.complete() && (!add(settle.add, onMissionAdd, &missionAdd) ||
                              !add(settle.calm, onCalm, &calmVehicle) ||
                              !add(settle.tick, onVehicleTick, &vehicleTick))) ||
        (textures.complete() && sites.lookup.textureTable && sites.lookup.textureClose &&
            (!add(sites.lookup.textureClose, onCloseTexture, &closeTexture) ||
             (sites.lookup.textureLock && !add(sites.lookup.textureLock, onLockTexture, &lockTexture)) ||
             !add(textures.scan, Hf1TextureScan, &Hf1TextureOriginal) ||
             (load_lookup::mode() == load_lookup::Mode::Verify &&
              (!add(textures.hit, Hf1TextureVerifyHit, &Hf1TextureHit) ||
               !add(textures.miss, Hf1TextureVerifyMiss, &Hf1TextureMiss))))) ||
        (search.complete() && (!add(search.scan, Hf1CacheScan, &Hf1ScanOriginal) ||
            (load_lookup::mode() == load_lookup::Mode::Verify &&
             (!add(search.hit, Hf1VerifyHit, &Hf1CacheHit) || !add(search.miss, Hf1VerifyMiss, &Hf1CacheMiss))))) ||
        (c.complete() && (!life.frame || !sites.lookup.find || !add(c.link, onLink, &linkFrame) ||
            !add(c.unlink, onUnlink, &unlinkFrame) || !add(c.name, onName, &setFrameName) ||
            !add(c.model, onModelName, &setModelName) || !add(c.reset, onResetName, &resetName) ||
            !add(c.copy, onCopyFrame, &copyFrame) || !add(c.image, onReadImage, &readImage))) ||
        (sites.lookup.find && (!sites.lookup.cache || !sites.lookup.collision || !sites.lookup.afterCache ||
            !sites.lookup.afterCollision || !sites.lookup.program || !sites.lookup.afterProgram ||
            !add(sites.lookup.program, onProgram, &loadProgram) || !add(sites.lookup.find, findFrame, &originalFind) ||
            !add(sites.lookup.cache, onCache, &loadCache) || !add(sites.lookup.collision, onCollision, &loadCollision))) ||
        ((life.frame || life.mesh || life.level || life.destroy || life.deleting) &&
            (!life.frame || !life.mesh || !life.level || !life.destroy || !life.deleting || !sink.release ||
             !add(life.frame, onFrameRelease, &releaseFrame) || !add(life.mesh, onMeshRelease, &releaseMesh) ||
             !add(life.level, onLevelRelease, &releaseLevel) ||
             !add(life.destroy, onFrameDestroy, &destroyFrame) || !add(life.deleting, onFrameDelete, &deleteFrame))) ||
        ((sites.ships.init || sites.ships.done) && (!life.frame || !sites.ships.table || !sites.ships.soundMethods ||
            !sites.ships.init || !sites.ships.done || !add(sites.ships.init, onBridgeInit, &bridgeInit) ||
            !add(sites.ships.done, onBridgeDone, &bridgeDone))) ||
        ((sites.humanMove || sites.humanJump) &&
            (!sites.humanMove || !sites.humanJump || !sink.holdMotion ||
             !add(sites.humanMove, onHumanMove, &humanMove) || !add(sites.humanJump, onHumanJump, &humanJump))) ||
        ((sites.walkerTick || sites.walkerContact || sites.walkerSweep || sites.walkerSphere) &&
            (!sites.walkerTick || !sites.walkerContact || !sites.walkerSweep || !sites.walkerSphere ||
             !sites.afterStep[0] || !sites.afterStep[1] || !sink.walkerBegin || !sink.walkerEnd || !sink.walkerStep ||
             !add(sites.walkerTick, onWalkerTick, &walkerTick) ||
             !add(sites.walkerContact, onWalkerContact, &walkerContact) ||
             !add(sites.walkerSweep, onWalkerSweep, &walkerSweep) ||
             !add(sites.walkerSphere, onWalkerSphere, &walkerSphere))) ||
        (sites.pedHit && (!sites.pedPosition || !sink.pedHit || !add(sites.pedHit, onPedHit, &pedHit))) ||
        ((sites.scripts.decode || sites.scripts.params || sites.scripts.next || sites.scripts.afterAdvance) &&
            (!sites.scripts.decode || !sites.scripts.params || !sites.scripts.next || !sites.scripts.afterAdvance ||
             !sink.debugName || !sink.debugParams || !sink.debugExecute ||
             !add(sites.scripts.decode, onDecode, &decodeInstruction) ||
             !add(sites.scripts.params, onParams, &decodeParams) || !add(sites.scripts.next, onNext, &nextCommand))) ||
        (sites.vehicle && (!sink.vehicle || !add(sites.vehicle, onVehicle, &vehicleEngine))) ||
        (sites.move && (!sink.moveBegin || !sink.moveEnd || !add(sites.move, onSolve, &solve))) ||
        (sites.contact && (!sink.contact || !add(sites.contact, onContact, &collision))) ||
        ((sites.getText || sites.getTextOrNull) &&
            (!sites.getText || !sites.getTextOrNull || !sink.text ||
             !add(sites.getText, onText, &getText) || !add(sites.getTextOrNull, onTextOrNull, &getTextOrNull))) ||
        (sites.drawAll && (!sites.hud || !sink.draw || !add(sites.drawAll, onDraw, &drawAll))) ||
        ((sites.render || sites.sceneCallback) && (!sites.render || !sites.sceneCallback || !sites.scene ||
         !sink.render || !add(sites.render, onRender, &render) || !add(sites.sceneCallback, onCallback, &callback))) ||
        ((groups.object || groups.lit || groups.billboard || groups.shadow || groups.copy) &&
         (!groups.object || !groups.lit || !groups.billboard || !groups.shadow || !groups.copy ||
          !sites.render || !sink.groupBegin || !sink.groupEnd || !sink.skinCopy ||
          !add(groups.object, onFace<MML_GROUP_OBJECT>, &face[0]) ||
          !add(groups.lit, onFace<MML_GROUP_LIT>, &face[1]) ||
          !add(groups.billboard, onFace<MML_GROUP_BILLBOARD>, &face[2]) ||
          !add(groups.shadow, onFace<MML_GROUP_SHADOW>, &face[3]) ||
          !add(groups.copy, onCopyPositions, &copyPositions))) ||
        (views.audio && (!sites.render || !views.afterAudio || !views.lens || !views.next || !views.callback ||
         !add(views.audio, Hf1ViewAudio, &Hf1OriginalAudio) || !add(views.lens, Hf1ViewLens, &Hf1OriginalLens))) ||
        (shadow.lod && (!views.audio || !shadow.dispatch || !shadow.flags || !shadow.normals || !shadow.distances ||
                        !add(shadow.lod, onSelectLod, &selectLod) || !add(shadow.dispatch, Hf1ViewCull, &Hf1OriginalCull))) ||
        (sites.fogProcess && (!sink.vertexFog || !add(sites.fogProcess, onFogProcess, &fogProcess))) ||
        (sites.getSector && (!sites.render || !sink.sector || !add(sites.getSector, onSector, &getSector))) ||
        (sites.keyboardUpdate && (!sink.keys || !sites.keyboard || !sites.graph ||
            !add(sites.keyboardUpdate, onKeyboard, &keyboardUpdate))) ||
        (sites.mouseUpdate && (!sink.mouse || !sites.mouse || !sites.graph ||
            !add(sites.mouseUpdate, onMouse, &mouseUpdate))) ||
        (sites.controlsUpdate && (!sink.actions || !sites.controls ||
            !add(sites.controlsUpdate, onControls, &controlsUpdate))) ||
        ((sites.humanCtor || sites.actorDtor || sites.deleteActor || sites.hit) &&
            (!sites.humanCtor || !sites.actorDtor || !sites.deleteActor || !sites.hit || !sink.hit || !sink.actor ||
             !add(sites.humanCtor, onHumanCtor, &humanCtor) || !add(sites.actorDtor, onActorDtor, &actorDtor) ||
             !add(sites.deleteActor, onDeletingDtor, &deleteActor) || !add(sites.hit, onHit, &hit))) ||
        ((sites.shoot || sites.explosion || sites.carExplosion) &&
            (!sites.shoot || !sites.explosion || !sites.carExplosion || !sink.effect ||
             !add(sites.shoot, onShoot, &shoot) || !add(sites.explosion, onExplosion, &explosion) ||
             !add(sites.carExplosion, onCarExplosion, &carExplosion))) ||
        ((sites.segments.read || sites.segments.afterActor || sites.segments.afterCorner) &&
            (!sites.segments.read || !sites.segments.afterActor || !sites.segments.afterCorner ||
             sites.segments.afterActor == sites.segments.afterCorner ||
             !add(sites.segments.read, onGameRead, &gameRead))) ||
        ((sites.saves.guid || sites.saves.inventory || sites.saves.resolve || sites.saves.state) &&
            (!sites.saves.manager || !sites.saves.afterGuid || !sites.saves.actorHead ||
             !sites.saves.afterState || !sites.saves.stateSize || !add(sites.saves.state, onState, &readState) ||
             !sites.saves.playerNumber || !add(sites.saves.resolve, onResolve, &resolveGuid) ||
             !add(sites.saves.guid, onGuid, &readGuid) ||
             !add(sites.saves.inventory, onInventory, &readInventory))) ||
        (sites.saves.manager && (!sink.saveEvent || !sites.saves.alternate ||
            !add(sites.saves.save, onSave, &saveGame) || !add(sites.saves.load, onLoad, &loadGame) ||
            !add(sites.saves.start, onNew, &newGame) || !add(sites.saves.remove, onDelete, &deleteProfile) ||
            !add(sites.saves.quick, onQuick, &quickGame))) ||
        MH_ApplyQueued() != MH_OK || !pathStores(sites, true)) {
        releaseEntries();
        stock.reset();
        return false;
    }
    owner = GetCurrentThreadId();
    pacing::start(sites.pacing);
    auditPixels = load_lookup::mode() == load_lookup::Mode::Verify || GetEnvironmentVariableW(L"MML_HF1_CHECK_PIXELS", nullptr, 0);
    nativePixels = GetEnvironmentVariableW(L"MML_HF1_NATIVE_PIXELS", nullptr, 0) != 0;
    if (e.complete() && st.mode == load_lookup::Mode::Fast) {
        auto &service = host::loading::service;
        service.snapshot = loadingSnapshot;
        service.read = sink.residentRead;
        if (e.stream) service.supported |= MML_LOAD_BLOCKS;
        if (lm.complete()) service.supported |= MML_LOAD_LIGHTMAPS;
        if (sites.lookup.props.complete() && sink.props) {
            service.supported |= MML_LOAD_MODELS;
            service.model = [](uint32_t i, MmlLoadingModel &out) { return props.model(i, out); };
            service.prioritize = [](const char *name) { return props.prioritize(name); };
        }
        if (e.stock) service.supported |= MML_LOAD_STOCK;
        if (sites.lookup.skipProgress && sites.lookup.progress && sites.lookup.capture)
            service.supported |= MML_LOAD_HIDE_PROGRESS;
        if (e.early) service.supported |= MML_LOAD_PRESENT;
        if (e.playerLock && e.early) service.supported |= MML_LOAD_CLOCK;
        if (sites.lookup.placements.complete()) service.supported |= MML_LOAD_PLACEMENTS;
        if (settle.afterSaved || settle.afterGrid) service.supported |= MML_LOAD_VEHICLES;
        if (skids.complete()) service.supported |= MML_LOAD_SKIDS;
        if (e.entityDecode) service.supported |= MML_LOAD_COMMANDS;
        if (e.compactFaces) service.supported |= MML_LOAD_FACES;
        if (e.deferSpatial) service.supported |= MML_LOAD_SPATIAL;
    }
    return true;
}

MmlEngineSaves saveBindings() {
    if (!owner || !sites.saves.manager) return {};
    return {sizeof(MmlEngineSaves), profile, slot, selectSlot, writeFull, loadState, resumeSaving, sites.saves.garageStride ? progress : nullptr};
}

bool lifetimesReady() { return owner && sites.lifetime.frame; }
bool renderReady() { return owner && sites.render && sites.sceneCallback; }
bool bindViews(MmlEngineViews &b) {
    if (!renderReady() || !sites.views.audio) return false;
    b.audio_main = &Hf1AudioMain;
    b.audio_skipped = &Hf1AudioSkipped;
    b.render = auxiliaryRender;
    if (sites.views.shadow.lod) {
        auto &layout = sites.views.shadow.layout;
        layout.lens = orthoLens;
        layout.render = shadowRender;
        b.shadow = &layout;
    }
    return true;
}
bool fogReady() { return renderReady() && sites.fogProcess; }

void uninstall() {
    if (owner != GetCurrentThreadId()) return;
    exitWindow.detach();
    sources::bound = {};
    pacing::stop();
    host::loading::service = {};
    activePolicy = host::loading::defaults;
    loadStats = {};
    voiceCheck = 0;
    props.reset();
    stock.reset();
    sceneTextures.reset();
    shipSounds = {};
    pixelCache.trim(0);
    pixelRows = {};
    pixelStats = {};
    transition.releaseNames();
    transition = {};
    lighting = {};
    entry.reset();
    endDirect();
    if (sink.joinFiles) sink.joinFiles();
    owner = 0;
    tracking = nullptr;
    pending = nullptr;
    pathStores(sites, false);
    releaseEntries();
}
} // namespace hf1
