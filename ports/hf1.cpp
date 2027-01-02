// Mission lifecycle for the validated Hf1 ABI family.
#include "host.h"
#include "discovery/live.h"
#include "hf1.h"
#include "optics.h"
#include "force_feedback.h"
#include "city.h"
#include "hf1_sources.h"
#include "hf1_skin.h"
#include "hf1_prop_dynamics.h"
#include "hf1_pacing.h"
#include "hf1_time.h"
#include "hf1_pack.h"
#include "load_report.h"
#include "hf1_audio.h"
#include "hf1_resolve.h"
#include "mml/engine.h"
#include "mml/engine_surface.h"
#include "mml/engine_world.h"
#include "mml/engine_navigation.h"
#include "mml/engine_orders.h"
#include "mml/engine_use.h"
#include "mml/engine_road.h"
#include "mml/engine_pedestrians.h"
#include "mml/engine_anims.h"
#include "recovery.h"
#include "mml/engine_camera.h"
#include "mml/engine_draw.h"
#include "mml/engine_hud.h"
#include "mml/engine_telemetry.h"
#include "services.h"
#include "transport.h"
#include "animals.h"
#include "bullets.h"
#include "vehicle_support.h"
#include "mml/engine_input.h"
#include "mml/engine_menus.h"
#include "json.hpp"
#include <bcrypt.h>
#include <intrin.h>
#include <MinHook.h>
#include <array>
#include <chrono>
#include <charconv>
#include <cstdio>
#include <memory>
#include <type_traits>

namespace host {
bool EngineWorldBind(const MmlEngineWorld *bindings);
bool EngineSavesBind(const MmlEngineSaves *bindings);
bool EngineMenusBind(const MmlEngineMenus *bindings);
bool EngineDrawBind(const MmlEngineDraw *draw);
bool EngineInputBind(const MmlEngineInput *input);
}

namespace hf1 {
namespace {
using Json = nlohmann::json;

std::string hex(const unsigned char *data, size_t count) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result(count * 2, '0');
    for (size_t i = 0; i != count; ++i) {
        result[2 * i] = digits[data[i] >> 4];
        result[2 * i + 1] = digits[data[i] & 15];
    }
    return result;
}

// The optional pixel path is independent of the required discovery set.
// Look up the containing Create function through its verified Close call.
// Four direct calls (base, mip, with and without a staging surface) must
// converge on one conversion routine with the reviewed implementation.
void *pixelWriter(HMODULE module, const void *closeCall) {
    if (!closeCall) return nullptr;
    DWORD64 base = 0;
    auto entry = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(closeCall), &base, nullptr);
    if (!entry || base != reinterpret_cast<DWORD64>(module) ||
        entry->EndAddress - entry->BeginAddress > 65536) return nullptr;
    auto *start = reinterpret_cast<unsigned char *>(base + entry->BeginAddress);
    const auto length = entry->EndAddress - entry->BeginAddress;
    unsigned char *target = nullptr;
    unsigned calls = 0;
    for (unsigned i = 4; i + 12 <= length; ++i) {
        // mov [rsp+20h], eax or r15d followed by call rel32
        if (start[i] != 0xe8 || start[i-4] != 0x89 || (start[i-3] != 0x44 && start[i-3] != 0x7c) ||
            start[i-2] != 0x24 || start[i-1] != 0x20) continue;
        if (std::memcmp(start+i+5, "\x0f\xb6\xf8", 3) &&
            std::memcmp(start+i+5, "\x48\x8b\x4e\x28\x0f\xb6\xf8", 7)) continue;
        int32_t rel;
        std::memcpy(&rel, start + i + 1, 4);
        auto p = reinterpret_cast<unsigned char *>(reinterpret_cast<uintptr_t>(start + i + 5) + rel);
        if (target && p != target) return nullptr;
        target = p;
        ++calls;
    }
    if (calls != 4) return nullptr;
    DWORD64 image = 0;
    const auto pc = reinterpret_cast<DWORD64>(target);
    auto body = RtlLookupFunctionEntry(pc, &image, nullptr);
    if (!body || image != base || image + body->BeginAddress != pc) return nullptr;
    std::array<unsigned char, 0xe26> code{};
    if (!host::MemRead(pc, code.data(), code.size())) return nullptr;
    // Normalize RIP displacements to the actual numeric constants and
    // transform the switch entries to function-relative offsets.
    for (int off : {0x1a, 0x103}) std::memset(code.data()+off, 0, 4);
    for (int off : {0x15d, 0x164, 0xdf0, 0xdf4, 0xdf8, 0xdfc, 0xe00, 0xe04}) {
        uint32_t rva;
        std::memcpy(&rva, code.data()+off, 4);
        rva -= body->BeginAddress;
        std::memcpy(code.data()+off, &rva, 4);
    }
    for (int off : {0x21d,0x226,0x22f,0x343,0x40c,0x496,0x5fd,0x606,0x60f,0x618,0x621,
                    0x67c,0x6c7,0x6e4,0x952,0x95b,0x964,0x96d,0x9db,0xa6c,0xb4c,0xbde,0xbf0}) {
        int32_t rel;
        std::memcpy(&rel, code.data()+off, 4);
        auto address = pc + off + 4 + rel;
        if (address < base || address - base > 0x1000000) return nullptr;
        float value{};
        if (off == 0x21d || off == 0x67c || off == 0x6c7 || off == 0x6e4 ||
            off == 0x952 || off == 0x9db || off == 0xa6c || off == 0xbf0) {
            double d{};
            if (!host::MemRead(address, &d, sizeof d) || !(d == 4 || d == 8 || d == 128)) return nullptr;
            value = static_cast<float>(d);
        } else if (!host::MemRead(address, &value, sizeof value)) return nullptr;
        std::memcpy(code.data()+off, &value, 4);
    }
    std::array<unsigned char,32> digest{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, code.data(), static_cast<ULONG>(code.size()),
                   digest.data(), static_cast<ULONG>(digest.size())) ||
        hex(digest.data(),digest.size()) != "b408816cfdb5f5c7d9d20b0bf48d4b970a546427b8c45dfbdfa58676866e40bb")
        return nullptr;
    return target;
}

bool matchesFile(const std::wstring &path, const std::string &sha) {
    std::unique_ptr<FILE, decltype(&fclose)> f(_wfopen(path.c_str(), L"rb"), fclose);
    if (!f || _fseeki64(f.get(), 0, SEEK_END)) return false;
    auto length = _ftelli64(f.get());
    if (length <= 0 || length > 16 * 1024 * 1024 || _fseeki64(f.get(), 0, SEEK_SET)) return false;
    std::vector<unsigned char> bytes(static_cast<size_t>(length));
    if (fread(bytes.data(), 1, bytes.size(), f.get()) != bytes.size()) return false;
    std::array<unsigned char, 32> digest{};
    return BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes.data(), static_cast<ULONG>(length),
                      digest.data(), static_cast<ULONG>(digest.size())) == 0 &&
           hex(digest.data(), digest.size()) == sha;
}

bool matches(HMODULE module, const std::string &sha) {
    return matchesFile(host::Wide(host::ModulePath(module)), sha);
}

size_t number(const Json &value) {
    const auto &s = value.get_ref<const std::string &>();
    size_t dst = 0;
    if (!s.starts_with("0x")) return 0;
    auto result = std::from_chars(s.data() + 2, s.data() + s.size(), dst, 16);
    return result.ec == std::errc{} && result.ptr == s.data() + s.size() ? dst : 0;
}

// Load only the fingerprinted siblings supplied with this build. A DLL
// already selected by the process also has to match. Keep the references
// for LS3D's lifetime, including releases during normal game shutdown.
HMODULE decoderModule(const Json &images) {
    auto root = host::Wide(host::ModulePath(nullptr));
    root.resize(root.find_last_of(L"\\/") + 1);
    HMODULE library = nullptr;
    for (const char *name : {"libogg64.dll", "libvorbis64.dll", "libvorbisfile64.dll"}) {
        const auto leaf = host::Wide(name);
        const auto file = root + leaf;
        if (!matchesFile(file, images.at(name))) return nullptr;
        auto existing = GetModuleHandleW(leaf.c_str());
        if (existing && !matches(existing, images.at(name))) return nullptr;
        library = LoadLibraryExW(file.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library || !matches(library, images.at(name))) return nullptr;
    }
    return library;
}

bool bindAudio(HMODULE ls, const Json &ogg, const Json &images, OggSites sites) {
    auto *plan = bindings();
    if (!plan || plan->nativeMusic) return false;
    auto name = plan->identity.at("modules").at("audio").get<std::string>();
    auto stub = GetModuleHandleA(name.c_str());
    if (!stub || !matches(stub, plan->identity.at("images").at(name)) || !sites.worker || !sites.close ||
        !sites.destroy || !sites.fill) return false;
    auto *empty = GetProcAddress(stub, "ov_open_callbacks");
    if (!empty) return false;
    auto *base = reinterpret_cast<unsigned char *>(ls);
    for (size_t i = 0; i != sites.imports.size(); ++i) {
        auto *jump = base + number(ogg.at("imports")) + i * 6;
        auto *slot = base + number(ogg.at("slots").at(i));
        int32_t d;
        memcpy(&d, jump + 2, sizeof d);
        if (jump[0] != 0xff || jump[1] != 0x25 || jump + 6 + d != slot ||
            *reinterpret_cast<FARPROC *>(slot) != empty) return false;
        sites.imports[i] = jump;
    }
    return enableMusic(sites, decoderModule(images));
}

// The same interface that the VC6 build fills from its C++ accessors.
struct Layout {
    void **mission;
    uintptr_t actors;
    size_t game, player, type, frame, alive, vehicle, health, maximum, matrix, flags, name, money, shown;
    void *indicators;
    void (*update)(void *);
    void (*scoreSet)(void *, int);
    void (*setLives)(void *, unsigned);
    size_t position, direction, parent, clip, machine, action, fall, velocity, previous, ramp;
    void (*animTime)(void *, unsigned *, unsigned *);
    size_t missionActors, temporaryActors, traffic, trafficCar, lastCar;
    uintptr_t release;
    size_t refs, frameType, local, scale, rotation, modelName;
    void (*makeQuat)(float *, const float *);
    size_t active, owner, scene;
    uintptr_t cameraVtable;
    unsigned char *invalidate;
};
Layout fields{};
MmlEngineRailway railway{};
void (*localVolume)(void *);
template<typename T> T &at(void *p, size_t offset) {
    return *reinterpret_cast<T *>(static_cast<unsigned char *>(p) + offset);
}
struct Item {
    uint16_t id, clipOut;
    int loaded, reserve;
    void *object;
};
static_assert(sizeof(Item) == 24 && offsetof(Item, loaded) == 4 && offsetof(Item, reserve) == 8);
struct InventoryLayout {
    const void **table;
    unsigned *count;
    size_t object, numExtra, hand;
    bool (*insert)(void *, Item *, bool);
    bool (*remove)(void *, Item *, void *);
    void (*model)(void *);
    bool (*choose)(void *, unsigned);
    void *(*allocate)(size_t);
};
InventoryLayout inv{};
const MmlEngineInventory inventory{
    sizeof(MmlEngineInventory),
    [](const void **base) { *base = *inv.table; return *inv.count; },
    [](void *h, int n, MmlEngineSlot *out) -> int {
        auto *bag = static_cast<unsigned char *>(h) + inv.object;
        if (n >= 7 && n < 11 && unsigned(n - 7) >= at<unsigned>(bag, inv.numExtra)) return 0;
        auto &slot = at<Item>(bag, inv.hand + n * sizeof(Item));
        if (!slot.id) return 0;
        *out = {slot.id, &slot.loaded, &slot.reserve};
        return 1;
    },
    [](void *h, int id, int loaded, int reserve, int give) -> int {
        // C_program commands 59 and 61 update the model on both paths.
        auto *bag = static_cast<unsigned char *>(h) + inv.object;
        Item item{static_cast<uint16_t>(id), 0, loaded, reserve, nullptr};
        bool ok = give ? inv.insert(bag, &item, false) : inv.remove(bag, &item, nullptr);
        inv.model(h);
        if (give && at<int>(h, fields.type) == 27) inv.choose(h, at<Item>(bag, inv.hand).id);
        return ok;
    },
    [](unsigned bytes) { return inv.allocate(bytes); },
    [](void *records, unsigned count) { *inv.table = records; *inv.count = count; }
};
unsigned vectorRange(uintptr_t address, void *const **begin) {
    *begin = nullptr;
    if (!address) return 0;
    const auto *range = reinterpret_cast<const uintptr_t *>(address);
    const auto bytes = range[1] - range[0];
    if (!range[0] || range[1] < range[0] || range[1] > range[2] ||
        bytes % sizeof(void *) || bytes / sizeof(void *) > UINT_MAX) return 0;
    *begin = reinterpret_cast<void *const *>(range[0]);
    return static_cast<unsigned>(bytes / sizeof(void *));
}
template<typename Fn> Fn frameSlot(void *f, int slot) {
    return reinterpret_cast<Fn>((*static_cast<void ***>(f))[slot]);
}
const MmlEngineFrames frames{
    sizeof(MmlEngineFrames),
    [](void *f, MmlEngineFrame *d) -> int {
        if (!f || (*static_cast<uintptr_t **>(f))[0] != fields.release || at<int>(f, fields.refs) <= 0) return 0;
        *d = {&at<float>(f, fields.local), &at<float>(f, fields.rotation), &at<float>(f, fields.scale),
              &at<unsigned>(f, fields.flags), at<unsigned>(f, fields.frameType)};
        return 1;
    },
    [](void *f, const char *name) {
        return frameSlot<void *(*)(void *, const char *, unsigned)>(f, 14)(f, name, 0xffff);
    },
    [](void *f, MmlEngineVisit visit, void *ctx) {
        frameSlot<int (*)(void *, MmlEngineVisit, void *, unsigned, const char *)>(f, 13)(f, visit, ctx, 0xffff, nullptr);
    },
    [](void *f) { frameSlot<void (*)(void *)>(f, 6)(f); },
    [](void *f, int on) { frameSlot<void (*)(void *, bool)>(f, 9)(f, on != 0); },
    [](float *q, const float *matrix) { fields.makeQuat(q, matrix); },
    [](void *f) -> const float * {
        if (!localVolume) return nullptr;
        if (!(at<unsigned>(f, fields.flags) & 0x40)) localVolume(f);
        return (at<unsigned>(f, fields.flags) & 0x40) ? &at<float>(f, fields.flags + 4) : nullptr;
    }
};
struct ResourceLayout {
    void **driver;
    void *models, *animations;
    int (*open)(void *, void *, const char *, unsigned, void *, void *, void *);
    int (*animation)(void *, const char *, void **, void *, void *);
    void (*add)(void *, void *, bool);
    void (*remove)(void *, void *);
    void **graph;
    const float *musicVolume;
    void (*pauseCity)(void *, bool);
} res{};
MmlEngineCars cars{};
bool (*nativeSetGear)(void *, int);
bool (*nativeSetClutch)(void *, float);
int setGear(void *vehicle, int gear) { return nativeSetGear(vehicle, gear); }
int setClutch(void *vehicle, float coupling) { return nativeSetClutch(vehicle, coupling); }
MmlEngineControl control{};
void (*lockControls)(void *, bool);
void (*breath)(void *);
void lockPlayer(void *p, int lock) {
    lockControls(p, lock != 0);
    breath(p);
}
void *tyreTypes = nullptr;
int __cdecl wheelMaterial(int type, int row) {
    if (!tyreTypes || type <= 0 || row < 0) return -1;
    auto item = [](void *table, size_t index, size_t stride) -> void * {
        if (!table) return nullptr;
        const auto first = at<uintptr_t>(table, 0), end = at<uintptr_t>(table, sizeof(void *));
        if (!first || end < first || index >= (end - first) / stride) return nullptr;
        return reinterpret_cast<void *>(first + index * stride);
    };
    void *t = item(tyreTypes, type, 48);
    void *surface = t ? item(at<void *>(t, 0x28), row, 92) : nullptr;
    return surface ? at<int>(surface, 0) : -1;
}

MmlEngineResources resources{
    sizeof(MmlEngineResources),
    [](int type) -> void * {
        auto *d = *res.driver;
        return d ? frameSlot<void *(*)(void *, int)>(d, 20)(d, type) : nullptr;
    },
    [](void *f, const char *name) { return res.open(res.models, f, name, 0, nullptr, nullptr, nullptr); },
    [](const char *name) {
        void *set = nullptr;
        res.animation(res.animations, name, &set, nullptr, nullptr);
        return set;
    },
    [](void *f, int add) {
        if (auto *m = *fields.mission) {
            if (add) res.add(m, f, true);
            else res.remove(m, f);
        }
    },
    [](void *f) {
        auto *scene = at<void *>(*fields.mission, fields.scene);
        if (!(at<unsigned>(f, fields.flags) & 0x20)) fields.update(f);
        const float *position = &at<float>(f, fields.matrix) + 12;
        frameSlot<int (*)(void *, void *, const float *)>(scene, 47)(scene, f, position);
    },
    []() -> void * {
        auto *g = *res.graph;
        return g ? frameSlot<void *(*)(void *)>(g, 0)(g) : nullptr;
    },
    []() { return *res.musicVolume; },
    [](void *g, int pause) { res.pauseCity(g, pause != 0); }
};
MmlEngineCollision collision{};
MmlEngineGeometry geometry{};
void bindGeometry(const Json &data) {
    auto field = [&](const char *name) { return static_cast<unsigned>(number(data.at(name))); };
    geometry = {sizeof(MmlEngineGeometry),
                field("visualType"), field("visualMesh"), field("boundCentre"),
                field("boundRadius"), field("objectFlags"), field("meshLods"),
                field("meshLod0"), field("lodVerts"), field("lodVb"),
                field("lodFirstVert"), field("lodGroups"), field("lodFirstGroup"),
                field("groupMat"), field("groupFaces"), field("groupNext"),
                field("groupD3dIb"), field("groupFirstIndex"), field("materialFlags"),
                field("vbFvf"), field("vbStride"), field("vbD3d")};
}
struct LightLayout {
    uintptr_t light, flare, sceneTable;
    size_t sectors, count, type, power, color, range, cone, glows;
};
LightLayout lit{};
void bindLights(HMODULE ls, const Json &data) {
    auto field = [&](const char *name) { return number(data.at(name)); };
    auto table = [&](const char *name) { return reinterpret_cast<uintptr_t>(ls) + field(name); };
    lit = {table("light"), table("flare"), table("sceneTable"), field("sectors"), field("count"),
           field("type"), field("power"), field("color"), field("range"), field("cone"), field("glows")};
}
const MmlEngineLights lights{
    sizeof(MmlEngineLights),
    [](void *s, MmlEngineVisit visit, void *ctx, int flares) {
        if (at<uintptr_t>(s, 0) != lit.sceneTable) return;
        // I3D_scene::EnumFrames includes the backdrop on flag bit 18.
        using Enum = int (*)(void *, MmlEngineVisit, void *, unsigned, const char *);
        frameSlot<Enum>(s, 13)(s, visit, ctx, flares ? 0x40003u : 0x40002u, nullptr);
    },
    [](void *f, MmlEngineLight *out) -> int {
        if (!f || at<int>(f, fields.refs) <= 0) return 0;
        const auto vt = at<uintptr_t>(f, 0);
        if (vt == lit.flare) return at<unsigned>(f, lit.glows) > 1 ? MML_ENGINE_SKY_FLARE : 0;
        if (vt != lit.light || at<unsigned>(f, fields.frameType) != 2) return 0;
        if (out) {
            out->type = at<unsigned>(f, lit.type);
            out->power = at<float>(f, lit.power);
            memcpy(out->color, &at<float>(f, lit.color), sizeof out->color);
            memcpy(out->range, &at<float>(f, lit.range), sizeof out->range);
            memcpy(out->cone, &at<float>(f, lit.cone), sizeof out->cone);
            out->sectors = at<void **>(f, lit.sectors);
            out->sector_count = at<unsigned>(f, lit.count);
        }
        return MML_ENGINE_LIGHT;
    },
    [](void *f, const float *color, const float *power, const float *range, int on) {
        if (color) frameSlot<void (*)(void *, const float *)>(f, 22)(f, color);
        if (power) frameSlot<void (*)(void *, float)>(f, 23)(f, *power);
        if (range) frameSlot<void (*)(void *, float, float)>(f, 25)(f, range[0], range[1]);
        if (on >= 0) frames.set_on(f, on);
    }
};

MmlEngineCamera camera{};
MmlEngineGameCamera nativeCamera{};
unsigned managerOffset;
void bindCamera(Layout &layout, HMODULE ls, const Json &c) {
    auto field = [&](const char *name) { return static_cast<unsigned>(number(c.at(name))); };
    layout.active = field("active");
    layout.owner = field("owner");
    layout.cameraVtable = reinterpret_cast<uintptr_t>(ls) + field("vtable");
    layout.invalidate = reinterpret_cast<unsigned char *>(ls) + field("invalidate");
    camera = {
        sizeof(MmlEngineCamera), static_cast<unsigned>(layout.matrix), static_cast<unsigned>(layout.flags),
        field("serial"), field("params"), field("end"), field("sector"),
        [](void *s) -> void * {
            void *cam = at<void *>(s, fields.active);
            if (!cam || at<uintptr_t>(cam, 0) != fields.cameraVtable || at<int>(cam, fields.refs) <= 0 ||
                at<void *>(cam, fields.owner) != s) return nullptr;
            if (!(at<unsigned>(cam, fields.flags) & 0x20)) fields.update(cam);
            return cam;
        },
        [](void *cam, float fov, float aspect, float n, float f) {
            using Set = void (*)(void *, float);
            frameSlot<Set>(cam, 20)(cam, fov);
            frameSlot<Set>(cam, 21)(cam, fov);
            frameSlot<Set>(cam, 26)(cam, aspect);
            if (at<float>(cam, camera.params + 4) != n || at<float>(cam, camera.params + 8) != f)
                frameSlot<void (*)(void *, float, float)>(cam, 22)(cam, n, f);
        },
        [](void *cam) { frameSlot<void (*)(void *)>(cam, 17)(cam); },
        [] { *fields.invalidate = 1; }
    };
}

MmlEngineCombat combat{
    sizeof(MmlEngineCombat),
    [](const MmlEngineHit *h) {
        using Hit = bool (*)(void *, int, const float *, const float *, const float *, float, void *, unsigned, void *);
        const float normal[3]{};
        frameSlot<Hit>(h->human, 31)(h->human, h->type, h->dir, h->pos, normal, h->damage, h->attacker, h->part, nullptr);
    }
};
struct Orders {
    size_t program, flags, state, activity, chase, begin, end, stride, driver, behavior, timer;
    size_t path, limit, cursor, resume, driverState, roadSpeeds, nodeSize, speed;
    bool (*force)(void *, bool);
} orders{};
bool (*trafficHit)(void *, void *, const float *, const float *, const float *, float, void *);
unsigned trafficDispatcher;
unsigned walkerModel, walkerPos, walkerDir;
void (*startClip)(void *);
void (*gridAdd)(void *, void *), (*gridMove)(void *, void *);
struct ClipTable {
    const unsigned char *records;
    size_t requested, playing, next, state;
    int (*play)(void *, const char *, bool, bool);
    void (*change)(void *, const char *, const char *);
} clips{};
const char *clipName(unsigned i, unsigned *id) {
    auto rec = clips.records + 16 * i;
    const char *name;
    memcpy(&name, rec, sizeof name);
    memcpy(id, rec + 8, sizeof *id);
    return name;
}
const uintptr_t *pedRoster;
void (*pedApply)(void *, int, const float *, unsigned, void *, float);
unsigned walkers(void *const **elements) {
    auto first = pedRoster[0], end = pedRoster[1];
    if (!first || end < first || (end - first) % sizeof(void *) || end - first > sizeof(void *) * 4096) return 0;
    *elements = reinterpret_cast<void *const *>(first);
    return static_cast<unsigned>((end - first) / sizeof(void *));
}
void hitWalker(MmlEngineHit *h) {
    pedApply(h->human, h->type, h->dir, static_cast<unsigned>(h->part), h->attacker, h->damage);
}

void (*dropState)(void *, int);
void (*dropErase)(void *, void *);
size_t registryOffset;
void *actionRegistry() {
    void *m = *fields.mission;
    auto *g = m ? at<unsigned char *>(m, fields.game) : nullptr;
    return g ? g + registryOffset : nullptr;
}

const MmlEngineOrders nativeOrders{
    sizeof(MmlEngineOrders),
    [](void *e) -> void * { return static_cast<unsigned char *>(e) + orders.program; },
    [](void *e) { return at<unsigned>(e, orders.flags); },
    [](void *e) { return at<unsigned>(e, orders.state); },
    [](void *e) -> int { return at<int>(e, orders.activity) == 2; },
    [](void *e) -> int { return orders.force(e, false); },
    [](void *car, MmlEngineDrive *view) -> int {
        auto *m = *fields.mission;
        auto *g = m ? at<unsigned char *>(m, fields.game) : nullptr;
        if (!g || !car) return 0;
        auto *chase = g + orders.chase;
        const auto first = at<uintptr_t>(chase, orders.begin);
        auto end = at<uintptr_t>(chase, orders.end);
        if (!first || end <= first || (end - first) % orders.stride || (end - first) / orders.stride > 256) return 0;
        while (end > first) {
            end -= orders.stride;
            auto *element = reinterpret_cast<void *>(end);
            if (at<void *>(element, 0) != car) continue;
            auto *d = at<void *>(element, orders.driver);
            if (!d) return 0;
            const auto start = at<uintptr_t>(d, orders.path), stop = at<uintptr_t>(d, orders.limit);
            if (stop < start || (stop - start) % orders.nodeSize || (stop - start) / orders.nodeSize > 0xffff) return 0;
            *view = {d, &at<unsigned>(element, orders.behavior), &at<unsigned>(element, orders.timer),
                     &at<unsigned>(d, orders.cursor), &at<unsigned>(d, orders.resume), &at<unsigned>(d, orders.driverState),
                     &at<unsigned char>(d, orders.roadSpeeds), reinterpret_cast<void *>(start),
                     static_cast<unsigned>((stop - start) / orders.nodeSize),
                     static_cast<unsigned>(orders.nodeSize), static_cast<unsigned>(orders.speed)};
            return 1;
        }
        return 0;
    }
};

struct Navigation {
    size_t roads, first, end, stride, web, nodes, count;
    unsigned short (*nearest)(void *, const float *);
} navigation{};
static_assert(sizeof(MmlEngineWebNode) == 34 && offsetof(MmlEngineWebNode, links) == 24);
const MmlEngineNavigation nativeNavigation{
    sizeof(MmlEngineNavigation),
    [](const float *atPos, float *out) -> int {
        auto *m = *fields.mission;
        auto *roads = m ? at<void *>(m, navigation.roads) : nullptr;
        if (!roads) return -1;
        const auto start = at<uintptr_t>(roads, navigation.first);
        const auto end = at<uintptr_t>(roads, navigation.end);
        if (!start || end <= start || (end - start) % navigation.stride) return -1;
        const auto count = (end - start) / navigation.stride;
        if (count > 0xffff) return -1;
        alignas(16) float arg[] = {atPos[0], atPos[1], atPos[2], 0};
        auto i = navigation.nearest(roads, arg);
        if (i >= count) return -1;
        memcpy(out, reinterpret_cast<const void *>(start + i * navigation.stride), 3 * sizeof(float));
        return i;
    },
    [](const MmlEngineWebNode **nodes) -> unsigned {
        auto *m = *fields.mission;
        auto *web = m ? at<void *>(m, navigation.web) : nullptr;
        *nodes = web ? at<const MmlEngineWebNode *>(web, navigation.nodes) : nullptr;
        return *nodes ? at<unsigned>(web, navigation.count) : 0;
    }
};

struct Factory {
    unsigned *count;
    const char **rows;
    size_t stride, name, owned, skipSave, temporary, frameOwner;
    void *(*create)(void *, int);
    void (*add)(void *, void *);
    void (*remove)(void *, void *);
    bool (*calm)(void *, unsigned);
} factory{};
const MmlEngineActors actors{
    sizeof(MmlEngineActors),
    [](unsigned i, const char **prefix, const char **name) {
        const auto n = *factory.count;
        if (n <= 1000 && i < n && *factory.rows) {
            *prefix = *factory.rows + i * factory.stride;
            *name = *prefix + factory.name;
        }
        return n;
    },
    [](void *f) { frameSlot<int (*)(void *)>(f, 0)(f); },
    [](void *f) {
        frameSlot<int (*)(void *, void *, unsigned)>(f, 11)(f, nullptr, 0);
        auto *m = *fields.mission;
        auto *s = m ? at<void *>(m, fields.scene) : nullptr;
        if (s && at<void *>(f, factory.frameOwner) == s)
            frameSlot<int (*)(void *, void *)>(s, 24)(s, f);
    },
    [](void *f, void *a, const char *name, const float *d) {
        if (name) frameSlot<int (*)(void *, const char *)>(f, 10)(f, name);
        if (a) memcpy(&at<float>(a, fields.direction), d, 3 * sizeof(float));
        frameSlot<int (*)(void *, const float *, float)>(f, 3)(f, d, 0.f);
        frameSlot<int (*)(void *)>(f, 6)(f);
    },
    [](int kind) { return factory.create(*fields.mission, kind); },
    [](void *a, void *f, int kind, int settle) {
        if (!frameSlot<bool (*)(void *, void *)>(a, 18)(a, f)) {
            frameSlot<int (*)(void *)>(a, 17)(a);
            return 0;
        }
        at<bool>(a, factory.owned) = kind != MML_ACTOR_CAR;
        at<bool>(a, factory.skipSave) = true;
        if (kind == MML_ACTOR_CAR) at<bool>(a, factory.temporary) = true;
        factory.add(at<void *>(*fields.mission, fields.game), a);
        if (settle) factory.calm(static_cast<char *>(a) + cars.vehicle, 100);
        return 1;
    },
    [](void *a) {
        auto &last = at<void *>(fields.indicators, fields.lastCar);
        if (last == a) last = nullptr;
        factory.remove(at<void *>(*fields.mission, fields.game), a);
    }
};

// The SDK exposes values. All x64 pointer arithmetic for the particle
// table and native std::vectors stays in the reviewed build adapter.
struct EffectSites {
    unsigned char **table;
    unsigned *count;
    void *emitters;
    unsigned pipes;
    void (*set)(void *, int, unsigned);
    void (*save)(void *, bool, unsigned);
    MmlEngineEffects api;
} effects{};

template<class Address>
void bindEffects(const Json &p, uintptr_t lsBase, HMODULE ls, Address address) {
    auto site = [&](const char *name) { return address(p.at(name), ls); };
    auto field = [&](const char *name) { return static_cast<unsigned>(number(p.at(name))); };
    auto target = [&](const char *name, unsigned length) -> void * {
        auto *pos = static_cast<unsigned char *>(address(p.at(name)));
        if (!pos) return nullptr;
        int32_t disp;
        memcpy(&disp, pos + length - 4, 4);
        return pos + length + disp;
    };
    auto &api = effects.api;
    effects.table = static_cast<unsigned char **>(target("tableWrite", 7));
    effects.count = static_cast<unsigned *>(target("countWrite", 6));
    effects.emitters = target("emitters", 7);
    effects.pipes = field("pipes");
    auto *share = static_cast<const float *>(target("deathShare", 9));
    effects.save = reinterpret_cast<decltype(effects.save)>(address(p.at("weatherSave")));
    effects.set = reinterpret_cast<decltype(effects.set)>(site("set"));
    api.get = reinterpret_cast<decltype(api.get)>(site("get"));
    api.reset = reinterpret_cast<decltype(api.reset)>(site("reset"));
    api.exhaust = address(p.at("exhaust"));
    api.pooled = reinterpret_cast<void **>(lsBase + field("pooled"));
    api.emitted = reinterpret_cast<void **>(lsBase + field("emitted"));
    auto *update = site("update"), *parent = site("parent");
    if (!effects.table || !effects.count || !effects.emitters || !effects.set || !effects.save ||
        !api.get || !api.reset || !api.exhaust || !parent || !update || !share || *share != 0.1f ||
        api.pooled[6] != update || api.emitted[6] != update ||
        api.pooled[11] != parent || api.emitted[11] != parent) return;
    api.set = [](void *scene, void *game, int n, unsigned value) {
        effects.set(scene, n, value);
        if (game && (n == MML_WEATHER_ON || n == MML_WEATHER_MAX_COUNT)) effects.save(game, true, n);
    };
    api.death_share = *share;
    api.detail = field("detail");
    api.type = field("type");
    api.limit = field("limit");
    api.jet = field("jet");
    api.records = [](unsigned *n) {
        *n = *effects.count;
        return *effects.table;
    };
    api.emitter = [](int index) -> const float * {
        auto lo = at<uintptr_t>(effects.emitters, 0), hi = at<uintptr_t>(effects.emitters, 8);
        if (index <= 0 || !lo || hi <= lo || (hi - lo) % 32 || unsigned(index) >= (hi - lo) / 32) return nullptr;
        return reinterpret_cast<const float *>(lo + 32ull * unsigned(index) + sizeof(void *));
    };
    api.pipes = [](void *vehicle, unsigned *n) -> const unsigned char * {
        auto lo = at<uintptr_t>(vehicle, effects.pipes), hi = at<uintptr_t>(vehicle, effects.pipes + 8);
        *n = lo && hi > lo && hi - lo <= 32 * 24 && (hi - lo) % 24 == 0 ? unsigned((hi - lo) / 24) : 0;
        return *n ? reinterpret_cast<const unsigned char *>(lo) : nullptr;
    };
    api.size = sizeof api;
}

struct BodySites {
    void (*box)(void *, const float *);
    void (*save)(void *);
    size_t parent;
    MmlEnginePropBodies api;
} bodies{};

template<class Address>
void bindBodies(const Json &p, Address address) {
    auto site = [&](const char *name) { return address(p.at(name)); };
    bodies.box = reinterpret_cast<decltype(bodies.box)>(site("box"));
    bodies.save = reinterpret_cast<decltype(bodies.save)>(site("savePose"));
    bodies.parent = number(p.at("parent"));
    auto &api = bodies.api;
    api.push = reinterpret_cast<decltype(api.push)>(site("push"));
    api.no_shadow = reinterpret_cast<decltype(api.no_shadow)>(site("shadow"));
    if (!bodies.box || !bodies.save || !bodies.parent || !api.push || !api.no_shadow) return;
    api.create = [](void *f, float mass, const float *velocity) -> void * {
        auto *m = *fields.mission;
        auto *game = m ? at<void *>(m, fields.game) : nullptr;
        if (!game || !f || at<int>(f, fields.refs) <= 0) return nullptr;
        auto *a = factory.create(m, 0x20); // ACTOR_PUBLIC_PHYSICS
        if (!a) return nullptr;
        if (!frameSlot<bool (*)(void *, void *)>(a, 18)(a, f)) {
            frameSlot<unsigned short (*)(void *)>(a, 17)(a);
            return nullptr;
        }
        const float box[] = {mass, velocity[0], velocity[1], velocity[2], .45f};
        bodies.box(a, box);
        ++at<int>(f, fields.refs);
        at<bool>(a, factory.owned) = true;
        at<bool>(a, factory.skipSave) = true;
        factory.add(game, a);
        return a;
    };
    api.save_pose = [](void *a, int detach) {
        bodies.save(a);
        if (detach) at<void *>(a, bodies.parent) = nullptr;
    };
    api.size = sizeof api;
}

bool bindWorld(const Layout &layout, bool hitReady, bool shotsReady) {
    combat.effects = shotsReady;
    if (!layout.update || !layout.scoreSet || !layout.setLives) return false;
    fields = layout;
    static const MmlEngineCombat shotsOnly{sizeof(MmlEngineCombat), nullptr, 1};
    const MmlEngineWorld bindings{
        sizeof(MmlEngineWorld),
        [] { void *m = *fields.mission; return m ? at<void *>(m, fields.game) : nullptr; },
        [](void *g) { return at<void *>(g, fields.player); },
        [](void *const **begin) { return vectorRange(fields.actors, begin); },
        [](void *p) { return at<int>(p, fields.type); },
        [](void *p) { return at<void *>(p, fields.frame); },
        [](void *f) { return at<const char *>(f, fields.name); },
        [](void *f) -> const float * {
            if (!(at<unsigned>(f, fields.flags) & 0x20)) fields.update(f);
            return &at<float>(f, fields.matrix);
        },
        [](void *p) -> int { return at<unsigned char>(p, fields.alive); },
        [](void *p) { return at<void *>(p, fields.vehicle); },
        [](void *p, float *maximum) {
            *maximum = at<float>(p, fields.maximum);
            return at<float>(p, fields.health);
        },
        [](void *p, float value, unsigned hud) {
            at<float>(p, fields.health) = value;
            if (hud) fields.setLives(fields.indicators, hud);
        },
        [](void *g, int *shown) {
            *shown = at<unsigned char>(g, fields.shown);
            return at<int>(g, fields.money);
        },
        [](void *g, int value) { fields.scoreSet(g, value); },
        [] { void *m = *fields.mission; return m ? at<void *>(m, fields.scene) : nullptr; },
        [](void *p, float *pos, float *dir) {
            memcpy(pos, &at<float>(p, fields.position), 12);
            memcpy(dir, &at<float>(p, fields.direction), 12);
        },
        [](void *f) { return at<void *>(f, fields.parent); },
        fields.animTime ? +[](void *h, int track, MmlEngineMotion *out) {
            out->state = at<int>(h, fields.action);
            out->clip = at<int>(h, fields.clip);
            out->fall = at<float>(h, fields.fall);
            memcpy(out->velocity, &at<float>(h, fields.velocity), 12);
            memcpy(out->previous, &at<float>(h, fields.previous), 12);
            out->ramp = at<float>(h, fields.ramp);
            if (track) fields.animTime(&at<unsigned char>(h, fields.machine), &out->time_ms, &out->length_ms);
        } : nullptr,
        [](void *h) { at<float>(h, fields.fall) = 0.f; },
        [](unsigned group, void *const **begin) {
            void *m = *fields.mission;
            if (!m) return vectorRange(0, begin);
            if (group == MML_ENGINE_TRAFFIC) return vectorRange(fields.traffic, begin);
            if (group == MML_ENGINE_MISSION_ACTORS)
                return vectorRange(reinterpret_cast<uintptr_t>(m) + fields.missionActors, begin);
            void *g = at<void *>(m, fields.game);
            return vectorRange(g ? reinterpret_cast<uintptr_t>(g) + fields.temporaryActors : 0, begin);
        },
        [](void *e) { return at<unsigned char>(e, 0) ? at<void *>(e, fields.trafficCar) : nullptr; },
        [] { return at<void *>(fields.indicators, fields.lastCar); },
        layout.makeQuat ? &frames : nullptr, camera.size ? &camera : nullptr,
        inv.insert && inv.remove && inv.model && inv.choose && inv.allocate ? &inventory : nullptr, hitReady ? &combat : shotsReady ? &shotsOnly : nullptr,
        [](void *f) { return at<const char *>(f, fields.modelName); }, &lights, &geometry, &collision, &resources, &cars, &control,
        factory.create && factory.add && factory.remove && factory.calm ? &actors : nullptr, &railway, &nativeCamera,
        effects.api.size ? &effects.api : nullptr, bodies.api.size && hitReady ? &bodies.api : nullptr
    };
    return host::EngineWorldBind(&bindings);
}

struct DrawLayout {
    void **graph, **driver;
    void *hud;
    const float *left;
    const unsigned *language;
    size_t scale, stride;
    float (*text)(void *, const char *, float, float, float, float, unsigned, unsigned, unsigned, const char *);
    float (*width)(void *, const char *, float, unsigned, const char *);
};
DrawLayout drawing{};
struct IndicatorLayout {
    size_t flags, destination, textureWidth;
    void (*console)(void *, const char *, unsigned);
    unsigned (*help)(void *, unsigned);
    void (*compass)(void *, void *);
    void (*add)(void *, void *, unsigned);
    void (*remove)(void *, void *);
} indicators{};

// Standalone scripts must be constructed, compiled and released by the
// executable's own heap and object code. The bytecode never leaves the VM.
struct Program {
    unsigned bytes, first, last;
    void *(*alloc)(size_t);
    void *(*ctor)(void *);
    void *(*destroy)(void *, unsigned);
    void (*setSource)(void *, const char *);
    void (*init)(void *);
    MmlEngineScripts api;
};
Program program{};
static_assert(sizeof(MmlEngineCommand) == 16 && offsetof(MmlEngineCommand, operand) == 8);
template <class Address> ScriptSites programSites(const Json &layout, Address address) {
    auto field = [&](const char *key) { return static_cast<unsigned>(number(layout.at(key))); };
    auto bind = [&](auto &target, const char *key) {
        target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(address(layout.at(key)));
        return target != nullptr;
    };
    void *advance = address(layout.at("advance"));
    auto &api = program.api;
    ScriptSites sites{address(layout.at("decode")), address(layout.at("params")), address(layout.at("next"))};
    if (!advance || !sites.decode || !sites.params || !sites.next ||
        !bind(program.alloc, "allocate") || !bind(program.ctor, "ctor") || !bind(program.destroy, "destroy") ||
        !bind(program.init, "initialize") || !bind(program.setSource, "source") || !bind(api.done, "done") ||
        !bind(api.process, "step") || !bind(api.forget, "forget") || !address(layout.at("process"))) return {};
    program.bytes = field("size");
    program.first = field("instructions");
    program.last = field("end");
    api.size = sizeof api;
    api.pc = field("pc");
    api.previous = field("previous");
    api.saved = field("saved");
    api.actor = field("actor");
    api.priority = field("priority");
    api.floats = field("floats");
    api.float_count = field("floatCount");
    api.frames = field("frames");
    api.frame_count = field("frameCount");
    api.actors = field("actors");
    api.actor_count = field("actorCount");
    api.allocate = [](unsigned n) { return program.alloc(n); };
    api.create = []() -> void * {
        auto *p = program.alloc(program.bytes);
        return p ? program.ctor(p) : nullptr;
    };
    api.destroy = [](void *p) { program.destroy(p, 1); };
    api.commands = [](void *p, const MmlEngineCommand **first) {
        const auto start = *reinterpret_cast<const uintptr_t *>(static_cast<char *>(p) + program.first);
        const auto end = *reinterpret_cast<const uintptr_t *>(static_cast<char *>(p) + program.last);
        *first = reinterpret_cast<const MmlEngineCommand *>(start);
        if (!start || end < start || (end - start) % sizeof(MmlEngineCommand)) return 0u;
        return static_cast<unsigned>((end - start) / sizeof(MmlEngineCommand));
    };
    api.compile = [](void *p, char *source, int *offset, int *length) {
        program.setSource(p, source);
        return compileProgram(p, source, offset, length, program.init);
    };
    api.decode = reinterpret_cast<decltype(api.decode)>(sites.decode);
    api.debug_text = 1;
    sites.afterAdvance = static_cast<char *>(advance) + 10;
    return sites;
}

bool bindIndicators() {
    const MmlEngineHud hud{
        sizeof(MmlEngineHud),
        [] { return *drawing.graph; },
        [](void *tex, int *w, int *h) {
            *w = at<unsigned short>(tex, indicators.textureWidth);
            *h = at<unsigned short>(tex, indicators.textureWidth + 2);
        },
        [](const char *s, unsigned rgb) { indicators.console(drawing.hud, s, rgb); },
        [](unsigned id) { return indicators.help(drawing.hud, id); },
        [] { return at<unsigned>(drawing.hud, indicators.flags); },
        [] { return at<void *>(drawing.hud, indicators.destination); },
        [](void *frame, int show) {
            indicators.compass(drawing.hud, frame);
            auto &flags = at<unsigned>(drawing.hud, indicators.flags);
            flags = show ? flags | 0x80u : flags & ~0x80u;
        },
        [](void *p, unsigned color) { indicators.add(drawing.hud, p, color); },
        [](void *p) { indicators.remove(drawing.hud, p); }
    };
    return host::EngineHudBind(&hud);
}
bool bindDraw(const DrawLayout &layout) {
    drawing = layout;
    const MmlEngineDraw bindings{
        sizeof(MmlEngineDraw),
        [](void **graph, void **driver, float *width, float *sx, float *sy, float *left) -> int {
            *graph = *drawing.graph;
            *driver = *drawing.driver;
            *width = at<float>(drawing.hud, drawing.scale - 8);
            *sx = at<float>(drawing.hud, drawing.scale);
            *sy = at<float>(drawing.hud, drawing.scale + 4);
            *left = *drawing.left;
            return *graph && *driver;
        },
        [] { return *drawing.language; },
        [](const char *text, float size, unsigned font) {
            float factor = at<float>(drawing.hud, drawing.stride * font + 8);
            return drawing.width(drawing.hud, text, size * factor, font, nullptr);
        },
        [](const char *text, float x, float y, float height, unsigned color, unsigned align, unsigned font) {
            drawing.text(drawing.hud, text, x, y, 0.0f, height, color, align, font, nullptr);
        }
    };
    return host::EngineDrawBind(&bindings);
}

struct MenuLayout {
    void **top;
    const float *scale;
    unsigned *level;
    void *manager;
    size_t controls, closing, track, profile;
    const int *cursor;
};
MenuLayout menu{};
// Hf1 uses a native factory chain and the release MSVC vector ABI. Both
// allocation and vector growth must stay in the game's own CRT.
struct PageLayout {
    void *allocate, *construct, *append, *open, *close, *insert;
    void **first;
    const float *margin;
    void *database, *getText;
};
PageLayout page{};
void *factoryFor(unsigned type) {
    unsigned count = 0;
    for (void *f = *page.first; f && count++ < 256; f = at<void *>(f, 0x18))
        if (at<unsigned>(f, 0x10) == type) return f;
    return nullptr;
}
void *allocatePage() {
    void *p = reinterpret_cast<void *(*)(size_t)>(page.allocate)(0x48);
    if (p) reinterpret_cast<void (*)(void *)>(page.construct)(p);
    return p;
}
int fillPage(void *p, const MmlEngineMenuRecord *items, unsigned count) {
    using Make = void *(*)(MmlEngineMenuRecord *, void *);
    using Append = void **(*)(void *, void **, void **);
    if (!p || !items || !count || count > 256 || at<void *>(p, 0x10)) return 0;
    auto &root = at<void *>(p, 0x10);
    auto &end = at<void **>(p, 0x28);
    if (end != at<void **>(p, 0x20)) return 0;
    void *parent = nullptr;
    for (unsigned i = 0; i < count; ++i) {
        auto record = items[i];
        if (record.type == 0x75707570) { parent = root; continue; }
        void *f = factoryFor(record.type);
        if (!f) return 0;
        void *c = at<Make>(f, 0)(&record, parent);
        if (!c) return 0;
        if (end == at<void **>(p, 0x30))
            reinterpret_cast<Append>(page.append)(static_cast<char *>(p) + 0x20, end, &c);
        else *end++ = c;
        if (!root) {
            root = parent = c;
            at<float>(c, 0x30) += *page.margin;
        }
        if (frameSlot<bool (*)(void *)>(c, 4)(c)) parent = c;
    }
    return root != nullptr;
}
bool bindMenus(MenuLayout m, const MmlEngineMenuPages *pages) {
    menu = m;
    const MmlEngineMenus bindings{
        sizeof(MmlEngineMenus),
        [] { return *menu.top; },
        [](void *p, MmlEngineMenuWindow *w) -> int {
            if (!p || !w) return 0;
            w->name = frameSlot<const char *(*)(void *)>(p, 0)(p);
            w->vtable = *static_cast<void **>(p);
            w->command = frameSlot<void *>(p, 9);
            w->parent = at<void *>(p, 8);
            w->active = at<void *>(p, 0x18);
            void *const *items = nullptr;
            w->count = vectorRange(reinterpret_cast<uintptr_t>(p) + menu.controls, &items);
            w->closing = at<unsigned char>(p, menu.closing);
            w->track = w->name && !strcmp(w->name, "freeride") ? at<unsigned>(p, menu.track) : 0;
            w->scale_x = menu.scale[0];
            w->scale_y = menu.scale[1];
            return 1;
        },
        [](void *p, unsigned i, MmlEngineMenuControl *c) -> int {
            void *const *items = nullptr;
            if (!c || !p || i >= vectorRange(reinterpret_cast<uintptr_t>(p) + menu.controls, &items)) return 0;
            void *obj = items[i];
            if (!obj) return 0;
            c->object = obj;
            c->parent = at<void *>(obj, 0x38);
            c->id = at<unsigned>(obj, 8);
            c->flags = at<unsigned>(obj, 12);
            c->tag = frameSlot<unsigned (*)(void *)>(obj, 2)(obj);
            c->text_id = at<unsigned>(obj, 0x10);
            c->text = at<const char *>(obj, 0x18);
            c->x = at<float>(obj, 0x20);
            c->y = at<float>(obj, 0x24);
            c->width = at<float>(obj, 0x28);
            c->height = at<float>(obj, 0x2c);
            c->rel_x = at<float>(obj, 0x30);
            c->rel_y = at<float>(obj, 0x34);
            return 1;
        },
        [](void *p, unsigned id) { frameSlot<int (*)(void *, unsigned)>(p, 9)(p, id); },
        [](void *p, unsigned type, const float *set) -> float {
            if (type == MML_MENU_BOOL) {
                if (set) frameSlot<void (*)(void *, bool)>(p, 23)(p, *set != 0);
                return frameSlot<bool (*)(void *)>(p, 24)(p) ? 1.f : 0.f;
            }
            if (type == MML_MENU_INT) {
                if (set) frameSlot<void (*)(void *, int)>(p, 21)(p, static_cast<int>(*set));
                return static_cast<float>(frameSlot<int (*)(void *)>(p, 22)(p));
            }
            if (set) frameSlot<void (*)(void *, float)>(p, 19)(p, *set);
            return frameSlot<float (*)(void *)>(p, 20)(p);
        },
        [](int saves, unsigned i, unsigned *number, const char **name) -> int {
            auto *v = reinterpret_cast<const uintptr_t *>(menu.manager) + (saves ? 3 : 0);
            const size_t stride = saves ? 0x18 : 0x54;
            if (!v[0] || v[1] < v[0] || v[1] > v[2] || (v[1] - v[0]) % stride ||
                i >= (v[1] - v[0]) / stride) return 0;
            void *row = reinterpret_cast<void *>(v[0] + i * stride);
            *number = at<unsigned>(row, 8);
            *name = saves ? nullptr : &at<char>(row, 0x10);
            return 1;
        },
        [] { return *menu.level; },
        [] { return at<unsigned>(menu.manager, menu.profile); },
        sizeof(MmlEngineMenuWindow), sizeof(MmlEngineMenuControl),
        [](int *x, int *y, float *sx, float *sy) -> int {
            *x = menu.cursor[0]; *y = menu.cursor[1];
            *sx = menu.scale[0]; *sy = menu.scale[1];
            return *menu.top != nullptr;
        }, pages
    };
    return host::EngineMenusBind(&bindings);
}

struct InputLayout {
    void **graph;
    const unsigned char *keyboard;
    void *controls;
    size_t bindings;
    int (*values)(void *, float **, unsigned);
    const float *sensitivity;
};
InputLayout input{};
bool bindInput(const InputLayout &layout, unsigned filters) {
    if (!layout.values || !layout.bindings) return false;
    input = layout;
    const MmlEngineInput bindings{
        sizeof(MmlEngineInput),
        [](unsigned char *keys) {
            if (!*input.graph) return 0;
            memcpy(keys, input.keyboard, 256);
            return 1;
        },
        [](float **held, float **pressed) {
            int n = input.values(input.controls, held, 0);
            return n > 0 && n == input.values(input.controls, pressed, 1) ? n : 0;
        },
        [](int slot, unsigned short *device, unsigned short *code) {
            // C_controls keeps one 12-byte S_control per slot on both architectures.
            const auto *range = &at<uintptr_t>(input.controls, input.bindings);
            if (slot < 0 || !range[0] || range[0] > range[1] || range[1] > range[2] ||
                (range[1] - range[0]) % 12 || size_t(slot) >= (range[1] - range[0]) / 12) return 0;
            auto value = reinterpret_cast<const unsigned short *>(range[0] + 12 * size_t(slot) + 4);
            *device = value[0];
            *code = value[1];
            return 1;
        }, filters, [] { return *input.sensitivity; }
    };
    return host::EngineInputBind(&bindings);
}

// Diagnostic only. MissionLoaded is the first simulation boundary, and
// a mission script can still do synchronous work on subsequent frames.
struct Arrival {
    using Clock = std::chrono::steady_clock;
    Clock::time_point start{}, last{};
    unsigned ticks = 0, renders = 0;
    bool active = false;
    void begin() {
        active = GetEnvironmentVariableW(L"MML_HF1_STATE", nullptr, 0) ||
                 GetEnvironmentVariableW(L"MML_HF1_TRACE", nullptr, 0);
        ticks = renders = 0;
        start = last = Clock::now();
    }
    void mark(bool render) {
        if (!active || (render && (!ticks || renders >= 8))) return;
        auto now = Clock::now();
        if (render) ++renders;
        else ++ticks;
        HLOG("Hf1 arrival: %s %u open %.3f ms since tick %.3f ms",
             render ? "render" : "tick", render ? renders : ticks,
             std::chrono::duration<double, std::milli>(now - start).count(),
             std::chrono::duration<double, std::milli>(now - last).count());
        if (!render) last = now;
        if (ticks >= 12) active = false;
    }
} arrival;
void begin(void *, const char *name) {
    arrival.begin();
    mml_engine_open(host::AcpToUtf8(name).c_str());
    loadArchives(name);
}
void resume() {
    if (host::MissionState() == MML_MISSION_PAUSED) mml_engine_pause(0);
}
void end() {
    arrival.active = false;
    resume();
    closeArchives();
    mml_engine_close();
}
// Compare moving checkpoints on the same simulation boundary. The first
// external player query may arrive several ticks after SaveGameLoad returns.
unsigned remainingSamples;
void samplePlayer(const char *phase, int ms, bool allCars) {
    void *m = fields.mission ? *fields.mission : nullptr;
    void *g = m ? at<void *>(m, fields.game) : nullptr;
    void *p = g ? at<void *>(g, fields.player) : nullptr;
    if (!p || !cars.size) {
        HLOG("Hf1 state: %s %d no player yet", phase, ms);
        return;
    }
    void *const *list = nullptr;
    unsigned n = vectorRange(fields.actors, &list), i = 0;
    while (i != n && list[i] != p) ++i;
    if (i == n) {
        HLOG("Hf1 state: %s %d player not registered", phase, ms);
        return;
    }
    const auto type = at<int>(p, fields.type);
    if (type != 2 && type != 3 && type != 27) return;
    void *vehicle = at<void *>(p, fields.vehicle);
    const float *pos = &at<float>(p, fields.position);
    float origin[3]{}, velocity[3]{};
    bool seated = false;
    for (unsigned j = 0; j != n; ++j) {
        void *a = list[j];
        if (!a || (!allCars && a != vehicle) || at<int>(a, fields.type) != 4) continue;
        auto *v = static_cast<char *>(a) + cars.vehicle;
        const auto *speed = &at<float>(v, cars.vehVelocity);
        if (a == vehicle) {
            memcpy(origin, &at<float>(v, cars.vehPos), sizeof origin);
            memcpy(velocity, speed, sizeof velocity);
            seated = true;
        }
        if (allCars) {
            const auto *xyz = &at<float>(v, cars.vehPos);
            void *f = at<void *>(a, fields.frame);
            const char *name = f ? at<const char *>(f, fields.name) : nullptr;
            HLOG("Hf1 pose: %u %.80s %.9g %.9g %.9g velocity %.9g %.9g %.9g",
                 j, name ? name : "-", xyz[0], xyz[1], xyz[2], speed[0], speed[1], speed[2]);
        }
    }
    HLOG("Hf1 state: %s %d pos %.9g %.9g %.9g health %.9g car %d velocity %.9g %.9g %.9g origin %.9g %.9g %.9g",
         phase, ms, pos[0], pos[1], pos[2], at<float>(p, fields.health), seated,
         velocity[0], velocity[1], velocity[2], origin[0], origin[1], origin[2]);
}
void update(int ms) {
    arrival.mark(false);
    if (remainingSamples) {
        --remainingSamples;
        samplePlayer("tick", ms, false);
    }
    resume();
    mml_engine_tick(pacing::seconds(ms));
}
void pause() {
    if (host::MissionState() == MML_MISSION_RUNNING) mml_engine_pause(1);
}
} // namespace

bool fileLayerMatches() {
    return bindings() && discovery::archive();
}

namespace {
// LS3DF's sole speed query is an argument to the startup log. Timestamp
// the factory creation already under way instead of spinning for a second.
struct StartupClock {
    using Native = unsigned (*)();
    Native original = nullptr;
    const void *caller = nullptr;
    LARGE_INTEGER start{}, frequency{};
    uint64_t cycles = 0;
    bool installed = false;
} startupClock;

unsigned reportMHz() {
    const auto &s = startupClock;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const auto cycles = __rdtsc();
    const double seconds = double(now.QuadPart - s.start.QuadPart) / s.frequency.QuadPart;
    if (_ReturnAddress() == s.caller && seconds >= .001 && cycles > s.cycles) {
        const double mhz = double(cycles - s.cycles) / (seconds * 1e6);
        if (mhz >= 1 && mhz < 100000) return static_cast<unsigned>(mhz + .5);
    }
    return s.original();
}

void startClock() {
    if (startupClock.installed || GetEnvironmentVariableW(L"MML_HF1_NATIVE_CLOCK", nullptr, 0)) return;
    auto *plan = bindings();
    if (!plan) return;
    auto ls = discovery::scene();
    if (!ls) return;
    const auto &profile = plan->profile;
    auto checked = [&](const char *name) -> unsigned char * {
        const auto &site = profile.at("cpuReport").at(name);
        auto *p = reinterpret_cast<unsigned char *>(ls) + number(site.at(0));
        const auto &prefix = site.at(1).get_ref<const std::string &>();
        return hex(p, prefix.size() / 2) == prefix ? p : nullptr;
    };
    auto *speed = checked("speed"), *call = checked("caller");
    auto &s = startupClock;
    if (!speed || !call || !QueryPerformanceFrequency(&s.frequency) || MH_Initialize() != MH_OK) return;
    s.caller = call + 5;
    QueryPerformanceCounter(&s.start);
    s.cycles = __rdtsc();
    if (MH_CreateHook(speed, reportMHz, reinterpret_cast<void **>(&s.original)) != MH_OK ||
        MH_EnableHook(speed) != MH_OK) {
        MH_Uninitialize();
        return;
    }
    s.installed = true;
}
} // namespace

extern "C" __declspec(dllexport) void __cdecl MmlHf1Factory() {
    try { startClock(); } catch (...) {} // Unreviewed hosts keep their native diagnostic.
}

bool connect() {
    // Complete this private, early MinHook lifetime before installing
    // the normal game hooks. No mod or bridge has started at this point.
    if (startupClock.installed) {
        MH_Uninitialize();
        startupClock = {};
    }
    auto *plan = bindings();
    if (!plan) {
        HWARN("Engine discovery failed: %.2048s", rejection().c_str());
        return false;
    }
    HLOG("Engine discovery %s %s", plan->identity.at("modules").dump().c_str(), plan->report.dump().c_str());
    auto ls = discovery::scene();
    if (!ls) return false;
    const auto &profile = plan->profile;
    const auto &images = profile.at("images");
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto &mission = profile.at("mission");
    auto address = [&](const Json &entry, HMODULE module = nullptr) -> void * {
        auto image = module ? reinterpret_cast<uintptr_t>(module) : base;
        size_t rva = number(entry.at(0));
        std::array<unsigned char, 64> bytes{};
        const auto &prefix = entry.at(1).get_ref<const std::string &>();
        const size_t count = prefix.size() / 2;
        if (!rva || count < 12 || count > bytes.size() || !host::MemRead(image + rva, bytes.data(), count) ||
            hex(bytes.data(), count) != prefix) return nullptr;
        return reinterpret_cast<void *>(image + rva);
    };
    // The frame index also detours LinkTo. Validate its original code and both
    // particle vtables before installing any of the mission hooks.
    bindEffects(profile.at("effectsApi"), reinterpret_cast<uintptr_t>(ls), ls, address);
    bindBodies(profile.at("propBodies"), address);
    if (!bodies.api.size) HLOG("Hf1 prop bodies unavailable.");
    auto function = [&](const char *name) { return address(mission.at("functions").at(name)); };
    auto active = number(mission.at("active"));
    Sites sites{function("Open"), function("Close"), function("Tick"), function("ExecuteMenu"),
                reinterpret_cast<void **>(base + active), number(mission.at("opened")), number(mission.at("name"))};
    // Both special records contain a pointer on disk. Check the actual
    // game import as well as the call instructions before adapting them.
    const auto &segments = profile.at("segments");
    auto *read = static_cast<unsigned char *>(address(segments.at("read")));
    auto *actor = static_cast<unsigned char *>(address(segments.at("actor")));
    auto *corner = static_cast<unsigned char *>(address(segments.at("corner")));
    FARPROC target = nullptr;
    int32_t displacement = 0;
    if (!read || !actor || !corner || !fileLayerMatches() ||
        !host::MemRead(reinterpret_cast<uintptr_t>(read + 2), &displacement, sizeof displacement) ||
        !host::MemRead(reinterpret_cast<uintptr_t>(read + 6 + displacement), &target, sizeof target) ||
        !target || target != GetProcAddress(discovery::archive(), "dtaRead")) {
        HLOG("Unexpected Hf1 segment reader. Mission adapter disabled.");
        return false;
    }
    sites.segments = {read, actor + 20, corner + 16};
    const auto &stores = profile.at("pathNodeStores");
    if (stores.size() != 3) return false;
    for (size_t j = 0; j < 3; ++j) {
        auto *context = static_cast<unsigned char *>(address(stores.at(j)));
        if (!context) {
            HLOG("Unexpected Hf1 path writer. Refusing to edit a modified image.");
            return false;
        }
        sites.pathNodeStores[j] = context + 6;
    }
    const auto &ai = profile.at("aiRestore");
    sites.ai = {address(ai.at("first")), address(ai.at("firstPoint")),
                address(ai.at("second")), address(ai.at("secondPoint")),
                address(ai.at("crouch")), address(ai.at("crouchResult")),
                address(ai.at("normal")), address(ai.at("normalResult"))};
    if (!sites.ai.complete()) {
        HLOG("Unexpected Hf1 waypoint or action reader. Mission adapter disabled.");
        return false;
    }
    void *first = nullptr;
    if (!sites.open || !sites.close || !sites.tick || !sites.menu || !active || !sites.opened ||
        !sites.name || !host::MemRead(base + active, &first, sizeof first)) {
        HLOG("Unexpected Hf1 mission sites. Mission adapter disabled.");
        return false;
    }
    const auto &w = profile.at("world");
    auto field = [&](const char *key) { return number(w.at(key)); };
    const auto &f = profile.at("frames");
    Layout layout{sites.active, base + field("globalActors"), field("game"), field("player"),
                  field("type"), field("frame"), field("alive"), field("vehicle"), field("health"),
                  field("maximum"), field("matrix"), field("flags"), field("name"), field("money"),
                  field("shown"), reinterpret_cast<void *>(base + field("indicators")),
                  reinterpret_cast<decltype(Layout::update)>(GetProcAddress(ls, "?UpdateWMatrixProc@I3D_frame@@AEAAXXZ")),
                  reinterpret_cast<decltype(Layout::scoreSet)>(address(w.at("scoreSet"))),
                  reinterpret_cast<decltype(Layout::setLives)>(address(w.at("setLives"))),
                  field("position"), field("direction"), field("parent"), field("clip"), field("machine"),
                  field("action"), field("fall"), field("velocity"), field("previous"), field("ramp"),
                  reinterpret_cast<decltype(Layout::animTime)>(address(w.at("animTime"))),
                  field("missionActors"), field("temporaryActors"), base + field("traffic"),
                  field("trafficCar"), field("lastCar"),
                  reinterpret_cast<uintptr_t>(ls) + number(f.at("release")), number(f.at("refs")),
                  number(f.at("type")), number(f.at("local")), number(f.at("scale")), number(f.at("rotation")), number(f.at("modelName")),
                  reinterpret_cast<decltype(Layout::makeQuat)>(GetProcAddress(ls, "?Make@S_quat@@QEAAXAEBUS_matrix@@@Z"))};
    const auto &names = profile.at("loadLookup");
    const auto &archive = names.at("archives");
    const auto module = discovery::archive();
    const auto rw = reinterpret_cast<uintptr_t>(module);
    auto *readEntry = address(archive.at("read"), module);
    auto *seekEntry = address(archive.at("seek"), module);
    configureReader({});
    if (readEntry && seekEntry && address(archive.at("absolute"), module) &&
        readEntry == reinterpret_cast<void *>(target) &&
        seekEntry == reinterpret_cast<void *>(GetProcAddress(module, "dtaSeek"))) {
        configureReader({reinterpret_cast<ReadFn>(readEntry), reinterpret_cast<SeekFn>(seekEntry),
            reinterpret_cast<CRITICAL_SECTION *>(rw + number(archive.at("lock"))),
            reinterpret_cast<unsigned char *const *>(rw + number(archive.at("handles"))),
            number(archive.at("stride")), number(archive.at("flags")), number(archive.at("length")),
            number(archive.at("offset")), number(archive.at("position")), number(archive.at("inBlock")),
            reinterpret_cast<uintptr_t>(address(archive.at("openEntry"), module)),
            rw + number(archive.at("openEnd"))});
    }
    sites.lookup = {address(names.at("find"), ls), address(names.at("cache")), address(names.at("collision")),
                    address(names.at("afterCache")), address(names.at("afterCollision"))};
    sites.lookup.program = address(names.at("program"));
    sites.lookup.afterProgram = address(names.at("afterProgram"));
    wchar_t tier[32]{};
    if (GetEnvironmentVariableW(L"MML_HF1_LOAD", tier, static_cast<DWORD>(std::size(tier))) >= std::size(tier))
        tier[0] = 0;
    configureSamples(nullptr);
    if (load_lookup::mode() != load_lookup::Mode::Native && wcscmp(tier, L"previous")) {
        const auto &c = names.at("frameChanges");
        sites.lookup.changes = {address(c.at("link"), ls), address(c.at("unlink"), ls),
            address(c.at("name"), ls), address(c.at("model"), ls), address(c.at("reset"), ls),
            address(c.at("copy"), ls), address(c.at("image"), ls)};
        sites.lookup.child = address(c.at("child"), ls);
        sites.lookup.afterChild = address(c.at("afterChild"));
        sites.lookup.modelSlot = address(c.at("modelSlot"));
        if (sites.lookup.modelSlot && wcscmp(tier, L"no-preload") && wcscmp(tier, L"no-ready") &&
            wcscmp(tier, L"no-props") && wcscmp(tier, L"no-scenery"))
            sites.lookup.sceneFrame = address(names.at("sceneFrame"));
        if (sites.lookup.modelSlot && wcscmp(tier, L"no-preload") && wcscmp(tier, L"no-ready") &&
            wcscmp(tier, L"no-props") && wcscmp(tier, L"no-actors")) {
            auto &a = sites.lookup.actors;
            const auto &spec = names.at("actorFrames");
            a.create = address(spec.at("create"), ls);
            a.trafficLocal = plan->trafficLocal;
            constexpr const char *actorSites[]{"traffic", "garage", "restore", "police", "person", "walker"};
            for (unsigned i = 0; i < std::size(actorSites); ++i) {
                auto *site = static_cast<unsigned char *>(address(spec.at(actorSites[i])));
                if (!site) { a = {}; break; }
                a.calls[i] = site + (i == 3 ? 15 : 14);
            }
        }
        if (sites.lookup.modelSlot && wcscmp(tier, L"no-preload") && wcscmp(tier, L"no-ready") &&
            wcscmp(tier, L"no-placements")) {
            const auto &b = names.at("placements");
            sites.lookup.placements = {address(b.at("begin")), address(b.at("finish")), address(b.at("grow"))};
        }
        if (wcscmp(tier, L"no-preload") && wcscmp(tier, L"no-ready") && wcscmp(tier, L"no-samples")) {
            const auto &pcm = names.at("samples");
            auto *driver = static_cast<unsigned char *>(address(pcm.at("driver"), ls));
            auto *caller = static_cast<unsigned char *>(address(pcm.at("caller"), ls));
            auto *create = address(pcm.at("create"), ls), *finish = address(pcm.at("finish"), ls);
            if (driver && caller && create && finish) {
                int32_t driverOffset;
                memcpy(&driverOffset, driver + 3, sizeof driverOffset);
                configureSamples(reinterpret_cast<void *const *>(driver + 7 + driverOffset));
                sites.lookup.samples = {create, finish, caller + 3};
                if (wcscmp(tier, L"native-sources")) {
                    const auto &s = names.at("sourceSearch");
                    sites.lookup.sources = {address(s.at("scan"), ls), address(s.at("hit"), ls), address(s.at("miss"), ls)};
                }
            }
        }
        sites.lookup.gameInit = address(names.at("gameInit"));
        if (wcscmp(tier, L"native-diff")) sites.lookup.diff = address(names.at("diff"));
        if (GetEnvironmentVariableW(L"MML_HF1_TRACE", nullptr, 0))
            sites.lookup.soundOpen = address(names.at("soundOpen"), ls);
        const auto &s = names.at("resourceSearch");
        sites.lookup.search = {address(s.at("scan")), address(s.at("hit")), address(s.at("miss"))};
        if (wcscmp(tier, L"textures-native")) {
            const auto &t = names.at("textureSearch");
            sites.lookup.textures = {address(t.at("scan"), ls), address(t.at("hit"), ls), address(t.at("miss"), ls)};
            sites.lookup.textureClose = address(t.at("close"), ls);
            if (wcscmp(tier, L"native-pixels")) {
                sites.lookup.pixelWriter = pixelWriter(ls, address(t.at("createClose"), ls));
                if (!sites.lookup.pixelWriter) HLOG("Hf1 dither: unknown converter, using native pixels");
            }
            sites.lookup.textureTable = reinterpret_cast<const void *>(reinterpret_cast<uintptr_t>(ls) + number(t.at("table")));
            if (load_lookup::mode() == load_lookup::Mode::Fast && wcscmp(tier, L"no-transfer") &&
                wcscmp(tier, L"progress") && wcscmp(tier, L"blink")) {
                sites.lookup.textureMethods = reinterpret_cast<const unsigned char *>(ls) + number(t.at("textureMethods"));
                sites.lookup.graphMethods = reinterpret_cast<const unsigned char *>(ls) + number(t.at("graphMethods"));
                sites.lookup.textureLock = address(t.at("lock"), ls);
                auto *call = static_cast<unsigned char *>(address(t.at("createClose"), ls));
                if (call) sites.lookup.afterCreateClose = call + 3;
            }
        }
        const auto &v = names.at("settle");
        const auto &vehicleLayout = profile.at("cars");
        auto *init = static_cast<unsigned char *>(address(v.at("init")));
        auto *step = static_cast<unsigned char *>(address(v.at("step")));
        auto *garage = static_cast<unsigned char *>(address(v.at("garage")));
        if (init && step && garage && wcscmp(tier, L"lookup"))
            sites.lookup.settle = {address(profile.at("factory").at("calm")), address(v.at("tick")),
                init + 5, step + 5, number(v.at("wake")), number(vehicleLayout.at("vehPos")),
                number(vehicleLayout.at("vehTurn")), number(vehicleLayout.at("vehVelocity")),
                address(v.at("add")), garage + 5, number(vehicleLayout.at("vehicle")), number(v.at("garageActor"))};
        const auto &commands = v.at("script");
        if (commands.size() == std::size(sites.lookup.settle.afterScript))
            for (size_t j = 0; j < commands.size(); ++j)
                if (auto *call = static_cast<unsigned char *>(address(commands.at(j))))
                    sites.lookup.settle.afterScript[j] = call + 5;
        const auto &parking = v.at("parking");
        if (parking.size() == std::size(sites.lookup.settle.afterParking) &&
            wcscmp(tier, L"no-park") && wcscmp(tier, L"progress") && wcscmp(tier, L"blink"))
            for (size_t j = 0; j < parking.size(); ++j)
                if (auto *call = static_cast<unsigned char *>(address(parking.at(j))))
                    sites.lookup.settle.afterParking[j] = call + 5;
        if (load_lookup::mode() == load_lookup::Mode::Fast && wcscmp(tier, L"no-streaming") &&
            wcscmp(tier, L"no-grid") && wcscmp(tier, L"progress") && wcscmp(tier, L"blink"))
            if (auto *call = static_cast<unsigned char *>(address(v.at("grid"))))
                sites.lookup.settle.afterGrid = call + 5;
        if (load_lookup::mode() == load_lookup::Mode::Fast && wcscmp(tier, L"no-streaming") &&
            wcscmp(tier, L"no-placeholders") && wcscmp(tier, L"progress") && wcscmp(tier, L"blink"))
            if (auto *call = static_cast<unsigned char *>(address(v.at("createSaved")))) {
                auto &calm = sites.lookup.settle;
                calm.afterSaved = call + 5;
                calm.type = field("type");
                calm.frame = field("frame");
                calm.name = field("name");
                calm.local = number(f.at("local"));
            }
    }
    const auto &steps = names.at("intermediate");
    auto *capture = static_cast<unsigned char *>(address(names.at("captureCheck")));
    if (capture) {
        const auto &p = profile.at("pacing");
        const auto &startup = names.at("startup");
        auto after = [&](const char *key, size_t length) -> const void * {
            auto *site = static_cast<unsigned char *>(address(p.at(key)));
            return site ? site + length : nullptr;
        };
        int32_t offset;
        memcpy(&offset, capture + 2, sizeof offset);
        sites.pacing = {address(startup.at("timer"), ls), address(startup.at("present"), ls),
                        after("gameClock", 18), after("gameDisplay", 3), after("menuClock", 20),
                        after("menuDisplay", 3), after("raceClock", 17), after("raceDisplay", 3),
                        after("creditsClock", 20), after("creditsDisplay", 3), capture + 7 + offset};
        auto block = [&](const Json &entry, HMODULE module = nullptr) -> MotionBlock {
            auto *first = address(entry, module);
            if (!first) return {};
            auto role = module ? discovery::Scene : discovery::Game;
            auto at = static_cast<discovery::Rva>(number(entry.at(0)));
            auto i = plan->resumes.find({role, at});
            if (i == plan->resumes.end()) return {};
            const auto image = module ? reinterpret_cast<uintptr_t>(module) : base;
            return {first, reinterpret_cast<void *>(image + i->second)};
        };
        auto &motion = sites.pacing.motion;
        motion = {address(p.at("movement")), address(p.at("vehicle")), address(p.at("vehicleUpdate")),
                  address(p.at("sweep")), address(p.at("inOwner")), address(p.at("rotation"), ls)};
        motion.decelerate = address(p.at("decelerate"));
        motion.roughness = address(p.at("roughness"));
        const auto &drive = p.at("drive");
        if (address(drive.at("driver")) && address(drive.at("beforeDrive")) &&
            address(drive.at("forward")) && address(drive.at("reverse")) &&
            address(drive.at("driveSpeed")) && address(drive.at("clutch")) &&
            address(drive.at("driveTime")) && address(drive.at("brakeReverse")) &&
            address(drive.at("setSteer")) && address(drive.at("steerMode")) && address(drive.at("steerLimit")) &&
            address(drive.at("steerMax")) && address(drive.at("steerBack")) &&
            address(drive.at("steerApply")) && address(drive.at("steerNormal")) &&
            address(drive.at("wakeThrottle")) && address(drive.at("wakeSet")) &&
            address(drive.at("gearInput")) && address(drive.at("turnRate")) && address(drive.at("driveWake")))
            motion.drive = {address(drive.at("pedals")), address(drive.at("throttle")), address(drive.at("brake")),
                            address(drive.at("driveStart")), address(drive.at("driveEnd")),
                            address(drive.at("steer")), address(drive.at("steerCall"))};
        const auto &pedals = p.at("pedals");
        if (address(pedals.at("previousSolve")) && address(pedals.at("brakeInput")) &&
            address(pedals.at("brakeLimit")) && address(pedals.at("parkingInput")) &&
            address(pedals.at("parkingForce")) && address(pedals.at("brakeRestore"))) {
            auto *once = static_cast<unsigned char *>(address(pedals.at("forceOnce")));
            auto *repeat = static_cast<unsigned char *>(address(pedals.at("forceRepeat")));
            motion.singleSolve = once ? once + 5 : nullptr;
            motion.repeatedSolve = repeat ? repeat + 5 : nullptr;
            if (address(pedals.at("clutchCheck")) && address(pedals.at("clutchGate")) &&
                address(pedals.at("clutchIdle")) && address(pedals.at("clutchRelease")))
                motion.clutchSelect = address(pedals.at("clutchSelect"));
            if (address(pedals.at("velocitySum")) && address(pedals.at("turnSum")) &&
                address(pedals.at("zeroTravel")) && address(pedals.at("turnDelta")) &&
                address(pedals.at("carHold"))) motion.displacement = block(pedals.at("displacement"));
            motion.manualBrake = address(pedals.at("manualBrake"));
            motion.autoBrake = address(pedals.at("autoBrake"));
            motion.reverseBrake = address(pedals.at("reverseBrake"));
            motion.parkingBrake = address(pedals.at("parkingBrake"));
        }
        const auto &road = p.at("road");
        if (address(road.at("wheelTime")) && address(road.at("wheelLoad")) && address(road.at("wheelSpring")) &&
            address(road.at("wheelTable")) && address(road.at("travelSum")) && address(road.at("patchHeight")) &&
            address(road.at("profileCheck")) && address(road.at("profileChange")) &&
            address(road.at("profileMaterial")) && address(road.at("profileOffset"))) {
            auto *launch = static_cast<unsigned char *>(address(road.at("wheelLaunch")));
            auto *rolling = static_cast<unsigned char *>(address(road.at("wheelRolling")));
            motion.road = {address(road.at("wheelTest")), address(road.at("ownRestart")),
                           address(road.at("matRestart")),
                           {address(road.at("seedX")), address(road.at("seedY")), address(road.at("seedZ")),
                            address(road.at("surfaceX")), address(road.at("surfaceY")), address(road.at("surfaceZ"))},
                           launch ? launch + 25 : nullptr, rolling ? rolling + 29 : nullptr};
            if (address(road.at("wheelSurface")) && address(road.at("wheelPoint")) &&
                address(road.at("wheelIndex"))) motion.road.rate = address(road.at("wheelRate"));
        }
        motion.accelerate = address(p.at("accelerate"));
        motion.turn = address(p.at("turn"));
        motion.turnLimit = address(p.at("turnLimit"));
        motion.recoil = address(p.at("recoil"));
        motion.alpha = address(p.at("playerAlpha"));
        motion.playerRate = address(p.at("playerSpeed"));
        motion.cameraTime = address(p.at("cameraTime"));
        motion.cameraLook = address(p.at("cameraLook"));
        const auto &follow = p.at("following");
        auto history = [&](const char *key, int length) -> float * {
            auto *site = static_cast<unsigned char *>(address(follow.at(key)));
            if (!site) return nullptr;
            int32_t displacement;
            memcpy(&displacement, site + length - 4, 4);
            return reinterpret_cast<float *>(site + length + displacement);
        };
        if (address(follow.at("owner")) && address(follow.at("mode")) && address(follow.at("step")) &&
            address(follow.at("carSpeed")) && address(follow.at("walkInput")) &&
            address(follow.at("walkTime")) && address(follow.at("walkOut")) && address(follow.at("frontIn")) &&
            address(follow.at("frontOut")) && address(follow.at("aroundIn")) && address(follow.at("aroundOut")) &&
            address(follow.at("velocityIn")) && address(follow.at("velocityOut")) && address(follow.at("cabinOut")) &&
            address(follow.at("pitchOut")) && address(follow.at("velocityPitchOut")))
            motion.following = {block(follow.at("foot")), block(follow.at("behind")), block(follow.at("around")),
                                block(follow.at("velocity")), block(follow.at("cabin")), block(follow.at("pitch")),
                                block(follow.at("velocityPitch")), history("oldDir", 8), history("oldPos", 9),
                                history("oldDistance", 9), history("oldCabin", 8), history("stability", 8)};
        motion.scriptInterval = address(p.at("scriptInterval"));
        const auto &rigid = p.at("rigid");
        const auto *normal = static_cast<unsigned char *>(address(rigid.at("normal")));
        if (normal && address(rigid.at("passes")) && address(rigid.at("parts")) &&
            address(rigid.at("position")) && address(rigid.at("velocity")) &&
            address(rigid.at("drag")) && address(rigid.at("contact")) &&
            address(rigid.at("retry")) && address(rigid.at("push")) && address(rigid.at("impulse"))) {
            motion.rigid = {address(rigid.at("ai")), address(rigid.at("time")), address(rigid.at("step")),
                            address(rigid.at("wait")), normal + 0x1a};
        }
        const auto &objects = p.at("fragments");
        const auto *box = static_cast<unsigned char *>(address(objects.at("boxMotion")));
        const auto *wheel = static_cast<unsigned char *>(address(objects.at("wheelMotion")));
        if (address(objects.at("ticks")) && address(objects.at("debrisForce")) &&
            address(objects.at("glassForce")) && address(objects.at("bodyClamps")) &&
            address(objects.at("bodyInputs")) && address(objects.at("bodyCommit")) &&
            address(objects.at("boxMass")) && address(objects.at("boxForce")) &&
            address(objects.at("wheelContact")) && address(objects.at("wheelForce")) &&
            address(objects.at("wheelStep")) && address(objects.at("wheelReach")) && box && wheel) {
            motion.fragments = {address(objects.at("debrisTime")), address(objects.at("glassTime")),
                                address(objects.at("debrisMove")), address(objects.at("glassMove")),
                                address(objects.at("bodyRun")), address(objects.at("bodyTime")),
                                address(objects.at("bodyShow")), address(objects.at("bodyRest")),
                                address(objects.at("bodyMove")), box + 0x2f, wheel + 0x29};
        }
        if (address(p.at("blockAge"))) {
            motion.blockEntry = address(p.at("blockEntry"));
            motion.blockCommand = address(p.at("blockCommand"));
            motion.blockReturn = address(p.at("blockReturn"));
            motion.blockDelay = address(p.at("blockDelay"));
            motion.blockFade = address(p.at("blockFade"));
            motion.blockVolume = address(p.at("blockVolume"));
        }
        motion.projectile = address(p.at("projectile"));
        motion.shot = {address(p.at("shotDynamic")), address(p.at("shotBox")),
                       address(p.at("shotSkeleton")), address(p.at("shotRank")),
                       after("shotTrace", 17), after("shotAabb", 19),
                       after("shotObb", 21), after("shotBody", 23)};
        if (address(p.at("scatterEnd")) && address(p.at("scatterStride"))) {
            motion.shot.scatter = address(p.at("scatter"));
            motion.shot.spring = block(p.at("scatterStep"));
            motion.shot.hit = address(p.at("scatterHit"));
            motion.shot.line = after("scatterLine", 25);
        }
        motion.trials = {address(p.at("trialRandom")), address(p.at("trialPanic")), address(p.at("trialScream")),
                         address(p.at("trialCrouch")), address(p.at("trialStumble")), address(p.at("trialIdle")),
                         address(p.at("trialLook")), address(p.at("trialSearch")), address(p.at("trialBack")),
                         address(p.at("trialHorn"))};
        if (address(p.at("pedVelocity")) && address(p.at("pedStride")) &&
            address(p.at("pedCommit")) && address(p.at("pedFrame"))) {
            motion.pedTime = address(p.at("pedTime"));
            motion.pedStep = address(p.at("pedStep"));
            motion.pedFade = address(p.at("pedFade"));
            motion.pedFall = address(p.at("pedFall"));
            motion.pedDrop = address(p.at("pedDrop"));
        }
        motion.fuel = address(p.at("fuel"));
        motion.fuelLeak = address(p.at("fuelLeak"));
        motion.chassis = address(p.at("chassis"));
        motion.chassisHit = address(p.at("chassisHit"));
        if (address(p.at("turnStart"))) motion.turnAngle = address(p.at("turnAngle"));
        auto *weatherCall = static_cast<unsigned char *>(address(p.at("weatherCall"), ls));
        auto *weatherTime = static_cast<unsigned char *>(address(p.at("weatherTime"), ls));
        if (weatherCall && weatherTime && address(p.at("weatherSector"), ls) &&
            address(p.at("weatherCount"), ls) && address(p.at("weatherDensity"), ls) &&
            address(p.at("weatherStride"), ls)) {
            int32_t rel;
            memcpy(&rel, weatherTime + 2, 4);
            motion.weather = {address(p.at("weather"), ls), weatherCall + 8,
                              reinterpret_cast<unsigned *>(weatherTime + 6 + rel),
                              address(p.at("weatherRain"), ls), address(p.at("weatherAlpha"), ls),
                              address(p.at("weatherWind"), ls), block(p.at("weatherSway"), ls)};
        }
        if (address(p.at("fireStep")) && address(p.at("fireHeld"))) {
            motion.fireEnd = address(p.at("fireEnd"));
            motion.fireRestart = address(p.at("fireRestart"));
            motion.fireFoot = address(p.at("fireFoot"));
            motion.fireCar = address(p.at("fireCar"));
        }
        if (address(p.at("ramp")) && address(p.at("lastVelocity")))
            motion.stride = address(p.at("stride"));
        if (address(p.at("groundProbe")) && address(p.at("support")) &&
            address(p.at("normal")) && address(p.at("contactResult")))
            motion.travel = address(p.at("travel"));
        if (address(p.at("fallVelocity")) && address(p.at("landing"))) motion.airProbe = address(p.at("airProbe"));
        const auto &rec = p.at("record");
        if (address(p.at("speedKey")) && address(rec.at("table")) &&
            address(rec.at("slope")) && address(rec.at("keys"))) motion.scale = address(p.at("scaleTime"));
        motion.record = {
            address(rec.at("tick")), address(rec.at("eye")), address(rec.at("target")),
            block(rec.at("eyePoint")), block(rec.at("atPoint")), address(rec.at("direction")),
            address(rec.at("human")), address(rec.at("blend")), address(rec.at("track")),
            address(rec.at("actor")), address(rec.at("vehicle")), address(rec.at("speed")), address(rec.at("prop")),
            address(rec.at("humanStart")), address(rec.at("actorStart")),
            block(rec.at("vehicleStart")), block(rec.at("propStart"))};
        const auto &anim = p.at("animation");
        auto caller = [&](const char *name, int size, HMODULE module = nullptr) -> const void * {
            auto *site = static_cast<unsigned char *>(address(anim.at(name), module));
            return site ? site + size : nullptr;
        };
        motion.animation = {
            address(anim.at("tickModel"), ls), address(anim.at("tickSet"), ls),
            address(anim.at("position"), ls), address(anim.at("rotation"), ls), address(anim.at("scale"), ls),
            address(anim.at("blend")), address(anim.at("transition")), address(anim.at("weight")),
            address(anim.at("previous")), address(anim.at("rest")), address(anim.at("left")),
            caller("scene", 17), {caller("mission", 15), caller("human", 15), caller("external", 8),
            caller("dog", 8), caller("ped", 5), caller("pedLeft", 9), caller("pedRight", 9),
            caller("pedWalking", 13), caller("tickFrames", 19, ls), caller("recordHuman", 12),
            caller("recordActor", 8), caller("pump", 15), caller("pumpHandle", 15), caller("rail", 8)}};
        const auto &camera = p.at("menuCamera");
        auto scalar = [&](const char *key, int length = 8) -> float * {
            auto *site = static_cast<unsigned char *>(address(camera.at(key)));
            if (!site) return nullptr;
            int32_t displacement;
            memcpy(&displacement, site + length - 4, 4);
            return reinterpret_cast<float *>(site + length + displacement);
        };
        if (address(camera.at("caller")))
            motion.menu = {address(camera.at("tick")), scalar("angle"), scalar("scale"), scalar("eye"),
                           scalar("speed"), scalar("goal"), scalar("target"), scalar("targetSpeed", 9),
                           scalar("targetGoal")};
        if (p.at("contact").size() == std::size(motion.contact))
            for (size_t i = 0; i != std::size(motion.contact); ++i)
                motion.contact[i] = address(p.at("contact").at(i));
        if (!sites.pacing.complete() || !motion.complete() || !address(p.at("movementState"))) sites.pacing = {};
    }
    if (capture && steps.size() == std::size(sites.lookup.intermediate)) {
        int32_t offset;
        memcpy(&offset, capture + 2, sizeof offset);
        sites.lookup.capture = capture + 7 + offset;
        sites.lookup.progress = address(names.at("progress"));
        sites.lookup.skipProgress = load_lookup::mode() == load_lookup::Mode::Fast &&
            wcscmp(tier, L"previous") && wcscmp(tier, L"progress");
        const auto &startup = names.at("startup");
        auto &st = sites.lookup.startup;
        auto *wait = static_cast<unsigned char *>(address(startup.at("wait")));
        auto *garage = static_cast<unsigned char *>(address(startup.at("garage")));
        auto *clear = static_cast<unsigned char *>(address(startup.at("clear")));
        if (sites.lookup.skipProgress && wait && garage && clear && wcscmp(tier, L"blink")) {
            st.present = address(startup.at("present"), ls);
            st.voices = reinterpret_cast<decltype(st.voices)>(address(startup.at("voices"), ls));
            st.wait = wait + 13;
            st.garage = garage + 13;
            st.clear = clear + 13;
        }
        if (sites.lookup.changes.complete() && wcscmp(tier, L"blink") && wcscmp(tier, L"progress") &&
            address(startup.at("hidden")) && address(startup.at("init"))) {
            st.mode = load_lookup::mode();
            st.hidden = 0xb8;
            st.afterFind = address(startup.at("afterFind"));
            st.afterTimer = address(startup.at("afterTimer"));
            st.firstFrame = wcscmp(tier, L"native-first") != 0;
            st.reuseNames = wcscmp(tier, L"no-warm-names") && wcscmp(tier, L"per-tick");
            if (st.mode == load_lookup::Mode::Fast && wcscmp(tier, L"full-draw") && wcscmp(tier, L"per-tick")) {
                st.afterRender = address(startup.at("afterRender"));
                st.getState = reinterpret_cast<decltype(st.getState)>(address(startup.at("getState"), ls));
                st.setState = reinterpret_cast<decltype(st.setState)>(address(startup.at("setState"), ls));
                if (st.afterRender && address(startup.at("unlocked"))) {
                    auto after = [&](const char *key) -> const void * {
                        auto *p = static_cast<unsigned char *>(address(startup.at(key)));
                        return p ? p + 5 : nullptr;
                    };
                    const bool fastEntry = wcscmp(tier, L"no-streaming") != 0;
                    st.entry = {address(startup.at("presentSkip")), address(startup.at("walk")),
                        address(startup.at("drive")), address(startup.at("passenger")), after("controlsCall"),
                        layout.player, address(startup.at("blockTick")), address(startup.at("blockRange")),
                        after("inner"), after("initBlocks"), after("loopBlocks"),
                        fastEntry && wcscmp(tier, L"no-early"), fastEntry && wcscmp(tier, L"no-blocks"),
                        after("scriptBlocks")};
                    // Checked above at the C_player::AI lock test. The timer
                    // reads this byte only after an early world submission.
                    if (st.entry.early && wcscmp(tier, L"no-lock-clock")) st.entry.playerLock = 0xd52;
                    st.entry.combineLocked = st.entry.playerLock && wcscmp(tier, L"no-lock-batch");
                    if (fastEntry && sites.lookup.skipProgress && wcscmp(tier, L"no-loading-art"))
                        st.entry.progressArt = address(startup.at("progressArt"));
                    if (fastEntry && address(startup.at("faceVector")) && address(startup.at("faceStep"))) {
                        st.entry.afterGrant = after("grantCall");
                        if (st.entry.afterGrant) st.entry.grant = address(startup.at("grant"));
                        st.entry.compactFaces = wcscmp(tier, L"no-faces") != 0;
                        st.entry.checkFaces = !wcscmp(tier, L"check-faces");
                    }
                    if (fastEntry && wcscmp(tier, L"no-init-draw"))
                        if (auto *p = static_cast<unsigned char *>(address(startup.at("initRender"))))
                            st.entry.afterInitRender = p + 6;
                    if (fastEntry && wcscmp(tier, L"no-lightmaps") && address(startup.at("lightSeek")))
                        st.entry.lighting = {address(startup.at("lightCall")), address(startup.at("lightLoad"), ls),
                            address(startup.at("lightClear"), ls), address(startup.at("lightCopy"), ls),
                            address(startup.at("lightRead"), ls)};
                    st.entry.deferSpatial = fastEntry && wcscmp(tier, L"no-spatial");
                    st.entry.shareSource = fastEntry && wcscmp(tier, L"no-shared-ref");
                    st.entry.extraScenery = fastEntry && wcscmp(tier, L"no-extra-scenery");
                    if (fastEntry && sites.lookup.actors.create && sites.lookup.sceneFrame &&
                        wcscmp(tier, L"no-change-models")) {
                        if (auto *p = static_cast<unsigned char *>(address(startup.at("changeCreate")))) {
                            st.entry.changeCreate = p + 9;
                            st.entry.checkChanges = !wcscmp(tier, L"check-change-models");
                        }
                    }
                    if (fastEntry && wcscmp(tier, L"no-sequence")) {
                        if (auto *p = static_cast<unsigned char *>(address(startup.at("sequenceCall")))) {
                            st.entry.sequence = address(startup.at("sequence"));
                            st.entry.afterSequence = p + 5;
                        }
                    }
                    if (fastEntry && wcscmp(tier, L"no-bin")) {
                        if (auto *p = static_cast<unsigned char *>(address(startup.at("binCall"))))
                            st.entry.scene = {address(startup.at("binOpen")), address(startup.at("binSlot")),
                                address(startup.at("binCollect")), address(startup.at("binOmni")), p + 5,
                                !wcscmp(tier, L"check-bin")};
                        if (wcscmp(tier, L"no-scene-cursor")) {
                            if (auto *p = static_cast<unsigned char *>(address(startup.at("binHeader"))))
                                st.entry.scene.afterHeader = p + 9;
                            if (wcscmp(tier, L"no-model-cursor"))
                                if (auto *p = static_cast<unsigned char *>(address(startup.at("modelHeader"), ls)))
                                    st.entry.scene.afterModelHeader = p + 7;
                        }
                    }
                    if (fastEntry && wcscmp(tier, L"no-walk") && address(startup.at("enumReset"), ls) &&
                        address(startup.at("enumRemoved"), ls))
                        st.entry.traversal = {address(startup.at("enumFrames"), ls), address(startup.at("enumNode"), ls),
                            reinterpret_cast<void *volatile *>(reinterpret_cast<uintptr_t>(ls) + number(startup.at("enumSlot"))),
                            !wcscmp(tier, L"check-walk")};
                    if (fastEntry && wcscmp(tier, L"no-sectors"))
                        st.entry.sectors = {
                            address(startup.at("addSound"), ls), address(startup.at("removeSound"), ls),
                            address(startup.at("popSound"), ls), address(startup.at("addMiss"), ls),
                            address(startup.at("addFound"), ls), address(startup.at("removeMiss"), ls),
                            address(startup.at("removeFound"), ls), address(startup.at("popMiss"), ls),
                            address(startup.at("popLast"), ls), address(startup.at("popMiddle"), ls),
                            !wcscmp(tier, L"check-sectors")};
                    if (fastEntry && wcscmp(tier, L"no-vb"))
                        st.entry.buffers = {address(startup.at("vertexScan"), ls), address(startup.at("vertexFirst"), ls),
                            address(startup.at("vertexNew"), ls), address(startup.at("vertexDestroy"), ls),
                            !wcscmp(tier, L"check-vb")};
                    if (fastEntry && wcscmp(tier, L"no-ib"))
                        st.entry.indices = {address(startup.at("indexScan"), ls), address(startup.at("indexFirst"), ls),
                            address(startup.at("indexNew"), ls), address(startup.at("indexDestroy"), ls),
                            !wcscmp(tier, L"check-ib")};
                    if (fastEntry && wcscmp(tier, L"no-commands")) {
                        st.entry.entityDecode = address(startup.at("entityDecode"));
                        st.entry.checkCommands = !wcscmp(tier, L"check-commands");
                    }
                    if (fastEntry && wcscmp(tier, L"no-stock")) {
                        st.entry.gameNew = address(startup.at("gameNew"));
                        st.entry.engineNew = address(startup.at("engineNew"), ls);
                        st.entry.gameMalloc = address(startup.at("gameMalloc"));
                        st.entry.engineMalloc = address(startup.at("engineMalloc"), ls);
                        st.entry.gameFree = address(startup.at("gameFree"));
                        st.entry.engineFree = address(startup.at("engineFree"), ls);
                        st.entry.stock = true;
                        st.entry.checkStock = !wcscmp(tier, L"check-stock");
                        st.entry.earlyStock = wcscmp(tier, L"no-early-ui") && wcscmp(tier, L"no-priority");
                    }
                    if (!st.entry.complete()) st.entry = {};
                }
            }
            if (st.mode == load_lookup::Mode::Fast && wcscmp(tier, L"no-clock"))
                st.timer = address(startup.at("timer"), ls);
            if (st.mode == load_lookup::Mode::Fast && wcscmp(tier, L"no-voices") &&
                address(names.at("soundOpen"), ls))
                st.duplicate = address(names.at("duplicate"), ls);
        }
        for (size_t j = 0; j < steps.size(); ++j) {
            auto *call = static_cast<unsigned char *>(address(steps[j]));
            if (!call) { sites.lookup.progress = nullptr; break; }
            sites.lookup.intermediate[j] = call + 5;
        }
    }
    const auto &d = profile.at("draw");
    auto hud = [&](const char *key) { return base + number(d.at(key)); };
    DrawLayout draw{reinterpret_cast<void **>(hud("graph")), reinterpret_cast<void **>(hud("driver")),
                    layout.indicators, reinterpret_cast<const float *>(hud("offset")),
                    reinterpret_cast<const unsigned *>(hud("language")), number(d.at("scale")), number(d.at("fontSize")),
                    reinterpret_cast<decltype(DrawLayout::text)>(address(d.at("OutText"))),
                    reinterpret_cast<decltype(DrawLayout::width)>(address(d.at("TextSize")))};
    sites.hud = draw.hud;
    indicators = {number(d.at("flags")), number(d.at("destination")), number(d.at("textureWidth")),
        reinterpret_cast<decltype(indicators.console)>(address(d.at("ConsoleAddText"))),
        reinterpret_cast<decltype(indicators.help)>(address(d.at("MissionHelpAdd"))),
        reinterpret_cast<decltype(indicators.compass)>(address(d.at("CompassSetDestination"))),
        reinterpret_cast<decltype(indicators.add)>(address(d.at("RadarAddObject"))),
        reinterpret_cast<decltype(indicators.remove)>(address(d.at("RadarRemoveObject")))};
    if (indicators.console && indicators.help && indicators.compass && indicators.add && indicators.remove) {
        sites.getText = address(d.at("GetText"));
        sites.getTextOrNull = address(d.at("GetTextOrNULL"));
        if (!sites.getText || !sites.getTextOrNull) sites.getText = sites.getTextOrNull = nullptr;
    }
    sites.drawAll = draw.text && draw.width ? address(d.at("DrawAll")) : nullptr;
    const auto &r = profile.at("render");
    sites.render = address(r.at("driverRender"), ls);
    const auto &v = r.at("views");
    auto viewOffset = [&](const char *key) { return static_cast<unsigned>(number(v.at(key))); };
    auto viewAddress = [&](const char *key) { return reinterpret_cast<uintptr_t>(ls) + viewOffset(key); };
    sites.views = {address(v.at("audio"),ls), address(v.at("afterAudio"),ls),
                   address(v.at("lens"),ls), address(v.at("next"),ls),
                   reinterpret_cast<const unsigned char *>(viewAddress("callbackActive"))};
    if (!sites.views.audio || !sites.views.afterAudio || !sites.views.lens || !sites.views.next) sites.views = {};
    if (sites.views.audio) {
        const auto &q = v.at("shadowView");
        auto &sh = sites.views.shadow;
        auto get = [&](const Json &value) { return reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(ls) + number(value)); };
        sh.lod = address(q.at("lod"), ls);
        sh.dispatch = address(q.at("dispatch"), ls);
        sh.normals = get(q.at("cullNormals"));
        sh.distances = get(q.at("cullDistances"));
        sh.flags = get(q.at("flags"));
        sh.layout = {sizeof(MmlEngineShadow), static_cast<unsigned>(number(q.at("nearSector"))),
                     static_cast<unsigned>(number(q.at("child"))), static_cast<unsigned>(number(q.at("planes"))),
                     get(q.at("viewport"))};
        for (size_t i = 0; i < std::size(sh.layout.props); ++i) sh.layout.props[i] = get(q.at("properties").at(i));
        if (!sh.lod || !sh.dispatch) sh = {};
    }
    sites.sceneCallback = address(r.at("cbScene"));
    sites.fogProcess = address(r.at("fogProcess"), ls);
    sites.groups = {address(r.at("object"), ls), address(r.at("lit"), ls), address(r.at("billboard"), ls),
                    address(r.at("shadow"), ls), address(r.at("copy"), ls), host::SkinGpuDrawsLod};
    if (!sites.groups.object || !sites.groups.lit || !sites.groups.billboard || !sites.groups.shadow ||
        !sites.groups.copy) sites.groups = {};
    sites.scene = layout.scene = number(r.at("scene"));
    const auto &orderLayout = profile.at("orders");
    auto orderField = [&](const char *key) { return number(orderLayout.at(key)); };
    orders = {orderField("program"), orderField("flags"), orderField("state"), orderField("activity"),
              orderField("chase"), orderField("begin"), orderField("end"), orderField("stride"),
              orderField("driver"), orderField("behavior"), orderField("timer"), orderField("path"),
              orderField("limit"), orderField("cursor"), orderField("resume"), orderField("driverState"),
              orderField("roadSpeeds"), orderField("nodeSize"), orderField("speed"),
              reinterpret_cast<decltype(orders.force)>(address(orderLayout.at("force")))};
    const auto &nav = profile.at("navigation");
    auto navField = [&](const char *name) { return number(nav.at(name)); };
    navigation = {navField("roads"), navField("first"), navField("end"), navField("stride"),
                  navField("web"), navField("nodes"), navField("count"),
                  reinterpret_cast<decltype(navigation.nearest)>(address(nav.at("nearest")))};
    const auto &factoryLayout = profile.at("factory");
    auto actorField = [&](const char *name) { return number(factoryLayout.at(name)); };
    factory = {reinterpret_cast<unsigned *>(base + actorField("count")),
               reinterpret_cast<const char **>(base + actorField("records")), actorField("stride"), actorField("name"),
               actorField("owned"), actorField("skipSave"), actorField("temporary"), actorField("frameOwner"),
               reinterpret_cast<decltype(factory.create)>(address(factoryLayout.at("create"))),
               reinterpret_cast<decltype(factory.add)>(address(factoryLayout.at("add"))),
               reinterpret_cast<decltype(factory.remove)>(address(factoryLayout.at("remove"))),
               reinterpret_cast<decltype(factory.calm)>(address(factoryLayout.at("calm")))};
    {
        const auto &dynamics = profile.at("propDynamics");
        using S = host::dynamics::Sites;
        auto get = [&](const char *key) { return address(dynamics.at(key)); };
        auto data = [&](const char *key, int i = -1) {
            const auto &row = dynamics.at(key);
            return reinterpret_cast<void *>(base + number(i < 0 ? row : row.at(i)));
        };
        host::dynamics::bind({
            get("step"), get("update"), get("done"), reinterpret_cast<void *>(bodies.api.push),
            reinterpret_cast<void *>(factory.add), get("cartridge"), get("walk"),
            address(profile.at("collision").at("sphere")),
            reinterpret_cast<decltype(S::erase)>(get("erase")),
            reinterpret_cast<decltype(S::insert)>(address(profile.at("recovery").at("insert"))),
            reinterpret_cast<decltype(S::invalidate)>(get("invalidate")),
            reinterpret_cast<decltype(S::setState)>(address(profile.at("drops").at("setState"))),
            reinterpret_cast<decltype(S::inverse)>(GetProcAddress(ls, "?Inverse@S_matrix@@QEAA_NAEBU1@@Z")),
            reinterpret_cast<decltype(S::sound)>(get("sound")), data("table"),
            static_cast<void **>(data("brassVoices")), static_cast<const float *>(data("distanceLimit")),
            static_cast<float *>(data("distance")),
            {data("classes", 0), data("classes", 1), data("classes", 2)},
            {data("ejections", 0), data("ejections", 1)}, data("magazine"),
            {data("spheres", 0), data("spheres", 1), data("spheres", 2)}
        });
    }
    const auto &carData = profile.at("cars");
    auto carField = [&](const char *name) { return static_cast<unsigned>(number(carData.at(name))); };
    tyreTypes = reinterpret_cast<void *>(base + number(carData.at("tyres")));
    cars = {sizeof cars,
        carField("vehicle"), carField("vehPos"), carField("vehCentre"),
        carField("vehTurn"), carField("vehMass"), carField("vehVelocity"),
        carField("vehSpeed"), carField("vehRps"), carField("vehRpsMax"),
        carField("vehEngineOn"), carField("vehFuel"), carField("vehFuelTank"),
        carField("vehEngineHealth"), carField("vehEngineHealthMax"), carField("vehSteerMax"),
        carField("vehSteerWanted"), carField("vehSteer"), carField("vehSteerLinearity"),
        carField("vehDirect"), carField("vehGear"), carField("vehEffective"),
        carField("vehGearMax"), carField("vehClutch"), carField("vehAxes"),
        carField("vehFlags"), carField("vehStep"), carField("vehStepMax"),
        carField("vehWheels"), carField("vehWheelCount"), carField("wheelFrame"),
        carField("wheelPoint"), carField("wheelLoad"), carField("wheelNormal"),
        carField("wheelVelocity"), carField("wheelRolling"), carField("wheelForce"),
        carField("wheelSpring"), carField("wheelStiffness"), carField("wheelLength"),
        carField("wheelCompression"), carField("wheelType"), carField("wheelRow"),
        carField("wheelMaterial"), carField("wheelSlip"), carField("wheelFlags"),
        wheelMaterial,
        carField("vehBrake"), carField("vehHandbrake"), carField("vehRatios"),
        carField("wheelMount"), carField("wheelHub"), carField("wheelRadius"), carField("wheelFlat"),
        carField("wheelExtend"), carField("wheelCompress"), carField("wheelLong"), carField("wheelLateral"),
        0, 0};
    // These are independent proofs. Require both gear buttons, the pedal
    // and the mode switch in the same driver's unwind range. The relocation
    // graph also checks that the direct calls lead to the selected setters.
    auto *playerDrive = address(profile.at("loadLookup").at("startup").at("drive"));
    nativeSetGear = reinterpret_cast<decltype(nativeSetGear)>(address(carData.at("setGear")));
    nativeSetClutch = reinterpret_cast<decltype(nativeSetClutch)>(address(carData.at("setClutch")));
    auto inDrive = [&](const char *key) {
        auto site = reinterpret_cast<DWORD64>(address(carData.at(key)));
        DWORD64 module = 0;
        auto *entry = site ? RtlLookupFunctionEntry(site, &module, nullptr) : nullptr;
        return entry && module == base && module + entry->BeginAddress == reinterpret_cast<DWORD64>(playerDrive);
    };
    if (playerDrive && nativeSetGear && nativeSetClutch && inDrive("gearUp") && inDrive("gearDown") &&
        inDrive("clutchInput") && inDrive("modeInput")) {
        cars.player_drive = playerDrive;
        cars.vehAutomatic = carField("vehAutomatic");
        cars.vehClutchValue = carField("vehClutchValue");
        cars.set_gear = setGear;
        cars.set_clutch = setClutch;
    }
    const auto &resourcesData = profile.at("resources");
    res = {draw.driver, reinterpret_cast<void *>(base + number(resourcesData.at("models"))),
        reinterpret_cast<void *>(base + number(resourcesData.at("animations"))),
        reinterpret_cast<decltype(res.open)>(address(resourcesData.at("open"))),
        reinterpret_cast<decltype(res.animation)>(address(resourcesData.at("animation"))),
        reinterpret_cast<decltype(res.add)>(address(resourcesData.at("add"))),
        reinterpret_cast<decltype(res.remove)>(address(resourcesData.at("remove"))),
        draw.graph, reinterpret_cast<const float *>(base + number(resourcesData.at("musicVolume"))),
        reinterpret_cast<decltype(res.pauseCity)>(address(resourcesData.at("pauseCity")))};
    const auto &cc = profile.at("collision");
    sites.graphClose = address(names.at("props").at("graphClose"), ls);
    sites.uninit = reinterpret_cast<decltype(sites.uninit)>(function("UnInit"));
    if (auto *exitCall = static_cast<unsigned char *>(address(names.at("props").at("windowClose"), ls)))
        sites.afterWindowClose = exitCall + 16;
    if (sites.graphClose && sites.lookup.textureLock && sites.lookup.afterCreateClose && sites.lookup.startup.getState &&
        sites.lookup.startup.setState && sites.lookup.modelSlot && sites.lookup.textures.complete() &&
        res.open && wcscmp(tier, L"no-preload") && wcscmp(tier, L"no-props") && wcscmp(tier, L"no-ready")) {
        const auto &p = names.at("props");
        auto *caller = static_cast<unsigned char *>(address(p.at("caller")));
        sites.lookup.props = {address(p.at("create")), address(p.at("open"), ls), address(p.at("close"), ls),
            caller ? caller + 6 : nullptr, res.driver,
            reinterpret_cast<const unsigned char *>(ls) + number(p.at("driverTable")),
            reinterpret_cast<const unsigned char *>(ls) + number(p.at("modelTable")), res.models,
            wcscmp(tier, L"no-materials") ?
                reinterpret_cast<decltype(sites.lookup.props.material)>(address(p.at("material"), ls)) : nullptr};
        if (sites.lookup.props.complete() && sites.lookup.startup.entry.complete() &&
            wcscmp(tier, L"no-streaming") && wcscmp(tier, L"no-skids")) {
            const auto &startup = names.at("startup");
            auto &k = sites.lookup.startup.entry.skids;
            k = {address(startup.at("skidLoop")), address(startup.at("skidMark")),
                 reinterpret_cast<decltype(k.grow)>(address(startup.at("skidGrow"))), res.open,
                 reinterpret_cast<void **>(base + number(startup.at("skidScene"))), !wcscmp(tier, L"check-skids")};
        }
        if (sites.lookup.props.complete() && sites.lookup.startup.entry.complete() &&
            wcscmp(tier, L"no-streaming") && wcscmp(tier, L"no-templates")) {
            const auto &startup = names.at("startup");
            auto &t = sites.lookup.startup.entry.templates;
            t = {address(startup.at("templateInsert")),
                 reinterpret_cast<decltype(t.create)>(address(startup.at("templateCreate"))),
                 reinterpret_cast<decltype(t.copy)>(address(startup.at("templateCopy"))),
                 !wcscmp(tier, L"check-templates")};
        }
        if (sites.lookup.props.complete() && wcscmp(tier, L"native-copy")) {
            const auto &copy = names.at("blockCopy");
            auto *site = static_cast<unsigned char *>(address(copy.at("caller")));
            if (site) {
                sites.lookup.blockDuplicate = address(copy.at("duplicate"), ls);
                sites.lookup.afterBlockDuplicate = site + 4;
            }
        }
    }
    auto offset = [&](const char *name) { return static_cast<unsigned>(number(cc.at(name))); };
    collision = {sizeof(MmlEngineCollision), reinterpret_cast<void *>(base + offset("self")),
        offset("level"), offset("dynamicGrid"), offset("callback"), offset("owners"), offset("count"),
        reinterpret_cast<decltype(collision.line)>(address(cc.at("line"))),
        reinterpret_cast<decltype(collision.sphere)>(address(cc.at("sphere"))),
        reinterpret_cast<decltype(collision.exclude)>(address(cc.at("exclude"))),
        reinterpret_cast<const void *>(base + offset("materials")),
        reinterpret_cast<const unsigned *>(base + offset("materialCount"))};
    bindGeometry(profile.at("geometry"));
    bindLights(ls, profile.at("lights"));
    sites.getSector = address(profile.at("camera").at("getSector"), ls);
    const auto &i = profile.at("input");
    sites.controls = reinterpret_cast<void *>(base + number(i.at("controls")));
    sites.graph = draw.graph;
    sites.keyboard = reinterpret_cast<unsigned char *>(ls) + number(i.at("keyboard"));
    sites.controlsUpdate = address(i.at("controlsUpdate"));
    sites.keyboardUpdate = address(i.at("keyboardUpdate"), ls);
    sites.mouseUpdate = address(i.at("mouseUpdate"), ls);
    sites.mouse = reinterpret_cast<unsigned char *>(ls) + number(i.at("mouse"));
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&connect), &pinned)) return false;
    const Sink sink{begin, end, update, pause, [] { mml_engine_draw(); },
        [](unsigned stage, void *scene, int world) {
            if (world && stage == MML_RENDER_END) arrival.mark(true);
            return mml_engine_render(stage, scene, host::RenderDevice(8), world);
        }, mml_engine_sector, mml_engine_keys, mml_engine_actions, mml_engine_actor, mml_engine_human_hit, mml_engine_effect,
        mml_engine_save_event, mml_engine_mouse,
        [](unsigned width, unsigned converted) {
            HLOG("Hf1 save: item stride %u, %u inventories converted", width, converted);
            bool poses = GetEnvironmentVariableW(L"MML_HF1_POSES", nullptr, 0) != 0;
            if (poses || GetEnvironmentVariableW(L"MML_HF1_STATE", nullptr, 0) ||
                GetEnvironmentVariableW(L"MML_HF1_TRACE", nullptr, 0)) {
                samplePlayer("restored", 0, poses);
                remainingSamples = 3;
            }
        }, mml_engine_release, mml_engine_vehicle, mml_engine_hide_hud, mml_engine_text,
        mml_engine_move_begin, mml_engine_move_end, mml_engine_contact,
        mml_engine_debug_name, mml_engine_debug_params, mml_engine_debug_execute, mml_engine_pick, mml_engine_ped_hit, mml_engine_kinematic, mml_engine_vertex_fog,
        mml_engine_group_begin, mml_engine_group_end, mml_engine_skin_copy,
        mml_engine_walker_begin, mml_engine_walker_end, mml_engine_walker_step, host::LoadReport,
        [](const char *s) { HLOG("Hf1 load: %s", s); },
        sites.lookup.search.complete() && wcscmp(tier, L"lookup") && wcscmp(tier, L"vehicles") ? loadIo : nullptr,
        drainArchives, readChanges, textureSource, readySample, propReader, sceneModel, preparedBlock, preparedLight,
        sceneReader, wcscmp(tier, L"no-streaming") && wcscmp(tier, L"no-tick-priority") ? entryTick : nullptr,
        loadingInventory, loadingRead, host::GearboxDrive};
    const auto &nativeCam = profile.at("nativeCamera");
    managerOffset = static_cast<unsigned>(number(nativeCam.at("manager")));
    nativeCamera = {sizeof nativeCamera, reinterpret_cast<const void *>(base + number(nativeCam.at("records"))),
        [](void *g) -> void * { return static_cast<unsigned char *>(g) + managerOffset; },
        reinterpret_cast<decltype(nativeCamera.set_mode)>(address(nativeCam.at("setMode"))),
        reinterpret_cast<decltype(nativeCamera.set_car)>(address(nativeCam.at("setCar")))};
    sites.humanMove = address(profile.at("kinematic").at("move"));
    sites.humanJump = address(profile.at("kinematic").at("jump"));
    localVolume = reinterpret_cast<decltype(localVolume)>(GetProcAddress(ls, "?UpdateHRBoundVol@I3D_frame@@AEAAXXZ"));
    const auto &rail = profile.at("railway");
    auto ro = [&](const char *name) { return static_cast<unsigned>(number(rail.at(name))); };
    railway = {sizeof railway, ro("count"), ro("frames"), ro("speed"), ro("target"), ro("phase"),
               ro("grids"), ro("stride"), ro("current"), ro("pending"), ro("carriage"),
               reinterpret_cast<decltype(railway.nearest)>(address(rail.at("nearest"))),
               reinterpret_cast<decltype(railway.platform)>(address(rail.at("platform"))),
               reinterpret_cast<decltype(railway.ray)>(address(rail.at("ray")))};
    const auto &ped = profile.at("pedestrians");
    auto po = [&](const char *name) { return static_cast<unsigned>(number(ped.at(name))); };
    const auto &anim = profile.at("anims");
    clips = {reinterpret_cast<const unsigned char *>(base + number(anim.at("table"))),
        number(anim.at("requested")), po("animation"), number(anim.at("walkerNext")), number(anim.at("walkerState")),
        reinterpret_cast<decltype(clips.play)>(address(anim.at("play"))),
        reinterpret_cast<decltype(clips.change)>(address(anim.at("change")))};
    const MmlEngineAnims animations{sizeof animations, anim.at("count").get<unsigned>(), clipName,
        [](void *h, const char *name, int simple) { return clips.play(h, name, simple != 0, true); },
        reinterpret_cast<void (*)(void *)>(address(anim.at("stop"))),
        [](void *h, const char *own, const char *file) { clips.change(h, own, file); },
        [](void *h) { return at<int>(h, clips.requested); },
        [](void *e, int *playing, int *next, int *state) {
            *playing = at<int>(e, clips.playing);
            *next = at<int>(e, clips.next);
            *state = at<int>(e, clips.state);
        }};
    const auto &rig = profile.at("recovery");
    auto rx = [&](const char *name) { return static_cast<unsigned>(number(rig.at(name))); };
    auto gameField = [&](const char *name) { return static_cast<unsigned>(number(profile.at("world").at(name))); };
    sites.walkerTick = address(rig.at("tick"));
    sites.walkerContact = address(rig.at("contact"));
    sites.walkerSweep = address(rig.at("sweep"));
    sites.walkerSphere = address(rig.at("sphere"));
    sites.afterStep[0] = reinterpret_cast<void *>(base + rx("stepA"));
    sites.afterStep[1] = reinterpret_cast<void *>(base + rx("stepB"));
    trafficHit = reinterpret_cast<decltype(trafficHit)>(sites.walkerContact);
    trafficDispatcher = rx("traffic");
    walkerModel = po("model");
    walkerPos = po("pos");
    walkerDir = rx("walkerDir");
    startClip = reinterpret_cast<decltype(startClip)>(address(rig.at("start")));
    gridAdd = reinterpret_cast<decltype(gridAdd)>(address(rig.at("insert")));
    gridMove = reinterpret_cast<decltype(gridMove)>(address(rig.at("move")));
    const MmlEngineRecovery recovery{sizeof recovery, gameField("position"), gameField("direction"), gameField("clip"),
        rx("steps"), rx("step"), gameField("action"), gameField("machine"), rx("track"), rx("previous"),
        rx("offset"), rx("lift"), rx("walkerMachine"), po("pos"), rx("walkerDir"), rx("origin"), rx("travel"),
        rx("wait"), rx("hitCar"), rx("hitWait"), po("animation"), static_cast<unsigned>(clips.next),
        rx("next"), rx("once"), rx("nextOnce"), static_cast<unsigned>(clips.state), rx("inGrid"),
        rx("collision"), rx("cell"), rx("center"),
        reinterpret_cast<decltype(recovery.rebase)>(address(rig.at("rebase"))),
        [](void *p, int insert) { (insert ? gridAdd : gridMove)(collision.self, p); },
        [](void *e) {
            void *model = at<void *>(e,walkerModel);
            frameSlot<void (*)(void *, const float *)>(model,1)(model,&at<float>(e,walkerPos));
            frameSlot<void (*)(void *, const float *, float)>(model,3)(model,&at<float>(e,walkerDir),0.f);
            frameSlot<void (*)(void *)>(model,6)(model);
            startClip(e);
        },
        [](void *car, const float *v, void *model) -> int {
            auto *mission = *fields.mission;
            auto *g = mission ? at<void *>(mission, fields.game) : nullptr;
            auto *self = g ? at<void *>(g, trafficDispatcher) : nullptr;
            const float zero[3]{};
            return self && trafficHit(self, car, zero, v, zero, 0.f, model);
        }};
    pedRoster = reinterpret_cast<const uintptr_t *>(base + po("roster"));
    sites.pedHit = address(ped.at("hit"));
    sites.pedPosition = po("pos");
    pedApply = reinterpret_cast<decltype(pedApply)>(sites.pedHit);
    const MmlEnginePedestrians people{sizeof people, po("array"), po("count"), po("stride"), po("active"),
        po("pos"), po("model"), po("energy"), po("animation"), po("collisionFrame"),
        static_cast<unsigned>(layout.position), walkers, hitWalker};
    const auto &use = profile.at("use");
    registryOffset = number(use.at("registry"));
    sites.pickupReturn = address(use.at("returnSite"));
    sites.pickupItems = static_cast<unsigned>(number(use.at("items")));
    MmlEngineUse actions{sizeof actions, static_cast<unsigned>(number(use.at("record"))), actionRegistry,
        reinterpret_cast<decltype(MmlEngineUse::add)>(address(use.at("add"))),
        reinterpret_cast<decltype(MmlEngineUse::erase)>(address(use.at("erase")))};
    sites.scripts = programSites(profile.at("scripts"), address);
    const auto &life = profile.at("lifetime");
    sites.lifetime = {address(life.at("frame"), ls), address(life.at("mesh"), ls), address(life.at("level"), ls),
                      address(life.at("destroy"), ls), address(life.at("deleting"), ls)};
    if (!sites.lifetime.frame || !sites.lifetime.mesh || !sites.lifetime.level || !sites.lifetime.destroy || !sites.lifetime.deleting) {
        HLOG("Unexpected Hf1 object lifetime functions. Lifetime callbacks disabled.");
        sites.lifetime = {};
    } else {
        const auto &ships = profile.at("steamships");
        sites.ships = {address(ships.at("init")), address(ships.at("done")),
            reinterpret_cast<void *>(base + number(ships.at("table"))),
            reinterpret_cast<const unsigned char *>(ls) + number(ships.at("soundMethods"))};
        if (!sites.ships.init || !sites.ships.done) return false;
    }
    const auto &save = profile.at("saves");
    const auto &bodyGrid = profile.at("bodyCollision");
    auto bodyField = [&](const char *key) { return static_cast<unsigned>(number(bodyGrid.at(key))); };
    const auto &bullet = profile.at("bullets");
    auto bulletField = [&](const char *key) { return static_cast<unsigned>(number(bullet.at(key))); };
    static unsigned shotArray, partsOffset;
    shotArray = bulletField("array");
    partsOffset = bulletField("humanParts");
    static motion::BulletRay dynamicRay;
    static motion::BulletPart skeletonTest;
    dynamicRay = reinterpret_cast<motion::BulletRay>(address(profile.at("pacing").at("shotDynamic")));
    skeletonTest = reinterpret_cast<motion::BulletPart>(address(profile.at("pacing").at("shotSkeleton")));
    sites.bullets = {address(bullet.at("cast")), address(bullet.at("result")), address(bullet.at("terminal")),
                     address(bullet.at("part")), address(bullet.at("partResult"))};
    if (!sites.bullets.cast || !sites.bullets.result || !sites.bullets.terminal || !sites.bullets.part ||
        !sites.bullets.partResult || !dynamicRay || !skeletonTest) sites.bullets = {};
    static void (*refreshBody)(void *);
    sites.bodyUpdate = address(bodyGrid.at("update"));
    refreshBody = reinterpret_cast<decltype(refreshBody)>(sites.bodyUpdate);
    static void (*bodyOn)(void *, int);
    static void (*bodyOff)(void *, bool);
    bodyOn = reinterpret_cast<decltype(bodyOn)>(address(bodyGrid.at("activate")));
    bodyOff = reinterpret_cast<decltype(bodyOff)>(address(bodyGrid.at("deactivate")));
    const auto &support = profile.at("wheelSupport");
    sites.support = {address(support.at("usable")), address(support.at("wheels")), address(support.at("pass")),
                     cars.vehicle + cars.vehWheelCount, cars.vehicle + cars.vehWheels, cars.wheelFlags};
    if (!sites.support.usable || !sites.support.wheels || !sites.support.pass || !cars.vehicle ||
        !cars.vehWheelCount || !cars.vehWheels || !cars.wheelFlags) sites.support = {};
    const auto &animals = profile.at("animals");
    auto dogOffset = [&](const char *key) { return static_cast<unsigned>(number(animals.at(key))); };
    static struct {
        void (*choose)(void *, int, unsigned char);
        void (*animate)(void *, float);
        bool (*hit)(void *, int, const void *, const void *, const void *, float, void *, unsigned, void *);
        void (*add)(void *, const float *, const float *, float, int, bool);
        unsigned blood, effects;
    } dogs{};
    sites.animals = {address(animals.at("ai")), address(animals.at("hit")), dogOffset("health")};
    dogs.choose = reinterpret_cast<decltype(dogs.choose)>(address(animals.at("choose")));
    dogs.animate = reinterpret_cast<decltype(dogs.animate)>(address(animals.at("animate")));
    dogs.hit = reinterpret_cast<decltype(dogs.hit)>(sites.animals.hit);
    dogs.add = reinterpret_cast<decltype(dogs.add)>(address(animals.at("addBlood")));
    dogs.blood = dogOffset("blood");
    dogs.effects = dogOffset("effects");
    if (!sites.animals.ai || !sites.animals.health || !dogs.choose || !dogs.animate || !dogs.hit ||
        !dogs.add || !dogs.blood || !dogs.effects) sites.animals = {};
    const auto &transit = profile.at("transport");
    auto transitSite = [&](const char *name) { return address(transit.at(name)); };
    auto &ts = sites.transport;
    ts = {transitSite("car"), transitSite("rail"), transitSite("trafficKill"), transitSite("railKill"),
          transitSite("select"), transitSite("selected"), transitSite("sector"), transitSite("cloned")};
    if (!ts.car || !ts.rail || !ts.trafficKill || !ts.railKill || !ts.select ||
        !ts.selected || !ts.sector || !ts.cloned) ts = {};
    const auto &entrySites = profile.at("carEntry");
    auto entrySite = [&](const char *name) { return address(entrySites.at(name)); };
    sites.entry = {entrySite("use"), entrySite("resolve"), entrySite("resolved"), entrySite("finish"),
                   entrySite("slide"), entrySite("choices"), mml_engine_car};
    static struct {
        bool (*can)(void *, void *, int, bool);
        void (*use)(void *, void *, int, int, int);
        bool (*pull)(void *, void *, int);
        void (*lock)(void *, bool);
        void (*finish)(void *, bool);
        void (*stop)(void *);
        int (*choice)(void *, void *);
    } carCalls{};
    carCalls = {reinterpret_cast<decltype(carCalls.can)>(entrySite("can")),
        reinterpret_cast<decltype(carCalls.use)>(sites.entry.use),
        reinterpret_cast<decltype(carCalls.pull)>(entrySite("pull")),
        reinterpret_cast<decltype(carCalls.lock)>(entrySite("lock")),
        reinterpret_cast<decltype(carCalls.finish)>(sites.entry.finish),
        reinterpret_cast<decltype(carCalls.stop)>(address(profile.at("anims").at("stop"))),
        reinterpret_cast<decltype(carCalls.choice)>(entrySite("choice"))};
    if (!carCalls.can || !carCalls.use || !carCalls.pull || !carCalls.lock || !carCalls.finish ||
        !carCalls.stop || !carCalls.choice || !sites.entry.resolve || !sites.entry.resolved ||
        !sites.entry.slide || !sites.entry.choices) sites.entry = {};
    const auto &dropped = profile.at("drops");
    dropState = reinterpret_cast<decltype(dropState)>(address(dropped.at("setState")));
    dropErase = actions.erase;
    sites.drops = {reinterpret_cast<void *>(actions.add), reinterpret_cast<void *>(actions.erase),
                   address(dropped.at("clear")), address(dropped.at("state")), address(save.at("weapons")),
                   address(dropped.at("flightReturn")), actionRegistry, mml_engine_drop};
    if (!dropState || !registryOffset || !sites.drops.flightReturn || !sites.drops.add || !sites.drops.erase ||
        !sites.drops.clear || !sites.drops.state || !sites.drops.read) sites.drops = {};
    auto &sv = sites.saves;
    sv = {reinterpret_cast<void *>(base + number(save.at("manager"))),
        number(save.at("profile")), number(save.at("slot")), number(save.at("skipSave")), layout.game,
        number(save.at("missionEnd")), reinterpret_cast<const char **>(base + number(save.at("alternate"))),
        address(save.at("load")), address(save.at("save")), address(save.at("start")),
        address(save.at("remove")), address(save.at("quick"))};
    sv.guid = address(save.at("guid"));
    sv.inventory = address(save.at("inventoryRead"));
    auto *guidCaller = static_cast<unsigned char *>(address(save.at("guidCaller")));
    if (!sv.load || !sv.guid || !sv.inventory || !guidCaller || !address(save.at("frame")) ||
        !address(save.at("actorSize")) || !address(save.at("actorBuffer"))) {
        HLOG("Unexpected Hf1 save record layout. Mission adapter disabled.");
        return false;
    }
    sv.afterGuid = guidCaller + 13;
    sv.actorHead = number(save.at("actorHead"));
    sv.resolve = address(save.at("resolve"));
    if (!sv.resolve || number(save.at("number")) != 0x24) return false;
    sv.state = address(save.at("state"));
    sv.stateSize = number(save.at("stateSize"));
    auto *stateCursor = static_cast<unsigned char *>(address(save.at("stateCursor")));
    if (!sv.state || !stateCursor || sv.stateSize != 0xc0 || !address(save.at("stateBytes")) ||
        !address(save.at("paths")) || !address(save.at("weapons"))) return false;
    sv.afterState = stateCursor + 33;
    sv.playerNumber = [](void *player, const char *name) -> unsigned {
        void *const *list = nullptr;
        unsigned count = vectorRange(fields.actors, &list), number = 0;
        for (unsigned i = 0; i != count; ++i) {
            void *a = list[i];
            if (!a || at<int>(a, fields.type) != 2) continue;
            void *f = at<void *>(a, fields.frame);
            const char *n = f ? at<const char *>(f, fields.name) : nullptr;
            if (!n || std::strcmp(n, name)) continue;
            if (a != player || number) return 0;
            number = at<unsigned>(a, 0x24);
        }
        return number;
    };
    if (save.contains("garageStride")) {
        sv.name = number(save.at("name"));
        sv.raceCars = number(save.at("raceCars"));
        sv.stealCars = number(save.at("stealCars"));
        sv.freeCars = number(save.at("freeCars"));
        sv.freeLevel = number(save.at("freeLevel"));
        sv.garage = number(save.at("garage"));
        sv.garageStride = number(save.at("garageStride"));
        if (sv.name != 0x40 || sv.raceCars != 0xa4 || sv.stealCars != 0xa8 || sv.freeCars != 0xac ||
            sv.freeLevel != 0x2d8 || sv.garage != 0xb0 || sv.garageStride != 16) return false;
    }
    if (!sv.save || !sv.start || !sv.remove || !sv.quick) return false;
    const auto &combatSites = profile.at("combat");
    sites.humanCtor = address(combatSites.at("humanCtor"));
    sites.actorDtor = address(combatSites.at("actorDtor"));
    sites.deleteActor = address(combatSites.at("deleteActor"));
    sites.hit = address(combatSites.at("hit"));
    sites.shoot = address(combatSites.at("shoot"));
    sites.explosion = address(combatSites.at("explosion"));
    sites.carExplosion = address(combatSites.at("carExplosion"));
    const auto &ctl = profile.at("control");
    sites.vehicle = address(ctl.at("engine"));
    sites.move = address(carData.at("move"));
    sites.contact = address(carData.at("contact"));
    lockControls = reinterpret_cast<decltype(lockControls)>(address(ctl.at("lock")));
    breath = reinterpret_cast<decltype(breath)>(address(ctl.at("breath")));
    auto off = [&](const char *key) { return static_cast<unsigned>(number(ctl.at(key))); };
    control = {sizeof control, off("matrix"), off("previous"), off("stillTimer"), off("stillPosition"), off("restTimer"),
               off("startPose"), 0, lockControls && breath ? lockPlayer : nullptr};
    // Prefer a complete renderer even if an optional HUD or camera site
    // has already been claimed. Never expose a partially installed group.
    const Sites full = sites;
    bool installed = false;
    for (int group : {15, 7, 14, 6, 11, 3, 10, 2, 9, 1, 8, 0}) {
        sites = full;
        if (!(group & 1)) sites.drawAll = sites.getText = sites.getTextOrNull = nullptr;
        if (!(group & 2)) {
            sites.render = sites.sceneCallback = sites.fogProcess = nullptr;
            sites.groups = {};
        }
        if (!(group & 4)) sites.getSector = nullptr;
        if (!sites.render || !sites.getSector) sites.views = {};
        if (!sites.views.audio || !sites.lifetime.frame || !sites.graph || !sites.menu || !sites.humanMove)
            sites.pacing = {};
        if (!(group & 8)) sites.mouseUpdate = sites.keyboardUpdate = sites.controlsUpdate = nullptr;
        if (!sites.render || !sites.controlsUpdate) sites.lookup.startup.entry = {};
        const Sites candidate = sites;
        for (int events : {3, 1, 2, 0}) {
            sites = candidate;
            if (!(events & 1)) sites.actorDtor = sites.deleteActor = sites.humanCtor = sites.hit = nullptr;
            else if (!sites.hit || !sites.actorDtor || !sites.deleteActor || !sites.humanCtor) continue;
            if (!(events & 2)) sites.shoot = sites.explosion = sites.carExplosion = nullptr;
            else if (!sites.shoot || !sites.explosion || !sites.carExplosion) continue;
            if (install(sites, sink)) { installed = true; break; }
            if (sites.pacing.complete()) {
                sites.pacing = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.grant) {
                sites.lookup.startup.entry.grant = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.progressArt) {
                sites.lookup.startup.entry.progressArt = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.traversal.complete()) {
                sites.lookup.startup.entry.traversal = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.scene.complete()) {
                sites.lookup.startup.entry.scene = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.sectors.complete()) {
                sites.lookup.startup.entry.sectors = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.sequence) {
                sites.lookup.startup.entry.sequence = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.templates.complete()) {
                sites.lookup.startup.entry.templates = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.gameNew) {
                sites.lookup.startup.entry.gameNew = sites.lookup.startup.entry.engineNew = nullptr;
                sites.lookup.startup.entry.stock = false;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.entityDecode) {
                sites.lookup.startup.entry.entityDecode = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.skids.complete()) {
                sites.lookup.startup.entry.skids = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.indices.complete()) {
                sites.lookup.startup.entry.indices = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.buffers.complete()) {
                sites.lookup.startup.entry.buffers = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.lighting.complete()) {
                sites.lookup.startup.entry.lighting = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.entry.complete()) {
                sites.lookup.startup.entry = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.props.complete() || sites.lookup.sceneFrame || sites.lookup.actors.create ||
                sites.lookup.placements.complete() ||
                sites.lookup.samples.create) {
                sites.lookup.props = {};
                sites.lookup.sceneFrame = nullptr;
                sites.lookup.actors = {};
                sites.lookup.blockDuplicate = nullptr;
                sites.lookup.afterBlockDuplicate = nullptr;
                sites.lookup.placements = {};
                sites.lookup.samples = {};
                sites.lookup.sources = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.duplicate) {
                sites.lookup.startup.duplicate = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.startup.present || sites.lookup.startup.timer) {
                sites.lookup.startup = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.textures.complete()) {
                sites.lookup.textures = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.diff) {
                sites.lookup.diff = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.child || sites.lookup.modelSlot || sites.lookup.soundOpen || sites.lookup.gameInit) {
                sites.lookup.child = sites.lookup.modelSlot = sites.lookup.soundOpen = sites.lookup.gameInit = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.settle.complete()) {
                sites.lookup.settle = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.search.complete() || sites.lookup.changes.complete()) {
                sites.lookup.search = {};
                sites.lookup.changes = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.progress) {
                sites.lookup.progress = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.lookup.find) {
                sites.lookup = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.views.shadow.lod) {
                sites.views.shadow = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.views.audio) {
                sites.views = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.groups.object) {
                sites.groups = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.fogProcess) {
                sites.fogProcess = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.humanMove || sites.humanJump) {
                sites.humanMove = sites.humanJump = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.bullets.cast) {
                sites.bullets = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.bodyUpdate) {
                sites.bodyUpdate = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.support.usable) {
                sites.support = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.animals.ai) {
                sites.animals = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.transport.car) {
                sites.transport = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.entry.notify) {
                sites.entry = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.drops.notify) {
                sites.drops = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.pedHit) {
                sites.pedHit = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.scripts.decode) {
                sites.scripts = {};
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.move || sites.contact) {
                sites.move = sites.contact = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            if (sites.vehicle) {
                sites.vehicle = nullptr;
                if (install(sites, sink)) { installed = true; break; }
            }
            // Continuing without the format reader would misalign
            // imported 32-bit actor records in an otherwise valid load.
        }
        if (installed) break;
    }
    if (!installed) {
        HLOG("Could not register Hf1 mission callbacks.");
        return false;
    }
    if (sites.views.shadow.lod && sites.groups.object && sites.fogProcess) {
        const auto &src = r.at("collection");
        const auto point = [&](const char *key) {
            return reinterpret_cast<uint8_t *>(ls) + number(src.at(key));
        };
        auto &target = sources::bound;
        target = {point("helper"), reinterpret_cast<void **>(point("scene")),
                  address(src.at("vbUnlock"), ls), point("vbManager"),
                  address(src.at("ibUnlock"), ls), point("ibManager")};
        std::copy_n(sites.views.shadow.layout.props, std::size(target.properties), target.properties);
    }
    control.step_available = sites.vehicle != nullptr;
    if (sites.humanMove && sites.humanJump) control.motion = [](void *h, const float *p) {
        if (p) memcpy(&at<float>(h, fields.position), p, 12);
        else {
            at<float>(h, fields.fall) = 0.f;
            int &mode = at<int>(h, fields.action);
            if (mode == MML_HUMAN_STATE_AIR) mode = MML_HUMAN_STATE_STAND;
        }
    };
    // Share the first-control observer when installed. Other hook groups
    // can still use the host's normal input detour independently.
    const auto &playerInput = sites.lookup.startup.entry;
    if (playerInput.complete()) host::GearboxRouted(playerInput.drive);
    cars.samples = sites.move != nullptr;
    cars.contacts = sites.contact != nullptr;
    const auto &ogg = profile.at("ogg");
    if (res.pauseCity && plan->nativeMusic) {
        resources.size = sizeof(resources);
        HLOG("IShow uses the verified native Vorbis decoder.");
    } else if (res.pauseCity && bindAudio(ls, ogg, images, {address(ogg.at("worker"), ls),
            address(ogg.at("close"), ls), address(ogg.at("destroy"), ls), address(ogg.at("fill"), ls),
            {}, address(ogg.at("initial"), ls)})) {
        resources.size = sizeof(resources);
        HLOG("Hf1 music: verified Vorbis x64, separate stream state and cooperative shutdown.");
    } else {
        resources.size = offsetof(MmlEngineResources, create_show);
        HWARN("Hf1 music unavailable: the codec or its native bindings differ.");
    }
    const auto &menus = profile.at("menus");
    auto menuField = [&](const char *key) { return number(menus.at(key)); };
    const auto &pages = menus.at("page");
    auto menuFunction = [&](const char *key) { return address(pages.at(key)); };
    page = {menuFunction("allocate"), menuFunction("constructor"), menuFunction("append"),
            menuFunction("open"), menuFunction("close"), menuFunction("insert"),
            reinterpret_cast<void **>(base + number(pages.at("head"))),
            reinterpret_cast<const float *>(base + number(pages.at("margin"))),
            reinterpret_cast<void *>(base + number(pages.at("database"))), sites.getTextOrNull};
    const MmlEngineMenuPages pageFactory{
        sizeof(MmlEngineMenuPages), menuFunction("create"), menuFunction("destroy"), menuFunction("exchange"),
        allocatePage, [](unsigned tag) -> int { return factoryFor(tag) != nullptr; }, fillPage,
        [](void *p) { reinterpret_cast<void (*)(void *, void *, unsigned)>(page.open)(*menu.top, p, 0); },
        [](void *p) { reinterpret_cast<void (*)(void *, unsigned)>(page.close)(p, ~0u); },
        [](void *p, unsigned after, unsigned id, unsigned grow) {
            using Insert = void (*)(void *, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned);
            reinterpret_cast<Insert>(page.insert)(p, after, id, grow, 0, 0, 0);
        },
        {menuFunction("focusUp"), menuFunction("focusDown"), menuFunction("focusPrev"), menuFunction("focusNext")},
        [](unsigned id) { return reinterpret_cast<const char *(*)(void *, unsigned)>(page.getText)(page.database, id); }};
    const bool pageReady = page.getText && std::all_of(std::begin(pageFactory.focus), std::end(pageFactory.focus),
            [](void *p) { return p != nullptr; }) && page.allocate && page.construct && page.append && page.open && page.close &&
                           page.insert && pageFactory.create && pageFactory.destroy && pageFactory.exchange;
    if (!pageReady) HWARN("Hf1 menu pages disabled: GM_Menu entry mismatch.");
    if (!bindMenus({reinterpret_cast<void **>(base + menuField("current")),
                    reinterpret_cast<const float *>(base + menuField("scale")),
                    reinterpret_cast<unsigned *>(base + number(save.at("manager")) + number(save.at("freeLevel"))),
                    reinterpret_cast<void *>(base + number(save.at("manager"))),
                    menuField("controls"), menuField("closing"), menuField("track"), number(save.at("profile")),
                    reinterpret_cast<const int *>(base + menuField("cursor"))}, pageReady ? &pageFactory : nullptr))
        HLOG("Hf1 menu bindings unavailable.");
    auto svBindings = saveBindings();
    if (!host::EngineSavesBind(&svBindings)) HLOG("Hf1 save bindings unavailable.");
    HLOG("Hf1 pathfinding: corrected the three web node assignments in GetOptimalPath.");
    if (renderReady() && sites.getSector) bindCamera(layout, ls, profile.at("camera"));
    else HLOG("Hf1 camera bindings unavailable.");
    HLOG("Hf1 SDK frame pacing %s.", sites.pacing.complete() ? "available" : "unavailable");
    if (renderReady() && sites.getSector && sites.views.audio) {
        MmlEngineViews binding{sizeof(MmlEngineViews), viewOffset("callback"), viewOffset("mask"),
            viewOffset("viewport"), viewOffset("listener"), viewOffset("lensCount"),
            reinterpret_cast<void *const *>(viewAddress("driver")),
            reinterpret_cast<void *const *>(viewAddress("current")),
            reinterpret_cast<void *const *>(viewAddress("viewProj"))};
        if (!bindViews(binding) || !host::EngineViewsBind(&binding)) HWARN("Hf1 auxiliary views unavailable.");
    }
    if (renderReady() && sites.groups.object) {
        const auto &groupLayout = r.at("groups");
        auto layoutOffset = [&](const char *key) { return static_cast<unsigned>(number(groupLayout.at(key))); };
        const MmlEngineGroups description{
            sizeof(MmlEngineGroups), layoutOffset("entrySort"), layoutOffset("entryGroup"), layoutOffset("entrySector"),
            layoutOffset("entryTexture"), layoutOffset("entryEnv"), layoutOffset("visualData"), layoutOffset("visualLods"),
            layoutOffset("shadowOwner"), layoutOffset("lodFirst"), layoutOffset("lodDef"), layoutOffset("lodCache"),
            layoutOffset("lodCacheFirst"), layoutOffset("defRigid"), layoutOffset("vertexPos"),
            layoutOffset("materialTexture"), layoutOffset("textureName"), layoutOffset("billboardAxis"),
            layoutOffset("billboardMode")};
        if (!host::EngineBindGroups(&description)) HLOG("Hf1 draw layout unavailable.");
        else {
            const auto &skin = r.at("skin");
            auto data = [&](const char *name) { return reinterpret_cast<uintptr_t>(ls) + number(skin.at(name)); };
            host::EngineSkinBind({
                address(skin.at("pose"), ls), address(skin.at("rigid"), ls), address(skin.at("lighting"), ls),
                reinterpret_cast<decltype(host::EngineSkinSites::jointMatrix)>(address(skin.at("jointMatrix"), ls)),
                reinterpret_cast<decltype(host::EngineSkinSites::lockVertices)>(address(skin.at("lockVertices"), ls)),
                reinterpret_cast<const unsigned *>(data("vertexPath")), reinterpret_cast<const float *>(data("lightSlots")),
                reinterpret_cast<const float *>(data("lightAmbient")), reinterpret_cast<const int *>(data("lightCount"))
            });
        }
    }
    if (!renderReady()) HLOG("Hf1 render events unavailable.");
    const auto &bag = profile.at("inventory");
    inv = {reinterpret_cast<const void **>(base + number(bag.at("table"))),
           reinterpret_cast<unsigned *>(base + number(bag.at("count"))),
           number(bag.at("object")), number(bag.at("numExtra")), number(bag.at("hand")),
           reinterpret_cast<decltype(inv.insert)>(address(bag.at("insert"))),
           reinterpret_cast<decltype(inv.remove)>(address(bag.at("remove"))),
           reinterpret_cast<decltype(inv.model)>(address(bag.at("model"))),
           reinterpret_cast<decltype(inv.choose)>(address(bag.at("choose"))),
           reinterpret_cast<decltype(inv.allocate)>(address(bag.at("allocate")))};
    if (!sites.hit) HLOG("Hf1 hit and lifetime bindings unavailable.");
    if (!sites.shoot) HLOG("Hf1 shot and explosion events unavailable.");
    if (!effects.api.size) HLOG("Hf1 effects unavailable.");
    if (!bindWorld(layout, sites.hit != nullptr, sites.shoot != nullptr)) HLOG("Hf1 scene bindings unavailable.");
    if (!navigation.nearest || navigation.stride != 24 || navField("webStride") != sizeof(MmlEngineWebNode) ||
        navField("links") != offsetof(MmlEngineWebNode, links) || navField("degree") != offsetof(MmlEngineWebNode, count) ||
        !host::EngineNavigationBind(&nativeNavigation)) HLOG("Hf1 navigation bindings unavailable.");
    if (!sites.scripts.decode || !host::EngineScriptsBind(&program.api)) HLOG("Hf1 script bindings unavailable.");
    if (!sites.pedHit || !host::EnginePedestriansBind(&people)) HLOG("Hf1 pedestrian bindings unavailable.");
    if (!clips.play || !clips.change || !host::EngineAnimsBind(&animations)) HLOG("Hf1 animation bindings unavailable.");
    if (!gridAdd || !gridMove || !startClip || !trafficHit || !host::EngineRecoveryBind(&recovery))
        HLOG("Hf1 pose recovery unavailable.");
    if (!registryOffset || !sites.pickupReturn || !sites.pickupItems || !host::EngineUseBind(&actions))
        HLOG("Hf1 action menu unavailable.");
    const MmlEngineBullets shotApi{
        sizeof(MmlEngineBullets), bodyField("proxies"), bodyField("count"), rx("collision"),
        bodyField("flags"), bulletField("owner"),
        [](void *game, unsigned index, unsigned *count) -> void * {
            const auto *v = reinterpret_cast<const uintptr_t *>(static_cast<const unsigned char *>(game) + shotArray);
            *count = 0;
            if (!v[0] || v[1] < v[0] || (v[1] - v[0]) % sizeof(MmlEngineBullet)) return nullptr;
            *count = static_cast<unsigned>((v[1] - v[0]) / sizeof(MmlEngineBullet));
            return index < *count ? reinterpret_cast<MmlEngineBullet *>(v[0]) + index : nullptr;
        },
        [](void *grid, const float *from, const float *delta, float *point, float *normal, unsigned flags) {
            return motion::castBullet(dynamicRay, grid, from, delta, point, normal, flags);
        },
        [](void *human, const float *from, const float *delta, float limit) {
            return motion::testBullet(skeletonTest, static_cast<unsigned char *>(human) + partsOffset, from, delta, limit);
        }
    };
    if (!sites.bullets.cast || !host::EngineBulletsBind(&shotApi)) HLOG("Hf1 projectile callbacks unavailable.");
    const MmlEngineBodyCollision bodyApi{
        sizeof(MmlEngineBodyCollision), bodyField("proxies"), bodyField("count"), bodyField("enabled"),
        bodyField("flags"), bodyField("cell"),
        [](void *who, int mode) {
            if (mode == -2) refreshBody(who);
            else if (mode < 0) bodyOff(who, false);
            else bodyOn(who, mode);
        }
    };
    if (!sites.bodyUpdate || !bodyOn || !bodyOff || !host::EngineBodyCollisionBind(&bodyApi)) HLOG("Hf1 human collision control unavailable.");
    if (sites.support.usable) host::EngineEnableSupport();
    const MmlEngineAnimals dogApi{
        sizeof(MmlEngineAnimals), static_cast<unsigned>(layout.position), static_cast<unsigned>(layout.direction),
        dogOffset("move"), dogOffset("state"), sites.animals.health, dogOffset("volumes"),
        [](void *actor) { dogs.choose(actor, 13, 0); dogs.animate(actor, 0.f); },
        [](void *actor, const float *origin, const float *direction, float damage, void *attacker) {
            float zero[3]{};
            dogs.hit(actor, 0, direction, origin, zero, damage, attacker, 0, nullptr);
        },
        [](const float *pt, const float *vel, float amount) {
            void *active = fields.mission ? *fields.mission : nullptr;
            auto *g = active ? at<char *>(active, fields.game) : nullptr;
            if (!g || at<int>(active, dogs.effects) <= 0) return 0;
            dogs.add(g + dogs.blood, pt, vel, amount, 0, false);
            return 1;
        }
    };
    if (!sites.animals.ai || !host::EngineAnimalsBind(&dogApi)) HLOG("Hf1 dog bindings unavailable.");
    auto transitField = [&](const char *key) { return static_cast<unsigned>(number(transit.at(key))); };
    static unsigned peopleOffset;
    peopleOffset = transitField("railPeople");
    const MmlEngineTransport transportApi{
        sizeof(MmlEngineTransport), transitField("driver"), transitField("passenger"), transitField("killed"),
        transitField("railDriver"), transitField("model"), transitField("wagon"), transitField("saved"),
        [](void *rail, void *const **first) { return vectorRange(reinterpret_cast<uintptr_t>(rail) + peopleOffset, first); }
    };
    if (!sites.transport.car || !peopleOffset || !host::EngineTransportBind(&transportApi))
        HLOG("Hf1 transport occupants unavailable.");
    const auto &road = profile.at("roadSeats");
    auto roadOffset = [&](const char *key) { return static_cast<unsigned>(number(road.at(key))); };
    static struct {
        unsigned slots, stride, replaced, energy, engine, gearbox;
        bool (*setOwner)(void *, void *, int, float);
    } seatLayout{};
    seatLayout = {roadOffset("slots"), roadOffset("stride"), roadOffset("replaced"), roadOffset("energy"),
        roadOffset("engine"), roadOffset("gearbox"), reinterpret_cast<decltype(seatLayout.setOwner)>(address(road.at("owner")))};
    const MmlEngineRoad roadApi{
        sizeof(MmlEngineRoad), seatLayout.stride, static_cast<unsigned>(fields.vehicle), roadOffset("pending"),
        roadOffset("last"), roadOffset("seat"), roadOffset("mass"),
        [](void *car, const void **first) -> unsigned {
            auto begin = at<uintptr_t>(car, seatLayout.slots), end = at<uintptr_t>(car, seatLayout.slots + 8);
            if (!begin || end < begin || end - begin > MML_ROAD_MAX_SEATS * seatLayout.stride ||
                (end - begin) % seatLayout.stride) return 0;
            *first = reinterpret_cast<const void *>(begin);
            return static_cast<unsigned>((end - begin) / seatLayout.stride);
        },
        [](void *c) -> int {
            // A temporary car can also be excluded from saves. CarExplosion
            // clears all three energies on the wreck as it replaces the car.
            return at<bool>(c, seatLayout.replaced) || (at<bool>(c, factory.skipSave) &&
                !at<float>(c, seatLayout.energy) && !at<float>(c, seatLayout.engine) && !at<float>(c, seatLayout.gearbox));
        },
        [](void *c, void *human, int seat, float mass) -> int { return seatLayout.setOwner(c, human, seat, mass); },
        reinterpret_cast<void (*)(void *)>(address(road.at("exit")))
    };
    if (!seatLayout.setOwner || !host::EngineRoadBind(&roadApi)) HLOG("Hf1 road seats unavailable.");
    const MmlEngineEntry entryApi{
        sizeof(MmlEngineEntry),
        [](void *h, void *c, int s) -> int { return carCalls.can(h, c, s, true); },
        [](void *h, void *c, int s, int alt) { carCalls.use(h, c, 1, s, alt); },
        [](void *h, void *c, int s) -> int { return carCalls.pull(h, c, s); },
        [](void *h, void *c) {
            carCalls.lock(static_cast<char *>(c) + cars.vehicle, false);
            carCalls.finish(h, false);
            carCalls.stop(h);
        },
        carCalls.choice
    };
    if (!sites.entry.notify || !host::EngineEntryBind(&entryApi)) HLOG("Hf1 car interactions unavailable.");
    const MmlEngineDrops dropApi{
        sizeof(MmlEngineDrops), actions.record_size, static_cast<unsigned>(number(dropped.at("velocity"))),
        static_cast<unsigned>(number(dropped.at("impact"))),
        [](void *a) { dropState(a, 1); },
        [](void *player, void *u) -> int {
            auto *registry = actionRegistry();
            if (!registry) return 0;
            auto item = at<Item>(u, 0x40);
            item.object = nullptr;
            if (!inv.insert(static_cast<unsigned char *>(player) + inv.object, &item, false)) return 0;
            dropErase(registry, u);
            inv.model(player);
            return 1;
        }
    };
    if (!sites.drops.notify || !inv.insert || !inv.model || !host::EngineDropsBind(&dropApi))
        HLOG("Hf1 dropped items unavailable.");
    if (!orders.force || !orders.stride || !orders.nodeSize || !host::EngineOrdersBind(&nativeOrders))
        HLOG("Hf1 order bindings unavailable.");
    if (!sites.drawAll || !bindDraw(draw)) HLOG("Hf1 HUD bindings unavailable.");
    else if (!sites.getText || !bindIndicators()) HLOG("Hf1 indicator bindings unavailable.");
    else if (!host::ScopeLensBind(address(d.at("scopeTexture")), address(d.at("scopeContinue")),
                                  address(d.at("scopeReticle")), number(d.at("scopeVertices"))))
        HLOG("Hf1 native scope lens unavailable.");
    if (!bindInput({draw.graph, reinterpret_cast<const unsigned char *>(ls) + number(i.at("keyboard")),
                    reinterpret_cast<void *>(base + number(i.at("controls"))), number(i.at("bindings")),
                    reinterpret_cast<decltype(InputLayout::values)>(address(i.at("GetValues"))),
                    reinterpret_cast<const float *>(base + number(i.at("sensitivity")))},
                    (sites.keyboardUpdate ? MML_ENGINE_INPUT_KEYS : 0u) |
                    (sites.mouseUpdate ? MML_ENGINE_INPUT_MOUSE : 0u) |
                    (sites.controlsUpdate ? MML_ENGINE_INPUT_ACTIONS : 0u)))
        HLOG("Hf1 input bindings unavailable.");
    const auto &ff = profile.at("feedback");
    const auto joy = discovery::controller();
    if (!input.controls || !joy || !address(ff.at("update"), joy) ||
        !host::EngineFeedbackBind({address(ff.at("start")), address(ff.at("stop")),
            reinterpret_cast<const int *>(base + number(ff.at("effects"))),
            reinterpret_cast<void *>(base + number(ff.at("manager"))),
            reinterpret_cast<const uintptr_t *>(base + number(ff.at("joysticks"))),
            &at<uintptr_t>(input.controls, input.bindings), number(ff.at("active")), number(ff.at("id")),
            seatLayout.slots, seatLayout.stride, number(ff.at("enabled")), number(ff.at("analog")),
            number(ff.at("device")), number(ff.at("acquired"))}))
        HLOG("Hf1 vehicle force feedback unavailable.");
    const auto &city = profile.at("city");
    if (!host::EngineCityBind(reinterpret_cast<void *>(base + number(city.at("cache"))),
            reinterpret_cast<void **>(base + active), address(city.at("activate")), address(city.at("deactivate")),
            address(city.at("updateBounds"), ls),
            reinterpret_cast<const float *>(reinterpret_cast<uintptr_t>(ls) + number(city.at("lodQuality")))))
        HLOG("Hf1 native city cache unavailable.");
    return true;
}
} // namespace hf1

// Hf1 builds the outer rectangle with SM_CXFIXEDFRAME / SM_CYFIXEDFRAME.
// The Hf1 game thread creates its popup and calls SetFocus before loading
// D3D8. The launcher installs this handler only on that thread and removes
// it once the bridge answers. Never filter other windows or real input.
extern "C" __declspec(dllexport) LRESULT CALLBACK MmlEngineWindowStart(int code, WPARAM w, LPARAM l) {
    static HWND startup = nullptr;
    if (code == HCBT_CREATEWND && !startup && l) {
        auto create = reinterpret_cast<CBT_CREATEWNDA *>(l);
        auto win = reinterpret_cast<HWND>(w);
        char cls[16]{};
        if (create->lpcs && !(create->lpcs->style & WS_CHILD) &&
            GetClassNameA(win, cls, sizeof cls) && !lstrcmpiA(cls, "LS3D")) {
            startup = win;
            create->lpcs->style &= ~WS_VISIBLE;
            create->hwndInsertAfter = HWND_BOTTOM;
        }
    } else if (startup && (code == HCBT_ACTIVATE || code == HCBT_SETFOCUS) &&
               reinterpret_cast<HWND>(w) == startup) {
        return 1;
    }
    return CallNextHookEx(nullptr, code, w, l);
}

// Windows may give this window a larger non-client border. D3D8 then
// rejects LS3D's first viewport if the implicit back buffer is too small.
// Correct the client size before DXVK allocates any presentation surfaces.
int __cdecl mml_engine_window(void *window, unsigned *width, unsigned *height) {
    try {
        HWND hwnd = static_cast<HWND>(window);
        const auto *plan = hf1::bindings();
        if (!plan) return 0;
        auto ls = discovery::scene();
        DWORD pid = 0;
        if (!hwnd || !ls || !width || !height || *width || *height ||
            GetWindowThreadProcessId(hwnd, &pid) != GetCurrentThreadId() || pid != GetCurrentProcessId())
            return 0;
        const auto &profile = plan->profile;
        auto field = [&](const char *key) { return hf1::number(profile.at("render").at(key)); };
        if (hf1::at<HWND>(ls, field("window")) != hwnd) return 0;
        wchar_t background[2]{};
        if (GetEnvironmentVariableW(L"MML_ENGINE_BACKGROUND", background, 2) == 1 && background[0] == L'1')
            SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0,
                         SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        const LONG w = hf1::at<LONG>(ls, field("width")), h = hf1::at<LONG>(ls, field("height"));
        RECT area{}, outer{};
        if (w <= 0 || h <= 0 || w > 32768 || h > 32768 ||
            !GetClientRect(hwnd, &area) || !GetWindowRect(hwnd, &outer)) return 0;
        if (w != area.right || h != area.bottom) {
            SetWindowPos(hwnd, nullptr, 0, 0, outer.right - outer.left + w - area.right,
                         outer.bottom - outer.top + h - area.bottom,
                         SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
        }
        // Even when the window manager constrains the client area, the
        // render target must fit the unscaled world and UI viewport.
        *width = static_cast<unsigned>(w);
        *height = static_cast<unsigned>(h);
        return 1;
    } catch (...) {
        return 0;
    }
}
