// Synthetic mission owner, no game code, assets, display or renderer.
#include "../hf1.h"
#include "../hf1_pacing.h"
#include "../../host/pacing.h"
#include "../hf1_cursor.h"
#include "../hf1_window.h"
#include "../hf1_inventory.h"
#include "../hf1_game_record.h"
#include "../hf1_restore.h"
#include "../hf1_load.h"
#include "../hf1_stream.h"
#include "../hf1_walk.h"
#include "../hf1_faces.h"
#include "../hf1_scene_names.h"
#include "../hf1_buffers.h"
#include "../hf1_stock.h"
#include "../hf1_maps.h"
#include "../hf1_textures.h"
#include "../hf1_mapping.h"
#include "../hf1_pack.h"
#include "../hf1_samples.h"
#include "../hf1_catalog.h"
#include "../hf1_props.h"
#include "../hf1_music.h"
#include "mml/engine.h"
#include "mml/engine_surface.h"
#include <windows.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <thread>

extern "C" {
void ProbeFirst(), ProbeFirstPoint(), ProbeSecond(), ProbeSecondPoint();
void ProbeCrouch(), ProbeCrouchResult(), ProbeNormal(), ProbeNormalResult();
void ProbeWaypoint(void *mission, void *path, float *result);
void *ProbeAim(void *target, const unsigned **cursor, int normal);
}

void checkVoices();

namespace {
struct Mission {
    unsigned flags;
    bool opened;
    const char *name;
    int ticks;
    int menu;
    void *scene;
};
Mission first{}, other{};
void *active = &first;
std::string eventLog;
bool live, paused;
#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "Hf1 fixture failed at line %d: %s (%s)\n", \
    __LINE__, #test, eventLog.c_str()); std::abort(); } } while (false)

void checkGameRecords() {
    using Layout = hf1::GameRecord;
    Layout shape;
    std::vector<unsigned char> serialized(3395), expanded;
    auto *p = serialized.data();
    p[0] = 10;
    p[67] = 6;
    p[69] = 1;
    p[71 + 174] = 28;
    for (unsigned i = 0; i < 28; ++i) {
        auto *node = p + 255 + i * 112;
        std::memset(node, 0xee, 112);
        node[0] = static_cast<unsigned char>(i);
        node[96] = static_cast<unsigned char>(i + 1);
        node[97] = 0x34;
        node[108] = i & 1;
    }
    CHECK(shape.identify(p, serialized.size(), 0) && shape.width == hf1::item32);
    CHECK(shape.nodes == 28 && shape.count == 0 && shape.consumed == serialized.size());
    CHECK(shape.prepare(p, expanded) && expanded.size() == 3395 + 28 * 24);
    CHECK(!std::memcmp(p, expanded.data(), 255));
    for (unsigned i = 0; i < 28; ++i) {
        auto *node = expanded.data() + 255 + i * 136;
        CHECK(!std::memcmp(p + 255 + i * 112, node, 85));
        CHECK(node[104] == i + 1 && node[105] == 0x34 && node[128] == (i & 1));
        for (unsigned j = 85; j < 136; ++j)
            if (j != 104 && j != 105 && j != 128) CHECK(!node[j]);
    }
    std::vector<unsigned char> clean;
    CHECK(shape.identify(expanded.data(), expanded.size(), 0) && shape.width == hf1::item64);
    expanded[255 + 88] = 0xbb;
    CHECK(shape.prepare(expanded.data(), clean));
    expanded[255 + 88] = 0;
    CHECK(clean == expanded);
    CHECK(!shape.identify(p, serialized.size() - 1, 0));
    CHECK(!shape.identify(p, serialized.size(), hf1::item64));
    p[70] = 0xff;
    CHECK(!shape.identify(p, serialized.size(), 0));
    for (unsigned width : {hf1::item32, hf1::item64}) {
        // One named video, fade, character, inventory, two floats and
        // two dropped weapons. The reserved music header stays unread.
        const unsigned offset = 71 + 25 + 3 + 16 + 4 + 4 + width * 12 + 8 + 4;
        const unsigned used = offset + 2 * (width + 32);
        serialized.assign(used + 26, 0);
        p = serialized.data();
        p[0] = 10;
        p[67] = 6;
        p[30] = p[34] = p[42] = p[46] = 1;
        p[38] = 2;
        p[71 + 8] = 3;
        std::memcpy(p + 96, "ab", 3);
        p[offset - 4] = 2;
        for (unsigned i = 0; i < 2; ++i)
            std::memset(p + offset + i * (32 + width), 5 + i, 32 + width);
        CHECK(shape.identify(p, serialized.size(), width));
        CHECK(shape.count == 2 && shape.consumed == used && shape.weapons == offset);
        CHECK(shape.prepare(p, expanded) && expanded.size() == offset + 112);
        CHECK(!std::memcmp(p, expanded.data(), offset));
        for (unsigned i = 0; i < 2; ++i)
            for (unsigned j = 0; j < 56; ++j)
                CHECK(expanded[offset + i * 56 + j] == (j >= 12 && j < 24 ? 0 : 5 + i));
        CHECK(!shape.identify(p, used - 1, width));
        p[offset - 1] = 0xff;
        CHECK(!shape.identify(p, used, width));
        p[71 + 11] = 0xff;
        CHECK(!shape.identify(p, used, width));
    }
}

void checkAiReaders() {
    int player, another;
    char name[64] = "player";
    hf1::RestoreIds bindings;
    unsigned current = 6;
    auto liveId = [&](void *p, const char *n) -> unsigned {
        return p == &player && !std::strcmp(n, name) ? current : 0;
    };
    bindings.remember(9, &player, name);
    CHECK(!bindings.missing(9, liveId));
    bindings.remember(6, &player, name);
    CHECK(bindings.missing(9, liveId) == &player);
    CHECK(!bindings.missing(6, liveId) && !bindings.missing(4, liveId));
    current = 9;
    CHECK(bindings.missing(6, liveId) == &player);
    current = 0;
    CHECK(!bindings.missing(6, liveId));
    current = 6;
    bindings.remember(1, &another, name);
    CHECK(!bindings.missing(1, liveId));
    bindings.remember(9, nullptr, name);
    CHECK(!bindings.missing(9, liveId));
    current = 9;
    CHECK(bindings.missing(6, liveId) == &player);
    current = 4;
    bindings.remember(4, nullptr, name);
    CHECK(!bindings.missing(6, liveId));
    CHECK(!hf1::RestoreIds{}.missing(6, liveId));
    {
        hf1::RestoreCars cars;
        int actor = 0, model = 0, next = 0;
        unsigned char transform[0x5c]{};
        cars.remember(&actor, &model, "test", transform);
        CHECK(!cars.claim(&next, &model, "test", transform));
        CHECK(!cars.claim(&actor, &next, "test", transform));
        CHECK(!cars.claim(&actor, &model, "test", transform));
        cars.remember(&actor, &model, "test", transform);
        transform[0x30] = 1;
        CHECK(!cars.claim(&actor, &model, "test", transform));
        cars.remember(&actor, &model, "test", transform);
        CHECK(!cars.claim(&actor, &model, "new", transform));
        cars.remember(&actor, &model, "test", transform);
        cars.forget(&actor);
        CHECK(!cars.claim(&actor, &model, "test", transform));
        cars.remember(&actor, &model, "test", transform);
        CHECK(cars.claim(&actor, &model, "test", transform));
        CHECK(!cars.claim(&actor, &model, "test", transform));
        cars.record(&next, "test");
        cars.record(&actor, "other");
        CHECK(cars.claimed == 1 && !cars.confirmed);
        cars.record(&actor, "test");
        cars.record(&actor, "test");
        CHECK(cars.confirmed == 1);
    }
    struct Point { float vectors[9], pos[3], width; int index, turn; };
    Point point{{}, {9, 8, 7}, .375f, -1, 2};
    struct Path { char pad[24]; Point *first; } path{{}, &point};
    unsigned char nodes[2][34]{};
    struct Web { void *vt, *nodes; unsigned capacity, count; } web{nullptr, nodes, 2, 2};
    struct Scene { char pad[64]; Web *web; } scene{{}, &web};
    for (unsigned i = 0; i < 2; ++i) {
        float pos[] = {float(i + 1), 0.f, 3.f};
        std::memcpy(nodes[i], pos, sizeof pos);
        nodes[i][16] = 50;
    }
    for (int id : {-1, 0, 1, 2, 0x7fffffff}) {
        point.index = id;
        const bool direct = id < 0 || id >= 2;
        float result[4]{};
        ProbeWaypoint(&scene, &path, result);
        CHECK(result[0] == (direct ? point.width : 50.f) && result[1] == result[0]);
        CHECK(result[2] == (direct ? 9.f : float(id + 1)) && result[3] == (direct ? 7.f : 3.f));
        CHECK(point.index == id && point.turn == 2);
    }
    struct Target { char pad[0x88]; void *frame; } target{};
    const unsigned saved[] = {19, 20};
    const unsigned *cursor = saved + 1;
    for (int normal : {0, 1}) {
        target.frame = nullptr;
        CHECK(!ProbeAim(nullptr, &cursor, normal));
        CHECK(!ProbeAim(&target, &cursor, normal));
        target.frame = &target;
        CHECK(ProbeAim(&target, &cursor, normal) == &target && cursor == saved + 1);
    }
}

// noinline plus volatile function pointers prevent the optimizer from
// folding calls, inferring the test bodies' clobbers, or skipping the ABI.
__declspec(noinline) void closeImpl(void *ptr) {
    auto *m = static_cast<Mission *>(ptr);
    m->opened = false;
    m->name = nullptr;
    m->ticks = 0;
}
__declspec(noinline) void tickImpl(void *ptr, int ms) {
    auto *m = static_cast<Mission *>(ptr);
    m->ticks += ms;
    m->flags ^= 3;
}
auto *volatile closeMission = closeImpl;
auto *volatile tick = tickImpl;
bool inLoad;
unsigned loadStarts, loadEnds;
__declspec(noinline) bool initImpl(void *game) {
    CHECK(inLoad);
    return game == &first;
}
auto *volatile initGame = initImpl;
unsigned diffCalls, changePlans;
__declspec(noinline) void diffImpl(void *game, const char *name) {
    CHECK(name && game && inLoad == (game == &first));
    ++diffCalls;
}
auto *volatile diffGame = diffImpl;

__declspec(noinline) int openImpl(void *ptr, const char *name, bool debug, unsigned flags, bool progress) {
    auto *m = static_cast<Mission *>(ptr);
    closeMission(ptr);
    m->name = name;
    m->flags = flags + (debug ? 0x100u : 0u) + (progress ? 0x400u : 0u);
    m->opened = flags != 0;
    tick(ptr, 5);
    return m->opened ? 0 : 1;
}
__declspec(noinline) unsigned menuImpl(void *ptr, bool run, bool option) {
    auto *m = static_cast<Mission *>(ptr);
    if (run) tick(m, 17);
    m->menu += option ? 13 : 7;
    return m->menu;
}
auto *volatile openMission = openImpl;
auto *volatile menu = menuImpl;
__declspec(noinline) void drawImpl(void *hud) {
    auto *m = static_cast<Mission *>(hud);
    m->menu += 1;
    m->flags ^= 42;
}
auto *volatile draw = drawImpl;

__declspec(noinline) unsigned sceneImpl(unsigned stage, unsigned a, unsigned b) {
    return stage * 100 + a * 10 + b;
}
auto *volatile stage = sceneImpl;
unsigned char keyboard[256]{};
int reads, filters;
__declspec(noinline) int keyboardImpl(void *graph) {
    ++reads;
    keyboard[17] = 128;
    return graph == active ? 0 : -1;
}
__declspec(noinline) void controlsImpl(void *p, bool update) {
    auto *m = static_cast<Mission *>(p);
    m->ticks += update ? 2 : 1;
    m->flags = 0x509 ^ 3;
}
auto *volatile keyboardUpdate = keyboardImpl;
auto *volatile controlsUpdate = controlsImpl;
int filtered(unsigned char *raw) {
    CHECK(raw == keyboard && raw[17] == 128);
    raw[17] = 0;
    return 1;
}
int filteredActions() {
    CHECK(first.ticks == 6);
    return ++filters;
}
__declspec(noinline) void *sectorImpl(void *scene, const void *eye, void *hint) {
    return eye && scene == &first ? hint : scene;
}
auto *volatile sector = sectorImpl;
void *selectedSector(const void *scene, const void *eye) {
    return scene == &first && eye == &other ? &active : nullptr;
}
unsigned drawHits[4], groupBegins, groupEnds, copyHits;
template<int I> __declspec(noinline) void groupImpl(void *visual, void *entry) {
    if (visual && entry) ++drawHits[I];
}
using DrawGroup = void (*)(void *, void *);
DrawGroup volatile groups[] = {groupImpl<0>, groupImpl<1>, groupImpl<2>, groupImpl<3>};
__declspec(noinline) void copyImpl(void *visual, unsigned char *dst, unsigned stride, int index) {
    if (visual && dst) dst[0] = static_cast<unsigned char>(stride + index);
}
auto *volatile copyVertices = copyImpl;
__declspec(noinline) void fogImpl(unsigned char *dst, float *, unsigned stride, unsigned count, void *, int mode) {
    for (unsigned i = 0; i < count; ++i) dst[i * stride] = mode ? 32 : 223;
}
auto *volatile fog = fogImpl;
int renderImpl(void *, void *);
auto *volatile render = renderImpl;
__declspec(noinline) int renderImpl(void *driver, void *scene) {
    unsigned char data[4] = {0, 9, 0, 8};
    fog(data, nullptr, 2, 2, driver, 1);
    CHECK(data[1] == 9 && data[3] == 8 && data[0] == data[2]);
    for (auto call : groups) call(driver, scene);
    copyVertices(driver, data, 16, 2);
    if (scene == &first) CHECK(render(driver, &other) == 9);
    CHECK(stage(1, 2, 3) == 123 && stage(1, 3, 2) == 132);
    CHECK(stage(2, 7, 8) == 278);
    return scene == &first ? 12 : 9;
}
int sceneEvent(unsigned event, void *scene, int world) {
    CHECK(world == (scene == &first));
    CHECK(event >= MML_RENDER_BEGIN && event <= MML_RENDER_UI_END);
    eventLog += (world ? "BWEUI" : "bweui")[event - MML_RENDER_BEGIN];
    return 1;
}

void begin(void *ptr, const char *name) {
    CHECK(ptr == active);
    if (live) CHECK(mml_engine_open(name));
    else eventLog += std::string("<") + name + ">";
}
void end() {
    if (live) CHECK(mml_engine_close());
    else eventLog += '/';
}
void update(int ms) {
    if (live) {
        if (paused) CHECK(mml_engine_pause(0));
        paused = false;
        CHECK(mml_engine_tick(ms / 1000.0));
    } else eventLog += std::to_string(ms);
}
void pause() {
    if (live) {
        if (!paused) CHECK(mml_engine_pause(1));
        paused = true;
    } else eventLog += 'P';
}
int observed, beforeHits, afterHits;
__declspec(noinline) void *makeHuman(Mission *h) { h->flags = 42; return h; }
__declspec(noinline) void destroyActor(Mission *h) { h->flags = 0; }
__declspec(noinline) void *deleteActor(Mission *h, unsigned x) { h->flags = x; return h; }
__declspec(noinline) bool applyHit(Mission *h, int type, const float *dir, const float *pos, const float *normal,
                                 float damage, void *attacker, unsigned part, void *frame) {
    CHECK(dir[2] == 3 && pos[0] == 4 && normal[2] == 8 && attacker == &other && frame == &first);
    CHECK(type == 8 && part == 2);
    h->flags += unsigned(damage);
    return true;
}
auto *volatile make = makeHuman;
auto *volatile destroy = destroyActor;
auto *volatile del = deleteActor;
auto *volatile strike = applyHit;
int trackLife(void *p, int created) {
    CHECK(p == &other && other.flags == (created ? 42u : 47u));
    return ++observed;
}
int trackHit(MmlEngineHit *h, int after) {
    CHECK(h->human == &other && h->part == 2);
    if (after) { CHECK(h->damage == 5 && other.flags == 47); return ++afterHits; }
    ++beforeHits;
    if (h->damage == 1) return -1;
    h->damage /= 2;
    return 1;
}
struct Vec { float data[3]; };
unsigned effectCount;
__declspec(noinline) bool fireImpl(void *game, void *owner, Vec pos, Vec dir, float damage, int fx, void *frame, int count) {
    CHECK(game == &first && owner == &other && pos.data[1] == 5 && dir.data[2] == 3);
    CHECK(damage == 100 && fx == 14 && frame == &first && count == 8);
    volatile float *scatter = dir.data;
    scatter[2] = 45;
    return false;
}
__declspec(noinline) void boomImpl(void *game, void *owner, float *pos, float range, float damage, bool world,
                                   bool big, bool smoke, int sound) {
    CHECK(game == &first && owner == &other && range == 9 && damage == 250);
    CHECK(world && !big && smoke && sound == -1);
    pos[1] = 7;
}
auto *volatile boom = boomImpl;
__declspec(noinline) bool carImpl(void *car, unsigned flags) {
    CHECK(car == &other && flags == 53);
    float pos[]{4,5,6};
    boom(&first, car, pos, 9, 250, true, false, true, -1);
    return pos[1] == 7;
}
auto *volatile fire = fireImpl;
auto *volatile blowCar = carImpl;
int checkEffect(const MmlEngineEffect *e) {
    CHECK(e->actor == &other && unsigned(e->kind) == ++effectCount);
    if (e->kind == MML_EFFECT_SHOT)
        CHECK(e->pos[1] == 5 && e->dir[2] == 3 && e->damage == 100 && e->count == 8);
    if (e->kind == MML_EFFECT_EXPLOSION)
        CHECK(e->pos[1] == 7 && e->range == 9 && e->damage == 250);
    return 1;
}
struct Lifetime {
    void *table = nullptr;
    int refs = 2;
    int result = 0;
};
int finalReleases;
__declspec(noinline) int frameDrop(Lifetime *f) { f->result += 7; return --f->refs; }
__declspec(noinline) int meshDrop(Lifetime *f) { f->result += 13; return --f->refs; }
__declspec(noinline) int levelDrop(Lifetime *f) { f->result += 47; return --f->refs; }
__declspec(noinline) void frameEnd(Lifetime *f) { f->result += 17; f->refs = -1; }
__declspec(noinline) void *frameErase(Lifetime *f, unsigned flags) {
    f->result += 19 + flags;
    f->refs = -2;
    return f;
}
auto *volatile frameDropCall = frameDrop;
auto *volatile meshDropCall = meshDrop;
auto *volatile levelDropCall = levelDrop;
auto *volatile frameEndCall = frameEnd;
auto *volatile frameEraseCall = frameErase;
struct ShipPair {
    char pad[0x10]{};
    void *model = nullptr;
    char rest[0x18]{};
    void *sound = nullptr;
};
struct ShipSound {
    Lifetime frame;
    char pad[0x120]{};
    unsigned type = 4;
    char rest[12]{};
    void *parent = nullptr;
};
static_assert(sizeof(ShipPair) == 0x38 && offsetof(ShipSound, parent) == 0x140);
struct Bridge { char pad[0x1a0]{}; unsigned index = 1, calls = 0; };
__declspec(noinline) void bridgeStart(Bridge *b) { b->calls += 17; }
__declspec(noinline) void bridgeStop(Bridge *b) { b->calls += 31; }
auto *volatile startBridge = bridgeStart;
auto *volatile stopBridge = bridgeStop;
int nativeSolves, nativeContacts, begins, ends, reports;
__declspec(noinline) bool carSolve(void *v, float seconds, float drag, float front, float rear, float f, float r) {
    CHECK(v == &first && (seconds == .25f || seconds == .5f) && drag == 7 &&
          front == 8 && rear == 9 && f == 10 && r == 11);
    ++nativeSolves;
    return seconds == .25f;
}
__declspec(noinline) void carContact(void *c, const void *j, const void *n, const void *p, float f,
                                      const void *vel, void *o, const void *primitive, bool flag) {
    CHECK(c == &first && j == &begins && n == &ends && p == &nativeSolves && f == 17 &&
          vel == &reports && o == &nativeContacts && primitive == &first && flag);
    ++nativeContacts;
}
auto *volatile solveCar = carSolve;
auto *volatile contactCar = carContact;
int nativeSteps, offeredSteps;
__declspec(noinline) bool carStep(void *v, float seconds, float front, float rear) {
    CHECK(v == &first && (seconds == .25f || seconds == .5f) && front == 5 && rear == 12);
    ++nativeSteps;
    return false;
}
auto *volatile stepVehicle = carStep;
bool hideStock = false;
__declspec(noinline) const char *lookup(void *db, unsigned id) { return db && id ? "native" : ""; }
__declspec(noinline) const char *nullableLookup(void *db, unsigned id) { return db && id ? "original" : nullptr; }
auto *volatile lookupCall = lookup;
auto *volatile nullableCall = nullableLookup;
void preflight(hf1::Sites sites, hf1::Sink sink) {
    sites.vehicle = reinterpret_cast<void *>(carStep);
    sites.move = reinterpret_cast<void *>(carSolve);
    sites.contact = reinterpret_cast<void *>(carContact);
    sink.moveBegin = [](void *v, float seconds) {
        CHECK(v == &first && (seconds == .25f || seconds == .5f) && nativeSolves == begins);
        return ++begins != 3 ? 1 : 0;
    };
    sink.moveEnd = [](void *v, int ok) {
        CHECK(v == &first && nativeSolves == ends + 1 && ok == (ends == 0));
        return ++ends;
    };
    sink.contact = [](void *c, const void *j, const void *p, void *o, const void *primitive) {
        CHECK(c == &first && j == &begins && p == &nativeSolves && o == &nativeContacts &&
              primitive == &first && nativeContacts == reports + 1);
        return ++reports;
    };
    sites.getText = reinterpret_cast<void *>(lookup);
    sites.getTextOrNull = reinterpret_cast<void *>(nullableLookup);
    sink.text = [](unsigned id) -> const char * { return id == 10 ? "mine" : nullptr; };
    sink.hideHud = [] { return int(hideStock); };
    sink.vehicle = [](void *v, float seconds) {
        CHECK(v == &first);
        ++offeredSteps;
        return seconds == .25f ? 1 : 0;
    };
    sites.lifetime = {reinterpret_cast<void *>(frameDrop), reinterpret_cast<void *>(meshDrop),
                      reinterpret_cast<void *>(levelDrop), reinterpret_cast<void *>(frameEnd), reinterpret_cast<void *>(frameErase)};
    ShipPair ships[2];
    int soundMethods = 0;
    sites.ships = {reinterpret_cast<void *>(bridgeStart), reinterpret_cast<void *>(bridgeStop), ships, &soundMethods};
    sink.release = [](void *f) {
        CHECK(static_cast<Lifetime *>(f)->refs == 1);
        return ++finalReleases;
    };
    hf1::Sites invalid = sites;
    invalid.ai.first = invalid.open;
    CHECK(!hf1::install(invalid, sink));
    invalid = sites;
    invalid.getText = nullptr;
    CHECK(!hf1::install(invalid, sink));
    invalid = sites;
    invalid.lifetime.mesh = nullptr;
    CHECK(!hf1::install(invalid, sink) && !hf1::lifetimesReady());
    invalid = sites;
    invalid.menu = invalid.tick; // late failure must unwind earlier hooks
    CHECK(!hf1::install(invalid, sink));
    invalid = sites;
    invalid.sceneCallback = invalid.render;
    CHECK(!hf1::install(invalid, sink) && !hf1::renderReady());
    invalid = sites;
    invalid.controlsUpdate = invalid.keyboardUpdate;
    CHECK(!hf1::install(invalid, sink));
    invalid = sites;
    invalid.hit = invalid.actorDtor;
    CHECK(!hf1::install(invalid, sink));
    invalid = sites;
    invalid.explosion = nullptr;
    CHECK(!hf1::install(invalid, sink));
    first.scene = &first;
    CHECK(!openMission(&first, "initial", true, 9, true));
    CHECK(eventLog.empty() && first.flags == (0x509 ^ 3) && first.ticks == 5);
    sites.saves.game = offsetof(Mission, scene);
    sites.lookup.gameInit = reinterpret_cast<void *>(initImpl);
    sites.lookup.diff = reinterpret_cast<void *>(diffImpl);
    sink.readChanges = [](const char *name) {
        CHECK(inLoad && !strcmp(name, "apply.chg"));
        ++changePlans;
    };
    sink.io = [](bool start, load_lookup::Mode) {
        CHECK(inLoad != start);
        inLoad = start;
        if (start) ++loadStarts;
        else ++loadEnds;
    };
    CHECK(hf1::install(sites, sink) && !hf1::install(sites, sink));
    CHECK(hf1::lifetimesReady());
    CHECK(stepVehicle(&first, .25f, 5, 12) && !stepVehicle(&first, .5f, 5, 12));
    std::thread([&] { CHECK(!stepVehicle(&first, .25f, 5, 12)); }).join();
    CHECK(nativeSteps == 2 && offeredSteps == 2);
    auto invoke = [] {
        CHECK(solveCar(&first, .25f, 7, 8, 9, 10, 11));
        contactCar(&first, &begins, &ends, &nativeSolves, 17, &reports, &nativeContacts, &first, true);
    };
    invoke();
    CHECK(!solveCar(&first, .5f, 7, 8, 9, 10, 11));
    invoke();
    std::thread(invoke).join();
    CHECK(nativeSolves == 4 && begins == 3 && ends == 2 && reports == 2 && nativeContacts == 3);
    CHECK(std::string(lookupCall(&first, 10)) == "mine" && std::string(nullableCall(&first, 10)) == "mine");
    CHECK(std::string(lookupCall(&first, 4)) == "native" && !nullableCall(&first, 0));
    std::thread([&] { CHECK(std::string(nullableCall(&first, 10)) == "original"); }).join();
    Lifetime a{}, b{};
    CHECK(frameDropCall(&a) == 1 && meshDropCall(&b) == 1 && !finalReleases);
    CHECK(!frameDropCall(&a) && !meshDropCall(&b) && finalReleases == 2);
    a.refs = b.refs = 1;
    frameEndCall(&a);
    CHECK(frameEraseCall(&b, 3) == &b && finalReleases == 4);
    CHECK(a.result == 31 && b.result == 48);
    Lifetime level{};
    CHECK(levelDropCall(&level) == 1 && !levelDropCall(&level) && finalReleases == 5 && level.result == 94);
    Bridge bridge, otherBridge;
    ShipSound horn[2];
    for (int i = 0; i < 2; ++i) {
        ships[i].model = horn[i].parent = &ships[i];
        ships[i].sound = &horn[i];
        horn[i].frame.table = &soundMethods;
        horn[i].frame.refs = 1;
    }
    startBridge(&bridge);
    stopBridge(&otherBridge);
    CHECK(horn[0].frame.refs == 1 && horn[1].frame.refs == 1);
    stopBridge(&bridge);
    CHECK(bridge.calls == 48 && !ships[0].sound && !ships[1].sound && finalReleases == 7);
    stopBridge(&bridge);
    CHECK(!horn[0].frame.refs && !horn[1].frame.refs && finalReleases == 7);
    for (int i = 0; i < 2; ++i) {
        ships[i].sound = &horn[i];
        horn[i].frame.refs = 1;
    }
    startBridge(&bridge);
    CHECK(!frameDropCall(&horn[0].frame));
    horn[0].frame.refs = 1; // address reused before the bridge shuts down
    ships[1].sound = &otherBridge;
    stopBridge(&bridge);
    CHECK(horn[0].frame.refs == 1 && horn[1].frame.refs == 1 && finalReleases == 8);
    float dir[]{1,2,3}, pos[]{4,5,6}, normal[]{6,7,8};
    auto testEffects = [] {
        CHECK(!fire(&first, &other, {{4,5,6}}, {{1,2,3}}, 100, 14, &first, 8));
        CHECK(blowCar(&other, 53));
    };
    testEffects();
    std::thread(testEffects).join();
    CHECK(effectCount == 3);
    CHECK(make(&other) == &other && observed == 1);
    CHECK(strike(&other, 8, dir, pos, normal, 10, &other, 2, &first));
    CHECK(!strike(&other, 8, dir, pos, normal, 1, &other, 2, &first));
    destroy(&other);
    other.flags = 47;
    CHECK(del(&other, 7) == &other && other.flags == 7 && observed == 3);
    std::thread([&] { CHECK(strike(&other, 8, dir, pos, normal, 10, &other, 2, &first)); }).join();
    CHECK(other.flags == 17 && beforeHits == 2 && afterHits == 1);
    CHECK(keyboardUpdate(&first) == 0 && !keyboard[17]);
    CHECK(keyboardUpdate(&other) == -1 && keyboard[17] && reads == 2);
    controlsUpdate(&first, false);
    controlsUpdate(&other, true);
    CHECK(filters == 1);
    first.ticks = 5;
    other.ticks = 0;
    CHECK(hf1::renderReady() && stage(1, 0, 0) == 100 && eventLog.empty());
    std::thread([&] { CHECK(render(&active, &first) == 12); }).join();
    CHECK(sector(&first, &other, &first) == &active && sector(&first, &first, &other) == &other);
    std::thread([&] { CHECK(sector(&first, &other, &first) == &first); }).join();
    CHECK(eventLog.empty() && render(&active, &first) == 12 && eventLog == "BFWUIE");
    CHECK(render(&active, &other) == 9 && eventLog == "BFWUIEbwuie");
    CHECK(groupBegins == 4 && groupEnds == 2 && copyHits == 3);
    CHECK(drawHits[0] == 5 && drawHits[1] == 5 && drawHits[2] == 5 && drawHits[3] == 4);
    eventLog.clear();
    draw(&other);
    std::thread([&] { draw(&first); }).join();
    CHECK(first.menu == 1 && other.menu == 1 && eventLog.empty());
    draw(&first);
    CHECK(first.menu == 2 && eventLog == "H");
    hideStock = true;
    draw(&first);
    CHECK(first.menu == 2 && eventLog == "HH");
    hideStock = false;
    first.menu = 0;
    eventLog.clear();
    hf1::sync();
    hf1::sync();
    tick(&first, 7);
    CHECK(eventLog == "<initial>7" && first.ticks == 12);
    CHECK(!openMission(&other, "inactive", true, 2, false));
    tick(&other, 9);
    closeMission(&other);
    std::thread([&] { tick(&first, 29); }).join();
    CHECK(eventLog == "<initial>7" && first.ticks == 41);
    CHECK(openMission(&first, "bad", false, 0, true) == 1);
    CHECK(!inLoad && loadStarts == 1 && loadEnds == 1);
    tick(&first, 55);
    CHECK(eventLog == "<initial>7/<bad>/" && first.ticks == 60);
    CHECK(!openMission(&first, "ok", true, 0x234500, true));
    diffGame(&first, "inside.chg");
    CHECK(inLoad && !changePlans);
    CHECK(inLoad && !initGame(&other) && inLoad && initGame(&first));
    CHECK(!inLoad && loadStarts == 2 && loadEnds == 2);
    diffGame(&other, "other.chg");
    diffGame(&first, "apply.chg");
    CHECK(!inLoad && diffCalls == 3 && changePlans == 1 && loadStarts == 3 && loadEnds == 3);
    CHECK(first.flags == (0x234a00 ^ 3));
    CHECK(menu(&first, true, true) == 13 && menu(&first, false, false) == 20);
    active = nullptr;
    hf1::sync();
    CHECK(eventLog == "<initial>7/<bad>/<ok>17P/");
    active = &first;
    hf1::sync();
    first.opened = false;
    hf1::sync();
    hf1::uninstall();
    CHECK(!openMission(&first, "after", true, 3, true));
    closeMission(&first);
    CHECK(eventLog == "<initial>7/<bad>/<ok>17P/<ok>/");
    CHECK(loadStarts == 3 && loadEnds == 3);
}
void archiveRanges() {
    using namespace hf1::pack;
    constexpr uint32_t chunk = chunkSize;
    std::vector<unsigned char> data(2 * chunk + 123);
    for (size_t j = 0; j < data.size(); ++j) data[j] = static_cast<unsigned char>(j * 17 + (j >> 8));
    const wchar_t *path = L"synthetic.dta";
    HANDLE src = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(src != INVALID_HANDLE_VALUE);
    DWORD done = 0;
    CHECK(WriteFile(src, "test", 4, &done, nullptr) && done == 4);
    CloseHandle(src);
    auto open = [&] { return CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr); };
    src = open();
    CHECK(src != INVALID_HANDLE_VALUE);
    {
        Library library;
        auto copy = [&] {
            auto bytes = std::make_unique<unsigned char[]>(data.size());
            memcpy(bytes.get(), data.data(), data.size());
            return bytes;
        };
        const uint32_t size = static_cast<uint32_t>(data.size());
        File entry{src, size, 45, 0};
        CHECK(!library.add(entry, copy(), size - 1));
        CHECK(library.add(entry, copy(), size));
        CHECK(!library.add(entry, copy(), size));
        Cache reader;
        reader.start({}, "synthetic", true, &library);
        auto p = reader.find({src, size, 45, chunk - 1}, chunk + 2);
        CHECK(p && !memcmp(p, data.data() + chunk - 1, chunk + 2));
        CHECK(reader.resident({src, size, 45, chunk - 1}, chunk + 2) == p);
        CHECK(!reader.resident({src, size, 45, size - 1}, 2));
        CHECK(!reader.resident({src, size, 44, 0}, 2));
        CHECK(!reader.find({src, size, 45, size - 1}, 2));
        CHECK(!reader.find({src, size - 1, 45, 0}, 2));
        CHECK(!reader.find({src, size, 44, 0}, 2));
        reader.closed(src);
        Archives liveSources;
        CHECK(!reader.collect(liveSources));
        CHECK(reader.find(entry, size) && reader.collect(liveSources) && liveSources.current());
        reader.checked(false);
        CHECK(!reader.resident(entry, 1));
        CHECK(!reader.find(entry, 1));
        auto stats = reader.finish();
        CHECK(stats.ram == 2 && stats.wrong == 1 && !stats.chunks && !stats.workers);
        CHECK(!reader.repeat(entry, 1));
        reader.start({}, "synthetic", false, &library);
        CHECK(!reader.repeat(entry, 1));
        auto *base = reader.find(entry, 1);
        CHECK(base && reader.repeat({src, size, 45, size - 1}, 1) == base + size - 1);
        CHECK(!reader.repeat({src, size, 45, size - 1}, 2));
        CHECK(!reader.repeat({src, size, 45, UINT32_MAX}, 1));
        CHECK(!reader.repeat({src, size, 44, 0}, 1));
        CHECK(!reader.repeat({src, size - 1, 45, 0}, 1));
        CHECK(!reader.repeat({INVALID_HANDLE_VALUE, size, 45, 0}, 1));
        reader.forgetHandles();
        CHECK(!reader.repeat(entry, 1) && reader.find(entry, 1) == base);
        reader.closed(src);
        CHECK(!reader.repeat(entry, 1) && reader.find(entry, 1) == base);
        reader.checked(false);
        CHECK(!reader.repeat(entry, 1));
        stats = reader.finish();
        CHECK(stats.repeated == 1 && stats.ram == 4 && stats.bytes == 4 && !reader.repeat(entry, 1));
    }
    {
        Mapping m;
        char out[8]{};
        CHECK(m.seek(src, 0, nullptr, FILE_BEGIN, true, true) == 0);
        CHECK(m.read(src, out, 1, &done) && done == 1 && out[0] == 't');
        CHECK(m.finish() && !m.wrong);
        CHECK(m.seek(src, 1, nullptr, FILE_BEGIN, false, false) == 1);
        CHECK(m.read(src, out, 2, &done) && done == 2 && !memcmp(out, "es", 2));
        CHECK(m.read(src, out, 8, &done) && done == 1 && out[0] == 't');
        CHECK(m.read(src, out, 1, &done) && !done);
        CHECK(m.served == 2 && m.bytes == 3 && m.checked == 1 && !m.wrong && !m.failed && m.commits == 2);
        CHECK(m.seek(src, 1, nullptr, FILE_BEGIN, false, false) == 1);
        CHECK(m.read(src, out, 1, &done) && out[0] == 'e');
        CHECK(m.read(src, out, 1, &done) && out[0] == 's');
        CHECK(m.finish() && SetFilePointer(src, 0, nullptr, FILE_CURRENT) == 3);
        m.close(src);
        CHECK(!m.view(src, false));
        CHECK(m.seek(src, 2, nullptr, FILE_BEGIN, true, false) == 2);
        m.forgetHandles();
        CHECK(!m.view(src, false) && !m.cursor && SetFilePointer(src, 0, nullptr, FILE_CURRENT) == 2);
        CHECK(!m.retireViews());
        CHECK(m.seek(src, 1, nullptr, FILE_BEGIN, true, false) == 1 && m.cursor);
        CHECK(!m.retireViews() && m.cursor);
        CHECK(m.read(src, out, 1, &done) && done == 1 && out[0] == 'e');
        CHECK(m.finish() && m.retireViews() && !m.cursor && !m.view(src, true));
        CHECK(!m.retireViews() && SetFilePointer(src, 0, nullptr, FILE_CURRENT) == 2);
        CHECK(m.read(src, out, 2, &done) && done == 2 && !memcmp(out, "st", 2));
        CHECK(m.seek(src, 0, nullptr, FILE_BEGIN, true, false) == 0 && !m.cursor);
        CHECK(m.read(src, out, 4, &done) && done == 4 && !memcmp(out, "test", 4));
        CHECK(m.served == 5 && m.requests == 9 && !m.failed && !m.wrong);
    }
    Cache c;
    CHECK(CreateDirectoryW(L"hf1-cache-check", nullptr));
    c.start(L"hf1-cache-check", "local", false);
    constexpr uint32_t length = 3 * chunk;
    c.remember({src, length, 29, 0}, data.data(), chunk - 3);
    c.remember({src, length, 29, chunk - 3}, data.data() + chunk - 3, chunk + 3);
    c.remember({src, length, 29, 2 * chunk + 17}, data.data() + 2 * chunk, 123);
    c.remember({src, length, 29, 16}, data.data() + 16, 29);
    c.remember({src, length, 39, 80}, data.data() + 80, 27);
    Archives files;
    CHECK(!files.current() && c.collect(files) && files.current());
    CHECK(files.count == 1 && c.collect(files) && files.count == 1);
    auto invalid = files;
    ++invalid.entries[0].stamp.id;
    CHECK(!invalid.current() && !c.collect(invalid));
    CHECK(c.finish().captured == data.size() + 29 + 27);
    Cache::drain();
    {
        Library partial;
        auto bytes = std::make_unique<unsigned char[]>(chunk);
        memcpy(bytes.get(), data.data(), chunk);
        CHECK(partial.add({src, chunk, 9, 0}, std::move(bytes), chunk));
        c.start(L"hf1-cache-check", "local", true, &partial, true);
        CHECK(c.find({src, chunk, 9, 4}, 251));
        CHECK(c.find({src, length, 29, 0}, 120));
        CHECK(c.find({src, chunk, 9, 100}, 200));
        CHECK(c.find({src, length, 29, 1024}, 100));
        c.forgetHandles();
        CHECK(c.find({src, chunk, 9, 8}, 77));
        auto mixed = c.finish();
        CHECK(mixed.ram == 3 && mixed.served == 5 && mixed.chunks == 3);
    }
    c.start(L"hf1-cache-check", "local", true);
    auto answer = c.find({src, length, 29, chunk - 40}, 80);
    CHECK(answer && !memcmp(answer, data.data() + chunk - 40, 80));
    CHECK(!c.find({src, length, 29, 2 * chunk}, 1));
    CHECK(!c.find({src, length, 29, 2 * chunk - 1}, 2));
    CHECK(!c.find({src, length, 29, UINT32_MAX}, 1));
    CHECK(!c.find({src, length - 1, 29, 0}, 5));
    CHECK(!c.find({src, length, 30, 0}, 5));
    answer = c.find({src, length, 29, 2 * chunk + 17}, 123);
    CHECK(answer && !memcmp(answer, data.data() + 2 * chunk, 123));
    CHECK(c.find({src, length, 29, 17}, 1000));
    c.checked(false);
    CHECK(!c.find({src, length, 29, 0}, 1));
    auto s = c.finish();
    CHECK(s.chunks == 3 && !s.failed && s.workers && s.wrong == 1);
    c.start(L"hf1-cache-check", "another", false);
    File borrowed{src, length, 29, chunk - 40};
    File fresh{src, length, 35, 40};
    if (!c.find(borrowed, 80)) c.remember(borrowed, data.data() + chunk - 40, 80);
    CHECK(!c.find(fresh, 320));
    c.remember(fresh, data.data(), 320);
    auto plan = c.finish();
    CHECK(plan.captured == 320 && plan.pages == 3 && !plan.failed);
    Cache::drain();
    c.start(L"hf1-cache-check", "another", true);
    answer = c.find(borrowed, 80);
    CHECK(answer && !memcmp(answer, data.data() + chunk - 40, 80));
    c.forgetHandles();
    answer = c.find(fresh, 320);
    CHECK(answer && !memcmp(answer, data.data(), 320));
    CHECK(!c.find({src, length, 29, 2 * chunk + 17}, 123)); // outside this read plan
    plan = c.finish();
    CHECK(!plan.failed && plan.shared == 80 && plan.bytes == 400 && plan.chunks == 3);
    CHECK(plan.unplanned == 1 && !plan.notReady);
    {
        Library partial;
        auto supply = [&](uint32_t key) {
            auto bytes = std::make_unique<unsigned char[]>(length);
            memcpy(bytes.get(), data.data(), data.size());
            if (key == 29) memcpy(bytes.get() + 2 * chunk + 17, data.data() + 2 * chunk, 123);
            if (key == 35) memcpy(bytes.get() + 40, data.data(), 320);
            CHECK(partial.add({src, length, key, 0}, std::move(bytes), length));
        };
        supply(29);
        c.start(L"hf1-cache-check", "local", true, &partial, true, true);
        CHECK(c.find(borrowed, 80) && c.find({src, length, 29, 2 * chunk + 17}, 123));
        auto *mixedBytes = c.find({src, length, 39, 80}, 27);
        CHECK(mixedBytes && !memcmp(mixedBytes, data.data() + 80, 27));
        auto trimmed = c.finish();
        CHECK(trimmed.ram == 2 && trimmed.chunks == 1 && trimmed.residentPages == 2 && !trimmed.unplanned);
        // The borrowed pages are resident. Keep the primary's own data.
        c.start(L"hf1-cache-check", "another", true, &partial, true, true);
        CHECK(c.find(borrowed, 80) && c.find(fresh, 320));
        trimmed = c.finish();
        CHECK(trimmed.ram == 1 && trimmed.chunks == 1 && trimmed.residentPages == 2 && !trimmed.failed);
        supply(35);
        c.start(L"hf1-cache-check", "another", true, &partial, true, true);
        CHECK(c.find(borrowed, 80) && c.find(fresh, 320));
        trimmed = c.finish();
        CHECK(trimmed.ram == 2 && !trimmed.workers && !trimmed.chunks && trimmed.residentPages == 3);
    }
    // Work on new copies of these two synthetic images, and keep the
    // originals available for the source-identity check below.
    const std::wstring donor = L"\\25bf8e1a2393f1108d37029b.hf1p"; // local
    const std::wstring second = L"\\ae448ac86c4e8e4dec645729.hf1p"; // another
    auto copy = [](const std::wstring &dir, const std::wstring &leaf) {
        CHECK(CopyFileW((L"hf1-cache-check" + leaf).c_str(), (dir + leaf).c_str(), TRUE));
    };
    const std::wstring damaged = L"hf1-cache-damaged";
    CHECK(CreateDirectoryW(damaged.c_str(), nullptr));
    copy(damaged, second);
    c.start(damaged, "another", true); // no donor
    CHECK(!c.find(borrowed, 80));
    answer = c.find(fresh, 320);
    CHECK(answer && !memcmp(answer, data.data(), 320));
    CHECK(c.finish().chunks == 1);
    copy(damaged, donor);
    auto flip = [&](LONG offset, DWORD origin) {
        HANDLE file = CreateFileW((damaged + donor).c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        CHECK(file != INVALID_HANDLE_VALUE);
        auto pos = SetFilePointer(file, offset, nullptr, origin);
        CHECK(pos != INVALID_SET_FILE_POINTER);
        unsigned char byte;
        DWORD got = 0;
        CHECK(ReadFile(file, &byte, 1, &got, nullptr) && got == 1);
        byte ^= 1;
        CHECK(SetFilePointer(file, offset, nullptr, origin) == pos);
        CHECK(WriteFile(file, &byte, 1, &got, nullptr) && got == 1);
        CloseHandle(file);
    };
    flip(-1, FILE_END); // bad data on the last page
    c.start(damaged, "local", true);
    CHECK(!c.find({src, length, 29, 2 * chunk + 17}, 123));
    CHECK(c.find(borrowed, 80)); // independent pages still work
    CHECK(c.finish().failed == 1);
    flip(140, FILE_BEGIN); // bad range table
    c.start(damaged, "local", true);
    CHECK(!c.find(borrowed, 80));
    CHECK(c.finish().failed == 1);
    c.start(damaged, "another", true);
    CHECK(!c.find(borrowed, 80));
    CHECK(c.find(fresh, 320));
    CHECK(c.finish().chunks == 1);
    Resident held;
    std::vector<unsigned char> whole(Resident::minimum, 0x3c);
    const File large{src, Resident::minimum, 0x500, 0};
    held.keep(large, whole.data(), Resident::minimum - 1);
    CHECK(!held.size());
    held.keep(large, whole.data(), Resident::minimum);
    whole[0] = 0;
    held.keep(large, whole.data(), Resident::minimum);
    CHECK(held.size() == Resident::minimum && held.find(large, Resident::minimum)[0] == 0x3c);
    CHECK(!held.find({src, Resident::minimum, 0x500, 1}, Resident::minimum));
    CHECK(!held.find({src, Resident::minimum, 0x600, 0}, Resident::minimum));
    CHECK(!held.find(large, Resident::minimum - 1));
    CloseHandle(src);
    CHECK(MoveFileW(path, L"original.dta"));
    CHECK(CopyFileW(L"original.dta", path, TRUE));
    src = open();
    CHECK(src != INVALID_HANDLE_VALUE);
    files.entries[0].file = src; // even reusing the numeric handle cannot admit a replacement
    CHECK(!files.current());
    c.start(L"hf1-cache-check", "local", true);
    CHECK(!c.find({src, length, 29, 0}, 1));
    CHECK(!held.find({src, Resident::minimum, 0x500, 0}, Resident::minimum));
    held.reset();
    CHECK(!held.size());
    c.finish();
    CloseHandle(src);
}
void textureReferences(const std::string &base, const std::string &file) {
    using namespace hf1::loading;
    char previous[512]{};
    DWORD length = GetEnvironmentVariableA("MAFIA_RE_ROOT", previous, sizeof previous);
    CHECK(length < sizeof previous && SetEnvironmentVariableA("MAFIA_RE_ROOT", base.c_str()));
    char path[] = "12345678Maps\\Mixed.bmp";
    Texture t{};
    t.image = &t;
    t.path = path;
    t.name = path + 13;
    t.ready = 1;
    t.width = t.height = 64;
    t.format = 0x31545844;
    t.actual = t.flags = 0x380;
    t.refs = 1;
    auto release = +[](const Texture *tex) -> int { return --const_cast<Texture *>(tex)->refs; };
    const void *methods[]{reinterpret_cast<void *>(release)};
    t.methods = methods;
    struct Graph { const void *const *methods; Texture *texture; };
    auto create = +[](void *g, const char *name, const char *alpha, unsigned flags, const Texture **found) -> int {
        auto *tex = static_cast<Graph *>(g)->texture;
        CHECK(name == tex->name && !alpha && flags == tex->flags);
        ++tex->refs;
        *found = tex;
        return 0;
    };
    const void *graphMethods[]{nullptr, reinterpret_cast<void *>(create)};
    Graph graph{graphMethods, &t};
    const Texture *items[]{&t};
    Textures table{items, 1, 1};
    TextureIndex index;
    TextureScene before, after;
    CHECK(before.begin(&graph, &t) && after.begin(&graph, &t));
    CHECK(!before.matches(&graph, &graph) && before.matches(&graph, &t));
    CHECK(!before.eligible(&t, methods));
    before.note(&t, true);
    CHECK(before.eligible(&t, methods));
    char cityPath[] = "12345678Maps\\0mapar.bmp";
    Texture map = t;
    map.path = cityPath;
    map.name = cityPath + 13;
    map.flags = map.actual = 0;
    map.width = map.height = 1024;
    map.format = 23;
    CHECK(TextureScene::cityMap(&map, methods, {}) && !TextureScene::opaque(&map, methods, {}));
    CHECK(!TextureScene::cityMap(&map, methods, {"0MAPAR"}));
    map.format = 22;
    CHECK(!TextureScene::cityMap(&map, methods, {}));
    map.format = 23;
    map.lock = &map;
    CHECK(!TextureScene::cityMap(&map, methods, {}));
    map.lock = nullptr;
    map.refs = 2;
    CHECK(!TextureScene::cityMap(&map, methods, {}));
    t.lock = &t;
    CHECK(!before.eligible(&t, methods));
    t.lock = nullptr;
    t.actual ^= 4;
    CHECK(!before.eligible(&t, methods));
    t.actual = t.flags;
    {
        TextureTransfer transfer;
        transfer.take(&graph, methods, methods, table, index, before, after);
        CHECK(!transfer.size() && t.refs == 1);
        transfer.take(&graph, graphMethods, methods, table, index, before, after);
        Texture unrelated{};
        CHECK(transfer.size() == 1 && t.refs == 2 && after.eligible(&t, methods));
        CHECK(transfer.contains(&t) && !transfer.contains(&unrelated));
        CHECK(transfer.release() == 1 && t.refs == 1 && !transfer.release());
        transfer.take(&graph, graphMethods, methods, table, index, before, after);
    }
    CHECK(t.refs == 1);
    before.note(&t, false);
    CHECK(!before.eligible(&t, methods));
    HANDLE added = CreateFileA(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                               CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(added != INVALID_HANDLE_VALUE);
    CloseHandle(added);
    CHECK(!after.stable() && !before.stable());
    TextureScene loose;
    CHECK(loose.begin(&graph, &t));
    loose.note(&t, true);
    CHECK(!loose.eligible(&t, methods));
    CHECK(DeleteFileA(file.c_str()) && !loose.stable());
    CHECK(SetEnvironmentVariableA("MAFIA_RE_ROOT", length ? previous : nullptr));
}
void preparedMusic() {
    using namespace hf1::music;
    const unsigned char data[]{0, 1, 2, 3, 4};
    Source source{data, sizeof data}, separate{data, sizeof data};
    unsigned char output[8]{};
    CHECK(Source::read(output, SIZE_MAX, 2, &source) == 0 && !source.pos);
    CHECK(Source::read(output, 2, 3, &source) == 5 && output[4] == 4 && !separate.pos);
    CHECK(Source::tell(&source) == 5 && Source::read(output, 1, 1, &source) == 0);
    CHECK(Source::seek(&source, INT64_MIN, SEEK_END) == -1 && Source::tell(&source) == 5);
    CHECK(Source::seek(&source, INT64_MAX, SEEK_CUR) == -1 && Source::tell(&source) == 5);
    CHECK(!Source::seek(&source, -2, SEEK_END) && !Source::seek(&source, -1, SEEK_CUR));
    CHECK(Source::tell(&source) == 2 && !Source::seek(&source, 0, SEEK_SET));
    CHECK(Source::seek(&source, 0, 81) == -1);
    Intro prefix, incomplete, chained;
    CHECK(!incomplete.decode([](char *, int, int *link) { *link = 0; return 0; }));
    CHECK(!chained.decode([](char *, int n, int *link) { *link = 1; return n; }));
    int number = 0;
    CHECK(prefix.decode([&](char *dst, int n, int *link) {
        *link = 0;
        const auto count = (std::min)(n, 1234);
        memset(dst, (number++ & 127), count);
        return count;
    }));
    int link = -1;
    char chunk[Intro::chunk];
    CHECK(prefix.read(chunk, 17, &link) == 17 && !link && !chunk[0]);
    CHECK(prefix.read(chunk, sizeof chunk, &link) == 1217 && !chunk[0]);
    for (int i = 1; i < number; ++i) {
        auto n = prefix.read(chunk, sizeof chunk, &link);
        CHECK(n > 0 && n <= 1234 && !link && chunk[n - 1] == (i & 127));
    }
    CHECK(prefix.position == Intro::size && !prefix.read(chunk, sizeof chunk, &link));
}
void preparedCatalog() {
    using hf1::loading::Catalog;
    std::vector<unsigned char> data(16);
    auto word = [&](size_t i, uint32_t v) { memcpy(data.data() + i, &v, 4); };
    auto name = [&](std::string value) {
        data.push_back(static_cast<unsigned char>(value.size()));
        data.insert(data.end(), value.begin(), value.end());
    };
    auto material = [&](uint32_t flags, const char *colour) {
        auto i = data.size();
        data.resize(i + 44);
        word(i, flags);
        if (flags & 0x80000) { data.resize(data.size() + 4); name("env.bmp"); }
        name(colour);
    };
    memcpy(data.data(), "4DS\0\x1d\0", 6);
    data[14] = 4;
    material(0x40000000, "a.bmp");
    name("mask.bmp");
    material(0x80000, "Wall.bmp");
    material(0, "CON.bmp");
    material(0, "..\\bad.bmp");
    const auto end = data.size();
    data.insert(data.end(), {1, 0, 0});
    Catalog c;
    for (size_t i = 0; i < data.size(); ++i) c.geometryIn("models\\prop.4ds", data.data(), i);
    CHECK(c.geometry.empty() && c.mentions.empty());
    c.blockModels.insert("PROP.I3D");
    CHECK(c.firstModel("models\\prop.4ds") && c.firstModel("models\\Prop.4ds") &&
          !c.firstModel("models\\prop.i3d") && !c.firstModel("missions\\prop.4ds") &&
          !c.firstModel("models\\other.4ds"));
    c.geometryIn("models\\prop.4ds", data.data(), data.size());
    CHECK(c.geometry.count("PROP.I3D") && c.mentions.size() == 1);
    for (auto stem : {"MASK", "WALL", "ENV", "OTHER"}) {
        Catalog mixed;
        mixed.looseImages.insert(stem);
        mixed.geometryIn("models\\prop.4ds", data.data(), data.size());
        const bool keep = !strcmp(stem, "OTHER");
        CHECK(mixed.geometry.count("PROP.I3D") == size_t(keep) && mixed.skippedModels == unsigned(!keep));
        CHECK(mixed.mentions.size() == 1 && mixed.firstImages.empty());
    }
    CHECK(c.firstImage("maps\\env.bmp") && c.firstImage("maps\\MASK_1.dx2") &&
          c.firstImage("maps\\Wall_7.dx1") && !c.firstImage("maps\\CON.bmp") && !c.firstImage("maps\\notwall.bmp"));
    data.resize(end);
    data[14] = 6;
    material(0x4000000, "moving.bmp");
    data.resize(data.size() + 18);
    material(0, "ground.bmp");
    data.insert(data.end(), {1, 0, 0});
    c.geometryIn("models\\anim.4ds", data.data(), data.size());
    CHECK(!c.geometry.count("ANIM.I3D") && c.mentions.size() == 2);
    Catalog mission;
    mission.geometryIn("missions\\test\\scene.4ds", data.data(), data.size());
    CHECK(mission.firstImage("maps\\wall_7.dx1") && mission.firstImage("maps\\env.bmp") &&
          mission.firstImage("maps\\moving.bmp") && mission.geometry.empty());
    mission.effects["CITY.WAV"] = 3;
    mission.effects["ONCE.WAV"] = 1;
    CHECK(mission.firstSound("sounds\\city.wav") && !mission.firstSound("sounds\\once.wav") &&
          !mission.firstSound("sounds\\city.ogg") && !mission.firstSound("sounds\\speech\\city.wav"));
    c.imageIn("wall_7.dx1");
    c.imageIn("Ground.bmp");
    Catalog hud;
    CHECK(Catalog::hudImage("maps\\0mapar.bmp") && Catalog::hudImage("maps\\0mapar_3.dx1") &&
          !Catalog::hudImage("maps\\0mapar2.bmp") && !Catalog::hudImage("maps\\fullmap.bmp"));
    hud.rankImages();
    CHECK(!hud.cityMap);
    hud.imageIn("0mapar.BMP");
    hud.rankImages();
    CHECK(hud.cityMap && hud.diffuse.empty());
    data.assign(10 + 86 + 66 + 8, 0);
    word(0, 500);
    word(2, 170);
    word(6, 1);
    word(10, 1000);
    word(12, 160);
    word(96, 2000);
    word(98, 74);
    word(102, 8);
    memcpy(data.data() + 106, "prop.i3d", 8);
    for (size_t i = 0; i < data.size(); ++i) CHECK(!c.blocksIn(data.data(), i));
    word(98, UINT32_MAX);
    CHECK(!c.blocksIn(data.data(), data.size()) && c.blocks.empty());
    word(98, 74);
    CHECK(c.blocksIn(data.data(), data.size()) && c.blocks.size() == 1);
    CHECK(c.blockModels.count("PROP.I3D"));
    CHECK(c.records == 1 && c.placements.count(data.data() + 96));
    const auto &block = c.placements.at(data.data() + 96);
    hf1::loading::Model model{"PROP.I3D", {}};
    hf1::loading::Models table{{}, &model, &model};
    CHECK(!block.matches(&table, 0));
    const auto open = [&](const auto *, const char *s) {
        CHECK(!strcmp(s, "prop.i3d"));
        table.last = table.first + 1;
        return 0;
    };
    CHECK(block.resolve(&table, 0, open) && !block.matches(&table, 1));
    hf1::loading::Placement output[2]{};
    hf1::loading::PlacementList list{output, output, output + 2};
    list.assign(block.items, nullptr);
    CHECK(block.equal(list) && list.last == output + 1 && output->instance == 0xffff && output->visible);
    output->padding[0] = 123;
    CHECK(block.equal(list));
    ++output->visualScale[3];
    CHECK(!block.equal(list));
    model.name = "ANOTHER.I3D";
    CHECK(!block.resolve(&table, 0, open));
    c.rankImages();
    c.rankProps();
    CHECK(c.props.size() == 1 && c.props.front() == "prop.i3d");
    CHECK(c.diffuse.size() == 2 && c.diffuse.front().name == "WALL.BMP" && c.diffuse.front().score == 2);
    // A scene object's own CT_NAME is followed by a CT_MODEL file.
    std::vector<unsigned char> scene{
        0x53,0x4c,59,0,0,0, 0,0x40,53,0,0,0, 0x10,0x40,47,0,0,0,
        0x11,0x40,10,0,0,0,9,0,0,0, 0x10,0,16,0,0,0,'n','a','m','e','d','p','r','o','p',0,
        0x12,0x20,15,0,0,0,'p','r','o','p','.','4','d','s',0};
    for (size_t i = 0; i < scene.size(); ++i) CHECK(!c.sceneIn(scene.data(), i));
    scene[46] = 99;
    CHECK(!c.sceneIn(scene.data(), scene.size()) && c.sceneRequests.empty());
    scene[46] = 15;
    CHECK(c.sceneIn(scene.data(), scene.size()) && c.sceneRequests.size() == 1);
    CHECK(c.sceneRequests.at(scene.data() + 44).file == "prop.i3d");
    std::array<unsigned char, 79> change{0xd2, 4, 79, 0, 0, 0, 100, 0, 73, 0, 0, 0, 9};
    change[56] = 3;
    memcpy(change.data() + 60, "car", 3);
    change[67] = 8;
    memcpy(change.data() + 71, "prop.i3d", 8);
    for (size_t i = 0; i < change.size(); ++i) CHECK(!c.changesIn(change.data(), i));
    change[67] = 9;
    CHECK(!c.changesIn(change.data(), change.size()) && c.changes.empty());
    change[67] = 8;
    CHECK(c.changesIn(change.data(), change.size()) && c.changes.size() == 1);
    CHECK(c.sceneRequests.at(change.data() + 63).file == "prop.i3d" &&
          c.sceneRequests.at(change.data() + 63).end == 79);
    c.rankProps(true);
    CHECK(c.changeModels.size() == 1 && c.changeModels.front() == "prop.i3d");
    CHECK(c.scenery.size() == 1 && c.scenery.front() == "prop.i3d");
    Catalog a;
    a.geometry = {"ROAD00.I3D", "ROAD11.I3D", "ROAD2A.I3D", "ROAD20.I3D", "WALK.I3D", "OTHER10.I3D"};
    unsigned char cars[0xa8] = "road", people[0x24] = "walk.i3d";
    a.actorTable(cars, sizeof cars - 1, true);
    CHECK(a.cars.empty());
    a.actorTable(cars, sizeof cars, true);
    a.actorTable(people, sizeof people, false);
    a.rankActors();
    CHECK((a.actors == std::vector<std::string>{"walk.i3d", "road00.i3d", "road11.i3d"}));
}
void looseMaps() {
    using namespace hf1::maps;
    CHECK(!plain("C:CHILD") && !plain("*.BMP") && !plain("A?B.BMP") && !plain("FOO. "));
    CHECK(!plain("NUL.BMP") && !plain("COM1") && !plain("..") && !plain("\xf1"));
    CHECK(plain("2FLARE+.BMP") && plain("ABC_1.DX2"));
    // The test runner provides a fresh working directory on a local disk.
    const std::string base = "maps-check-" + std::to_string(GetCurrentProcessId());
    CHECK(CreateDirectoryA(base.c_str(), nullptr));
    const auto folder = base + "\\Maps", file = folder + "\\Mixed.bmp";
    {
        Catalog test;
        CHECK(test.local.prepare(absolute(base.c_str())));
        test.cwd = absolute(base.c_str());
        const auto bank = base + "\\Anims", track = bank + "\\sample.tck";
        CHECK(test.missing(track.c_str()) == ERROR_PATH_NOT_FOUND);
        CHECK(CreateDirectoryA(bank.c_str(), nullptr));
        CHECK(test.missing(track.c_str()) == ERROR_FILE_NOT_FOUND);
        HANDLE anim = CreateFileA(track.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                  CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(anim != INVALID_HANDLE_VALUE);
        CloseHandle(anim);
        CHECK(!test.missing((bank + "\\Sample.TCK").c_str()));
        CHECK(!test.missing((base + "\\SaveGame\\sample.tck").c_str()));
        CHECK(!test.missing((base + "\\Other\\Anims\\sample.tck").c_str()));
        CHECK(DeleteFileA(track.c_str()));
        CHECK(test.missing(track.c_str()) == ERROR_FILE_NOT_FOUND);
        CHECK(RemoveDirectoryA(bank.c_str()));
        CHECK(test.missing(track.c_str()) == ERROR_PATH_NOT_FOUND);
        CHECK(test.missing(file.c_str()) == ERROR_PATH_NOT_FOUND);
        CHECK(CreateDirectoryA(folder.c_str(), nullptr));
        CHECK(test.missing(file.c_str()) == ERROR_FILE_NOT_FOUND);
        CHECK(!test.missing((folder + "\\*.bmp").c_str()));
        CHECK(!test.missing((folder + "\\child\\x.bmp").c_str()));
        CHECK(!test.missing((folder + "\\..\\Other.bmp").c_str()));
        CHECK(!test.missing((folder + "\\..\\Maps\\missing.bmp").c_str()));
        CHECK(!test.missing((folder + "\\missing.bmp...").c_str()));
        CHECK(!test.missing((folder + "\\missing.bmp ").c_str()));
        CHECK(!test.missing((folder + "\\missing.bmp:stream").c_str()));
        CHECK(!test.missing("C:Maps\\missing.bmp"));
        CHECK(!test.missing(nullptr));
        HANDLE h = CreateFileA(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                               CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        CloseHandle(h);
        CHECK(!test.missing((folder + "/MIXED.BMP").c_str()));
        CHECK(DeleteFileA(file.c_str()));
        CHECK(test.missing(file.c_str()) == ERROR_FILE_NOT_FOUND);
        textureReferences(base, file);
        textureReferences(base, folder + "\\mIxEd_4.DX1");
    }
    CHECK(RemoveDirectoryA(folder.c_str()));
    CHECK(RemoveDirectoryA(base.c_str()));
}
void loadReaders() {
    using namespace load_lookup;
    using namespace hf1::loading;
    struct Driver { int value = 1, count = 0; } driver;
    auto get = [](void *p, int id) { CHECK(id == 18); return static_cast<Driver *>(p)->value; };
    auto set = [](void *p, int id, int value) {
        CHECK(id == 18);
        auto &d = *static_cast<Driver *>(p);
        d.value = value;
        ++d.count;
        return 0;
    };
    for (int frames : {-1, 0, 1, 11}) {
        HiddenVisuals guard(&driver, frames, get, set);
        CHECK(!guard.changed() && driver.value == 1 && !driver.count);
    }
    {
        HiddenVisuals guard(&driver, 10, get, set);
        CHECK(guard.changed() && !driver.value && driver.count == 1);
        HiddenVisuals nested(&driver, 2, get, set);
        CHECK(!nested.changed() && driver.count == 1);
    }
    CHECK(driver.value == 1 && driver.count == 2);
    driver.value = 0;
    { HiddenVisuals guard(&driver, 3, get, set); CHECK(!guard.changed()); }
    CHECK(!driver.value && driver.count == 2);
    Suspension settling;
    for (unsigned i = 0; i < 12; ++i) settling.observe(1.f, 1.0001f, 83);
    CHECK(!settling.stable());
    settling.observe(1.f, .98f, 83);
    CHECK(!settling.quietMs);
    for (unsigned i = 0; i < 13; ++i) settling.observe(1.f, 1.0001f, 83);
    CHECK(settling.stable());
    settling.observe(1.f, .95f, 83);
    CHECK(!settling.stable());
    struct Name { StringHeader head; char bytes[16]; };
    Name n0{{1, 5}, "Sedan"}, n1{{2, 5}, "sedan"}, n2{{1, 9}, "Sedan.4ds"};
    Item items[] = {{nullptr, nullptr}, {nullptr, &n0.head}, {nullptr, &n1.head}, {nullptr, &n2.head}};
    Cache cache{nullptr, items, items + 4};
    CHECK(search(&cache, "SEDAN") == 16);
    CHECK(search(&cache, "sedan.4DS") == 48);
    SoundSource src0{{}, &n0.head}, src1{{}, &n1.head}, src2{{}, &n2.head};
    const SoundSource *records[]{&src0, &src1, &src2};
    SoundDriver sound{{}, records, 3, 3};
    CHECK(findSource(&sound, "SeDan") == reinterpret_cast<intptr_t>(&src1));
    CHECK(findSource(&sound, "Other") == miss && findSource(&sound, "") == delegate);
    records[1] = &src2;
    CHECK(findSource(&sound, "sedan") == reinterpret_cast<intptr_t>(&src0));
    records[2] = nullptr;
    CHECK(findSource(&sound, "sedan") == delegate);
    {
        char path[] = "\x01\0\0\0Models\\car.i3d";
        char raw[0x1a0 + sizeof(char *)]{};
        auto *label = path + 4;
        memcpy(raw + 0x1a0, &label, sizeof label);
        CHECK(!modelPath(raw, "Models\\car.i3d", "Models\\bus.i3d"));
        CHECK(modelPath(raw, "Models\\car.i3d", "MODELS\\Car.i3d"));
        CHECK(!strcmp(label, "MODELS\\Car.i3d") && path[0] == 1);
        path[0] = 2;
        CHECK(!modelPath(raw, "MODELS\\Car.i3d", "Models\\car.i3d"));
        CHECK(!strcmp(label, "MODELS\\Car.i3d"));
    }
    {
        PreparationCursor warm;
        for (unsigned pos : {1u, 2u, 3u, 4u}) {
            CHECK(warm.retry(pos, 0));
            std::vector<unsigned> stack{4, 3, 2, 1, 0};
            warm.order(stack);
            CHECK(stack.back() == pos);
            std::sort(stack.begin(), stack.end());
            CHECK(stack == std::vector<unsigned>({0, 1, 2, 3, 4}));
        }
        CHECK(warm.retry(5, 1) && warm.retry(0, 2));
        CHECK(warm.retry(5, 2) && warm.retry(4, 0) && !warm.retry(5, 2));
        std::vector<unsigned> smaller{1, 0};
        warm.order(smaller);
        CHECK(smaller.back() == 0);
    }
    {
        char a[0x1a8]{}, b[0x1a8]{}, x[0x120]{}, y[0x120]{};
        const char *path = "car.i3d", *name = "door";
        const unsigned count = 1;
        void *leftChildren[]{x}, *rightChildren[]{y};
        auto **left = leftChildren, **right = rightChildren;
        for (auto *root : {a, b}) {
            memcpy(root + 0x1a0, &path, sizeof path);
            memcpy(root + 0x18c, &count, sizeof count);
        }
        memcpy(a + 0x180, &left, sizeof left);
        memcpy(b + 0x180, &right, sizeof right);
        memcpy(x + 0x110, &name, sizeof name);
        CHECK(!ModelTemplate::matches(a, b));
        memcpy(y + 0x110, &name, sizeof name);
        CHECK(ModelTemplate::matches(a, b));
        for (auto pos : {0x10, 0x60, 0xbb, 0xbc}) {
            y[pos] = 1;
            CHECK(!ModelTemplate::matches(a, b));
            y[pos] = 0;
        }
        rightChildren[0] = x;
        CHECK(!ModelTemplate::matches(a, b) && !ModelTemplate::paired(a, a));
        b[0x140] = 1;
        CHECK(!ModelTemplate::paired(a, b));
    }
    CHECK(blockBase("off0seg0") && blockBase("off651seg0") && !blockBase("offseg0"));
    CHECK(!blockBase("off12seg1") && !blockBase(nullptr) && !blockBase("off12seg0x"));
    const char inheritedName[] = "off11seg0.child";
    CHECK(inherited("off11seg0", inheritedName, inheritedName + 10));
    CHECK(!inherited("off12seg0", inheritedName, inheritedName + 10));
    CHECK(!inherited("off11seg0", inheritedName, inheritedName + 9));
    CHECK(search(&cache, "sed") == miss);
    CHECK(search(&cache, "sedan*") == hf1::loading::delegate);
    CHECK(search(&cache, "s?dan") == hf1::loading::delegate);
    CHECK(search(&cache, "\xf1") == hf1::loading::delegate);
    CHECK(search(&cache, "") == hf1::loading::delegate);
    cache.begin = items + 2;
    CHECK(search(&cache, "SeDan") == 0);
    cache.end = cache.begin;
    CHECK(search(&cache, "sedan") == miss);
    Texture glass{}, paint{}, dirty{};
    glass.name = paint.name = dirty.name = "window.bmp";
    glass.flags = dirty.flags = 4;
    glass.alpha = "glass+.bmp";
    dirty.alpha = "dirt+.bmp";
    const Texture *images[]{&glass, &paint, &dirty};
    Textures table{images, 3, 3};
    TextureIndex textures;
    CHECK(textures.find(&table, "Window.bmp", nullptr, 0) == reinterpret_cast<intptr_t>(&paint));
    CHECK(textures.find(&table, "window.bmp", "Glass+.BMP", 4) == reinterpret_cast<intptr_t>(&glass));
    CHECK(textures.find(&table, "window.bmp", "other.bmp", 4) == miss);
    dirty.alpha = glass.alpha;
    CHECK(textures.find(&table, "window.bmp", "GLASS+.bmp", 4) == reinterpret_cast<intptr_t>(&dirty));
    CHECK(textures.find(&table, "window.bmp", nullptr, 4) == hf1::loading::delegate);
    CHECK(textures.find(&table, "window.bmp", nullptr, 0x200000) == hf1::loading::delegate);
    textures.close(&dirty);
    dirty.name = "fresh.bmp";
    CHECK(textures.find(&table, "fresh.bmp", "GLASS+.bmp", 4) == reinterpret_cast<intptr_t>(&dirty));
    CHECK(textures.find(&table, "window.bmp", "GLASS+.bmp", 4) == reinterpret_cast<intptr_t>(&glass));
    images[0] = images[2];
    --table.count;
    CHECK(textures.find(&table, "window.bmp", "Glass+.BMP", 4) == miss);
    CHECK(textures.find(&table, "fresh.bmp", "Glass+.BMP", 4) == reinterpret_cast<intptr_t>(&dirty));
    struct Frame {
        const char *name;
        const char *original;
        unsigned type;
        Frame *child, *next;
    };
    struct Scene { Frame *primary, *background; };
    Layout l{0, offsetof(Frame, name), offsetof(Frame, type), offsetof(Frame, child), offsetof(Frame, next), false};
    Frame backdrop{"outside", "outside", 1}, sibling{"street", "street", 1};
    Frame leaf{"Street", nullptr, 1}, branch{"STREET", "STREET", 2, &leaf, &sibling};
    Frame root{"top", nullptr, 5, &branch};
    Scene scene{&root, &backdrop};
    auto native = +[](void *, const char *, unsigned) -> void * { return &other; };
    Batch visuals(l, &scene, 1, "cache", nullptr, Mode::Fast);
    CHECK(visuals.find(&scene, "street", 1, native) == &leaf);
    CHECK(!visuals.find(&scene, "outside", 1, native));
    CHECK(!visuals.find(&scene, "top", 1, native));
    CHECK(visuals.find(&first, "street", 1, native) == &other);
    CHECK(visuals.find(&scene, "street", 0xffff, native) == &other);
    CHECK(visuals.find(&scene, "\x90", 1, native) == &other);
    Batch both(l, &scene, 0x4ffff, "collision", nullptr, Mode::Fast);
    CHECK(both.find(&scene, "street", 0x4ffff, native) == &branch);
    CHECK(both.find(&scene, "outside", 0x4ffff, native) == &backdrop);
    CHECK(!both.find(&scene, "missing", 0x4ffff, native));
    l.requireOriginal = true;
    Batch early(l, &scene, 1, "cache", nullptr, Mode::Fast);
    CHECK(early.find(&scene, "street", 1, native) == &sibling);
    Batch verify(l, &scene, 1, "cache", [](const char *, unsigned calls, unsigned indexed, unsigned,
        unsigned, unsigned checked, unsigned mismatches, double, double) {
        CHECK(calls == 2 && indexed == 1 && checked == 1 && mismatches == 1);
    }, Mode::Verify);
    CHECK(verify.find(&scene, "street", 1, native) == &other);
    CHECK(verify.find(&scene, "street", 1, native) == &other);
    Batch script(l, nullptr, 0xffff, "script", nullptr, Mode::Fast);
    CHECK(script.find(&scene, "street", 0xffff, native) == &other);
    CHECK(script.find(&scene, "street", 0xffff, native) == &other);
    CHECK(script.find(&scene, "street", 0xffff, native) == &branch);
    CHECK(script.find(&scene, "outside", 0xffff, native) == nullptr);
    struct FrameData {
        char pad[0x110];
        const char *name;
        char reserved[0x18];
        unsigned kind;
        char pad2[0xc];
        FrameData *parent, *child, *prev, *next;
    } f0{}, f1{}, f2{};
    static_assert(offsetof(FrameData, kind) == 0x130 && offsetof(FrameData, parent) == 0x140 &&
                  offsetof(FrameData, next) == 0x158);
    struct Tree { char pad[0x278]; FrameData *root, *background; } tree{};
    tree.root = &f0;
    f0.child = &f1;
    f1.parent = &f0;
    f1.name = "cap";
    f2.name = "CAP";
    f1.kind = 1;
    f2.kind = 9;
    SceneNames names;
    Model modelList[]{{"taxi.4ds", {}}, {"car.4ds", {}}, {"TAXI.4ds", {}}};
    Models models{{}, modelList, modelList + 3};
    ModelIndex slots;
    CHECK(slots.find(&models, "Taxi.4DS") == 2 && slots.find(&models, "CAR.4ds") == 1);
    CHECK(slots.find(&models, "") == -1 && slots.find(&models, "bus.4ds") == -1);
    models.last = modelList + 1;
    CHECK(slots.find(&models, "taxi.4ds") == 0);
    models.last = modelList + 3;
    CHECK(slots.find(&models, "Taxi.4DS") == 2);
    Children children;
    f2.prev = &f1;
    children.slot(&f0) = {&f0, &f2, 1, children.epoch};
    CHECK(children.prior(&f0, 0) == &f1 && !children.prior(&f0, 1));
    children.invalidate();
    CHECK(!children.prior(&f0, 0));
    f2.prev = nullptr;
    auto query = [&](unsigned filter = 0xffff) { return names.find(&tree, "Cap", filter, native, Mode::Fast); };
    CHECK(query() == &other && query() == &other && query() == &f1);
    names.before(&f2, true);
    f0.child = &f2;
    f2.parent = &f0;
    f2.next = &f1;
    CHECK(query() == &other);
    names.after(&f2, true);
    CHECK(query() == &other); // duplicate, let the engine select by order
    CHECK(query(1) == &f1 && query(128) == &f2 && query(129) == &other);
    CHECK(!query(0x2ffff) && !query(0x100));
    CHECK(names.find(&tree, "CAP", 0x20080, native, Mode::Fast) == &f2);
    names.before(&f2, false);
    f2.name = "jacket";
    names.after(&f2, false);
    CHECK(query() == &f1);
    names.before(&f1, true);
    f2.next = nullptr;
    f1.parent = nullptr;
    names.after(&f1, true);
    CHECK(!query());
    tree.background = &f1;
    CHECK(query() == &other && query() == &other && !query());
    CHECK(query(0x4ffff) == &f1);
    CHECK(!query(1) && query(0x40001) == &f1 && query(0x1ffff) == &other);
    CHECK(query(0x8ffff) == &other && query(0) == &other);
    names.before(&f1, true);
    f1.child = &f2;
    f0.child = nullptr;
    f2.parent = &f1;
    names.after(&f1, true);
    names.invalidate();
    tree.root = &f1;
    tree.background = nullptr;
    CHECK(query() == &other && query() == &other && query() == &f1);
    CHECK(names.find(&tree, "jacket", 0xffff, native, Mode::Fast) == &f2);
    names.retiring(&f2);
    f1.child = nullptr;
    CHECK(!names.find(&tree, "jacket", 0xffff, native, Mode::Fast));
    names.retiring(&f1);
    CHECK(query() == &other);
    names.reset();
    CHECK(query() == &other && query() == &other && query() == &f1);
    names.before(&f1, false);
    names.reset();
    CHECK(query() == &other);
    names.after(&f1, false);
    CHECK(query() == &other && query() == &other && query() == &f1);
    Progress p;
    using namespace std::chrono;
    auto t = Progress::Clock::now();
    CHECK(p.paint(&first, true, t));
    CHECK(!p.paint(&first, false, t + milliseconds(10)));
    CHECK(p.paint(&first, false, t + milliseconds(50)));
    CHECK(p.paint(&other, false, t + milliseconds(51)));
    CHECK(p.paint(&other, true, t + milliseconds(52)));
}
// Hidden windows exercise the real subclass chain without ever taking
// focus or changing the desktop's cursor confinement.
void backgroundCursor() {
    hf1::WindowCursor cursor;
    hf1::WindowClose close;
    static bool busy;
    auto blocked = []() noexcept { return busy; };
    RECT before{}, after{};
    CHECK(GetClipCursor(&before));
    HWND wnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 320, 240,
                              nullptr, nullptr, nullptr, nullptr);
    CHECK(wnd);
    HWND child = CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 80, 60,
                                wnd, nullptr, nullptr, nullptr);
    CHECK(child && !cursor.attach(child) && !close.attach(child, blocked));
    CHECK(!close.attach(wnd, nullptr) && close.attach(wnd, blocked));
    busy = true;
    SendMessageW(wnd, WM_CLOSE, 17, 24);
    SendMessageW(wnd, WM_CLOSE, 2, 7);
    CHECK(IsWindow(wnd) && close.waiting() && !close.resume());
    CHECK(close.attach(wnd, blocked) && close.waiting());
    busy = false;
    CHECK(close.resume() && !close.waiting() && !close.resume());
    MSG msg{};
    CHECK(PeekMessageW(&msg, wnd, WM_CLOSE, WM_CLOSE, PM_REMOVE) && msg.wParam == 17 && msg.lParam == 24);
    MSG spare{};
    CHECK(!PeekMessageW(&spare, wnd, WM_CLOSE, WM_CLOSE, PM_NOREMOVE));
    busy = true;
    DispatchMessageW(&msg);
    CHECK(IsWindow(wnd) && close.waiting());
    CHECK(cursor.attach(wnd) && cursor.attach(wnd));
    SendMessageW(wnd, WM_ENTERSIZEMOVE, 0, 0);
    SendMessageW(wnd, WM_EXITSIZEMOVE, 0, 0);
    cursor.refresh();
    cursor.detach();
    CHECK(cursor.attach(wnd));
    CHECK(DestroyWindow(wnd));
    cursor.refresh();
    CHECK(!cursor.attach(wnd) && !close.waiting() && !close.resume());
    busy = false;
    HWND idle = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 100, 100,
                               nullptr, nullptr, nullptr, nullptr);
    CHECK(idle && close.attach(idle, blocked));
    SendMessageW(idle, WM_CLOSE, 0, 0);
    CHECK(!IsWindow(idle) && !close.waiting());
    CHECK(GetClipCursor(&after) && EqualRect(&before, &after));
}
} // namespace

static void pcmSources() {
    using hf1::loading::Wave;
    unsigned char wav[58]{};
    auto word = [&](size_t at, uint32_t v) { memcpy(wav + at, &v, 4); };
    memcpy(wav, "RIFF", 4);
    word(4, 50);
    memcpy(wav + 8, "WAVEfmt ", 8);
    word(16, 16);
    word(20, 0x10001);
    word(24, 22050);
    word(28, 44100);
    word(32, 0x100002);
    memcpy(wav + 36, "JUNK", 4);
    word(40, 1);
    memcpy(wav + 46, "data", 4);
    word(50, 4);
    auto parsed = Wave::parse(wav, sizeof wav);
    CHECK(parsed.pcm == wav + 54 && parsed.length == 4 && parsed.format.nSamplesPerSec == 22050);
    for (unsigned i = 0; i < sizeof wav; ++i) CHECK(!Wave::parse(wav, i).pcm);
    for (unsigned i : {0, 4, 8, 12, 16, 20, 22, 24, 28, 32, 34, 40, 46, 50}) {
        wav[i] ^= 0x80;
        CHECK(!Wave::parse(wav, sizeof wav).pcm);
        wav[i] ^= 0x80;
    }
    word(40, 0xffffffffu);
    CHECK(!Wave::parse(wav, sizeof wav).pcm);
}

void checkFaceVisits() {
    using F = hf1::loading::FaceVisits;
    F::Face faces[517]{}, sphere{0x80};
    F::Face *items[516]{};
    for (unsigned i = 0; i < 516; ++i) items[i] = &faces[515 - i];
    faces[19].flags = 0x20;
    faces[214].flags = 0xff000003u;
    F::Face *more[]{&sphere, &faces[1], &faces[19], &faces[214]};
    F::Cell a{516, items}, b{4, more}, empty{};
    F::Cell *cells[]{&b, &a, &empty, &a};
    F::Level level{};
    level.cells = cells;
    level.width = level.height = 2;
    level.faces = faces;
    level.count = 517;
    F work;
    CHECK(work.collect(&level) && work.references == 1035);
    work.check(&level, [](void *p) {
        auto &l = *static_cast<F::Level *>(p);
        for (int i = 0; i < l.width * l.height; ++i)
            for (unsigned j = 0; j < l.cells[i]->count; ++j) {
                auto &flags = l.cells[i]->members[j]->flags;
                if (!(flags & 0xa0)) flags = (flags & ~255u) | 7;
            }
    });
    CHECK(work.checked == 517 && work.unique == 516 && !work.mismatches);
    CHECK(faces[214].flags == 0xff000007 && faces[516].flags == 0 && faces[19].flags == 0x20);
    CHECK(sphere.flags == 0x80 && faces[515].flags == 7 && faces[0].flags == 7);
    sphere.flags = 0;
    CHECK(!F{}.collect(&level));
    more[0] = reinterpret_cast<F::Face *>(reinterpret_cast<char *>(faces) + 1);
    CHECK(!F{}.collect(&level));
    CHECK(!F{}.collect(nullptr));
}

void checkFrameWalk() {
    using W = hf1::loading::FrameWalk;
    struct Frame {
        char pad[0x118]{};
        const char *name = nullptr;
        char space[16]{};
        unsigned type = 0;
        char rest[20]{};
        Frame *child = nullptr, *unused = nullptr, *next = nullptr;
    };
    static_assert(offsetof(Frame, type) == 0x130 && offsetof(Frame, child) == 0x148 && offsetof(Frame, next) == 0x158);
    struct Seen {
        std::vector<void *> rows;
        void *skip = nullptr, *stop = nullptr, *retire = nullptr, *removed = nullptr;
        int fallback = 0;
        static int visit(void *p, void *ctx) {
            auto &s = *static_cast<Seen *>(ctx);
            s.rows.push_back(p);
            if (s.retire == p) s.removed = p;
            return s.skip == p ? 1 : s.stop == p ? 2 : 0;
        }
        static int native(void *p, W::Callback cb, void *ctx, unsigned, const char *) {
            ++static_cast<Seen *>(ctx)->fallback;
            return cb(p, ctx) == 2 ? W::cancelled : 0;
        }
    } s;
    Frame parent, a, b, c;
    auto visit = [&](unsigned mask = 0xffff, const char *q = nullptr) {
        s.rows.clear();
        return W::run(&parent, Seen::visit, &s, mask, q, &s.removed, Seen::native);
    };
    s.removed = &a;
    CHECK(!visit() && s.removed == &a);
    parent.child = &a;
    a.child = &b;
    a.next = &c;
    a.name = "Door";
    a.type = 9;
    b.name = "door1";
    b.type = 8;
    c.type = 12;
    CHECK(!visit() && !s.removed && s.rows.size() == 3 && s.rows[0] == &a && s.rows[1] == &b && s.rows[2] == &c);
    CHECK(!visit(0x100) && s.rows.size() == 1 && s.rows.back() == &b);
    CHECK(!visit(0x80) && s.rows.size() == 1 && s.rows.back() == &a);
    CHECK(!visit(0xffff, "DOOR") && s.rows.size() == 1 && s.rows.back() == &a);
    CHECK(!visit(0x2ffff, "DOOR") && s.rows.empty());
    CHECK(!visit(0x1ffff, "doo*r") && s.rows.size() == 2);
    CHECK(!visit(0x3ffff, "door?") && s.rows.size() == 1 && s.rows.back() == &b);
    CHECK(!visit(0x1ffff, "door?") && s.rows.size() == 2);
    s.skip = &a;
    CHECK(!visit() && s.rows.size() == 2 && s.rows.back() == &c);
    s.skip = nullptr;
    s.retire = &a;
    CHECK(!visit() && s.rows.size() == 2 && s.removed == &a);
    s.retire = nullptr;
    s.stop = &b;
    CHECK(visit() == W::cancelled && s.rows.size() == 2);
    s.stop = nullptr;
    std::vector<Frame> tree(130);
    parent.child = &tree.front();
    for (unsigned i = 0; i < 65; ++i) {
        tree[i].next = &tree[65 + i];
        if (i < 64) tree[i].child = &tree[i + 1];
    }
    CHECK(!visit() && s.rows.size() == 130 && s.fallback == 1 && s.rows.back() == &tree[65]);
}

void checkSceneCursor() {
    hf1::loading::SceneCursor c;
    unsigned char data[] = {0x53, 0x4c, 10, 0, 0, 0, 1, 2, 3, 4};
    CHECK(!c.bind(2, nullptr, 10) && !c.bind(2, data, 5) && !c.bind(2, data, 9));
    CHECK(!c.bind(2, data + 1, 9) && !c.bind(UINT32_MAX, data, 10));
    CHECK(c.bind(0, data, 10) && c.owns(0) && !c.owns(1) && !c.bind(2, data, 10));
    CHECK(c.take(6) == data && c.seek(0, FILE_CURRENT) && c.position == 6);
    CHECK(!c.take(5) && !c.take(0) && !c.take(UINT32_MAX) && c.position == 6);
    CHECK(!c.seek(1, FILE_CURRENT) && !c.seek(0, FILE_END) && !c.seek(-1, FILE_BEGIN));
    CHECK(!c.seek(11, FILE_BEGIN) && c.take(4) == data + 6 && !c.take(1));
    CHECK(c.seek(0, FILE_BEGIN) && c.seek(10, FILE_BEGIN) && c.position == 10);
    c = {};
    CHECK(!c.owns(0) && !c.owns(UINT32_MAX) && !c.take(1) && !c.seek(0, FILE_CURRENT));
    unsigned char file[18] = {'4', 'D', 'S', 0, 29};
    CHECK(!c.bindModel(2, file, 17) && c.bindModel(2, file, 18));
    CHECK(c.owns(2) && !c.owns(1) && !c.bindModel(3, file, 18));
    CHECK(c.take(4) == file && c.take(2) == file + 4 && c.position == 6);
    c = {};
    file[4] = 27;
    CHECK(!c.bindModel(2, file, 18));
}

void checkLockedCountdown() {
    using hf1::loading::LockedCountdown;
    LockedCountdown p;
    CHECK(!p.consume(10, true));
    for (unsigned i = 1; i <= 10; ++i) {
        const int left = 10 - static_cast<int>(i);
        p.completed(left, i);
        CHECK(p.consume(left, true) && p.calls == i);
        CHECK(!p.consume(left, true));
    }
    p.completed(4, 11);
    CHECK(!p.consume(4, true) && p.ended);
    p = {};
    p.completed(4, 1);
    CHECK(p.consume(4, true));
    p.completed(3, 2);
    CHECK(!p.consume(3, false) && p.ended);
    p.completed(2, 3);
    CHECK(!p.consume(2, true) && p.calls == 1);
    p = {};
    p.completed(9, 1);
    CHECK(!p.consume(8, true) && p.ended);
    p = {};
    p.completed(8, 2);
    CHECK(!p.consume(8, true));
    p = {};
    p.completed(4, 1);
    CHECK(p.consume(4, true));
    p.completed(4, 2);
    CHECK(!p.consume(4, true));
    p = {};
    p.completed(10, 1);
    CHECK(!p.consume(10, true));

    using namespace std::chrono_literals;
    p = {};
    CHECK(!p.canCombine(10, 1, 0ms));
    p.completed(9, 1);
    CHECK(!p.canCombine(9, 2, 1ms));
    CHECK(p.consume(9, true));
    CHECK(!p.canCombine(9, 2, 16ms) && !p.canCombine(8, 2, 4ms));
    CHECK(!p.canCombine(9, 3, 5ms) && !p.canCombine(9, 2, -1ms));
    CHECK(p.canCombine(9, 2, 9ms));
    p.completed(8, 2, false);
    CHECK(p.consume(8, true) && p.canCombine(8, 3, 15ms));
    p.completed(7, 3, false);
    CHECK(p.consume(7, true) && !p.canCombine(7, 4, 10ms));
    CHECK(p.consecutive == 2 && p.coalesced == 2);
    p.completed(6, 4);
    CHECK(p.consume(6, true) && p.canCombine(6, 5, 5ms));
    CHECK(!p.consecutive && p.coalesced == 2);
    p.completed(5, 5);
    CHECK(!p.consume(5, false) && !p.canCombine(5, 6, 2ms));
}

void checkBlockStream() {
    using hf1::loading::BlockStream;
    BlockStream b;
    const auto now = BlockStream::Clock::now();
    auto nearby = [](float radius) { return radius >= 10; };
    auto next = [](float radius) { return radius >= 45; };
    auto distant = [](float radius) { return radius >= 510; };
    b.begin(false, now);
    CHECK(b.allow(200, false, now, nearby));
    CHECK(!b.allow(200, false, now, next));
    CHECK(!b.end(false) && b.running && b.initial == 1 && !b.inScan);
    b.begin(false, now);
    CHECK(!b.end(false)); // native scan timer has not fired
    b.begin(true, now);
    CHECK(b.allow(200, true, now + b.slice, next)); // at least one even on a slow frame
    CHECK(!b.allow(200, true, now + b.slice, nearby));
    CHECK(!b.end(true));
    for (unsigned i = 0; i < 16 && b.running; ++i) {
        b.begin(true, now);
        b.allow(550, true, now, distant);
        b.end(true);
    }
    CHECK(!b.running && b.accepted == 2);
    b = {};
    b.begin(false, now);
    CHECK(!b.allow(200, false, now, next) && !b.end(false));
    b.begin(true, now);
    CHECK(b.end(true) && !b.accepted); // camera moved to an empty region
}

void checkCommandNames() {
    hf1::loading::CommandNames names;
    int calls = 0, len = 0;
    auto decode = [&] { ++calls; len = 5; return 42; };
    CHECK(names.lookup(false, "wait 200", &len, false, decode) == 42 && calls == 1 && len == 5);
    len = -1;
    CHECK(names.lookup(false, "wait 100", &len, false, decode) == 42 && calls == 1 && len == 5);
    CHECK(names.lookup(true, "wait 100", &len, false, decode) == 42 && calls == 2);
    auto shortName = [&] { ++calls; len = 4; return 42; };
    CHECK(names.lookup(false, "wait", &len, false, shortName) == 42 && len == 4 && calls == 3);
    CHECK(names.lookup(false, "wait", &len, true, shortName) == 42 && calls == 4 && names.checked == 1);
    CHECK(names.lookup(false, "wait", &len, true, decode) == 42 && len == 5 && names.wrong == 1);
    CHECK(names.lookup(false, "wait", &len, false, shortName) == 42 && len == 4 && calls == 6);
}

void checkStock() {
    using namespace hf1::loading;
    Stock bins;
    bins.release = std::free;
    bins.prepare(std::malloc, std::chrono::microseconds(0));
    CHECK(!bins.ready() && bins.stocked == 128);
    CHECK(!bins.take(0) && !bins.take(2) && !bins.take(65535));
    void *item = bins.take(1);
    CHECK(item && bins.stocked == 127);
    bins.reset();
    CHECK(!bins.take(1) && !bins.stocked);
    std::free(item);
    bins.release = std::free;
    bins.prepare([](size_t) -> void * { return nullptr; }, std::chrono::microseconds(100));
    CHECK(bins.stopped && !bins.stocked);
}

void checkBinNames() {
    {
        hf1::loading::Catalog catalog;
        const unsigned char keys[] = "Clank.wav Clank.wav\\car\\clank.WAV city.wav";
        catalog.effectsIn(keys, sizeof keys, 0, 3);
        CHECK(catalog.effects.size() == 2 && catalog.effects.at("CLANK.WAV") == 3);
        catalog.effectsIn(keys, sizeof keys, 1, 32);
        CHECK(catalog.effects.at("CLANK.WAV") == 38 && catalog.effects.at("CITY.WAV") == 36);
    }
    using hf1::loading::BinNames;
    std::unique_ptr<BinNames> s(new BinNames);
    auto blank = s->slot(&s, nullptr);
    CHECK(blank.node && blank.inserted && !blank.node->frame);
    CHECK(s->slot(&s, BinNames::text(nullptr)).node == blank.node);
    CHECK(!s->slot(s.get(), "another map").node);
    char name[] = "xyz";
    auto a = s->slot(&s, name);
    auto b = s->slot(&s, "Xyz");
    CHECK(a.inserted && b.inserted && a.node != b.node);
    BinNames::Node native{};
    s->compare(a, &native, &a.inserted);
    native.frame = s.get();
    name[0] = 'Z';
    auto again = s->slot(&s, "xyz");
    s->compare(again, &native, &again.inserted);
    CHECK(s->checked == 2 && !s->wrong && !again.inserted && again.node->frame == s.get());
    CHECK(!b.node->frame && s->slot(&s, name).inserted);
    s->compare(again, &native, &a.inserted);
    CHECK(s->wrong == 1);
    for (unsigned i = s->used; i < BinNames::capacity; ++i)
        CHECK(s->slot(&s, std::to_string(i).c_str()).inserted);
    CHECK(!s->slot(&s, "extra").node && s->sealed && s->slot(&s, "xyz").node == a.node);
    s.reset(new BinNames);
    s->bytes = sizeof s->names - 1;
    CHECK(s->slot(&s, "").inserted && !s->slot(&s, "too big").node && s->sealed);
}

void checkSectorSounds() {
    using hf1::loading::sectorSlot;
    void *sounds[131]{};
    CHECK(!sectorSlot(nullptr, 0, nullptr));
    auto *items = sounds + 1;
    void *a = reinterpret_cast<void *>(uintptr_t{0x00001000abcd0000});
    void *b = reinterpret_cast<void *>(uintptr_t{0x00002000abcd0000});
    for (unsigned n = 1; n <= 129; ++n) {
        std::fill_n(items, n, b);
        items[n] = a;
        CHECK(!sectorSlot(items, n, a) && sectorSlot(items, n, b) == items);
        for (auto i = n; i--;) {
            items[i] = a;
            CHECK(sectorSlot(items, n, a) == items + i);
        }
        items[n - 1] = nullptr;
        CHECK(sectorSlot(items, n, nullptr) == items + n - 1);
    }
}

void checkSkids() {
    using namespace hf1::loading;
    SkidPair data[50]{};
    SkidRing ring{data, data, data + 50};
    CHECK(!ring.needs(0, 50));
    ring.end += 2;
    CHECK(!ring.needs(2, 50) && !ring.needs(0, 257) && !ring.needs(0, 2));
    for (unsigned i = 0; i < 48; ++i) {
        CHECK(ring.needs(i, 50));
        ring.append(SkidPair{&ring}, nullptr);
        CHECK(ring.count() == i + 3 && !ring.needs(i, 50));
    }
    CHECK(!ring.needs(49, 50) && data[49].first == &ring && !data[49].joined);
    ring.limit = data + 2;
    CHECK(!ring.needs(0, 50));
}

void checkBufferChoice() {
    using namespace hf1::loading;
    VertexBuffer a{}, b{}, c{};
    a.fvf = b.fvf = c.fvf = 7;
    a.available = 12;
    b.available = 10;
    c.available = 15;
    b.usage = 1;
    VertexNode end{}, left{}, root{}, right{};
    end = {&left, &root, &right, 1, 1};
    left = {&end, &root, &end, 0, 0, {}, &a};
    root = {&left, &end, &right, 1, 0, {}, &b};
    right = {&end, &root, &end, 0, 0, {}, &c};
    VertexManager m{{}, &end, 3};
    VertexIndex index;
    CHECK(index.first(&m, 7, 0, 11, 0, false) == &left);
    CHECK(index.first(&m, 7, 1, 10, 0, false) == &root);
    CHECK(index.first(&m, 8, 0, 1, 0, false) == &end);
    a.available = 1;
    CHECK(index.first(&m, 7, 0, 12, 0, false) == &right);
    CHECK(!index.first(&m, 7, 0, 12, 0, true) && index.checked == 1 && !index.wrong);
    a.available = 27;
    CHECK(index.first(&m, 7, 0, 12, 0, false) == &left && index.rebuilds == 1);
    FreeBlock f0{nullptr, 2, 8}, f1{nullptr, 19, 9}, f2{nullptr, 65, 10};
    FreeNode fence{}, low{}, mid{}, high{};
    fence = {&low, &mid, &high, 1, 1};
    low = {&fence, &mid, &fence, 0, 0, {}, &f0};
    mid = {&low, &fence, &high, 1, 0, {}, &f1};
    high = {&fence, &mid, &fence, 0, 0, {}, &f2};
    a.free = &fence;
    CHECK(index.first(&m, 7, 0, 12, 0, false) == &right);
    CHECK(!index.first(&m, 7, 0, 12, 0, true) && index.checked == 2 && !index.wrong);
    CHECK(index.first(&m, 7, 0, 10, 0, false) == &left);
    CHECK(index.first(&m, 7, 0, 17, 0, false) == &end);
    left.buffer = &b;
    CHECK(index.first(&m, 7, 0, 12, 1, false) == &right && index.rebuilds == 2);
    m.size = 4;
    CHECK(!index.first(&m, 7, 0, 12, 1, false));
    IndexBuffer ib{};
    ib.available = 27;
    ib.usage = 4;
    ib.free = &fence;
    IndexNode nil{}, only{};
    nil = {&only, &only, &only, 1, 1};
    only = {&nil, &nil, &nil, 1, 0, {}, &ib};
    IndexManager im{{}, &nil, 1};
    IndexSearch faces;
    CHECK(faces.first(&im, 0, 4, 9, 0, false) == &only);
    CHECK(faces.first(&im, 0, 4, 12, 0, false) == &nil);
    CHECK(faces.first(&im, 0, 5, 9, 0, false) == &nil);
    CHECK(!faces.first(&im, 0, 4, 9, 0, true) && faces.checked == 1 && !faces.wrong);
    ib.available = 1;
    CHECK(faces.first(&im, 0, 4, 9, 1, false) == &nil && faces.rebuilds == 2);
}

void checkLighting() {
    using namespace hf1::loading;
    auto storage = std::make_shared<std::array<unsigned char, 20>>();
    auto &data = *storage;
    data.fill(0);
    data[0] = data[3] = data[15] = 1;
    data[1] = 0x21;
    LightData source{{storage, data.data()}, 20};
    LightData early;
    CHECK(!early.snapshot(nullptr, 20) && !early.snapshot(data.data(), 16));
    CHECK(early.snapshot(data.data(), 20) && early.bytes.get() != data.data());
    CHECK(early.size == 20 && !memcmp(data.data(), early.bytes.get(), 20));
    int a, b;
    LightQueue queue;
    CHECK(queue.add(&a, &b, source) && !queue.add(&a, &b, source));
    auto job = queue.take(&a);
    CHECK(job.mesh == &b && !queue.take(&a).mesh);
    LightReader reader{job.source};
    unsigned char out[20]{};
    CHECK(reader.read(out, 1) == 1 && reader.read(out + 1, 19) == 19);
    CHECK(!reader.failed && !memcmp(out, data.data(), 20));
    CHECK(reader.read(out, 1) == 0 && reader.failed && reader.cursor == 20);
    CHECK(queue.add(&b, &a, source));
    queue.retire(&b);
    CHECK(queue.pending.empty() && queue.discarded == 1);
    for (auto i : {0, 1, 3, 15}) {
        auto was = data[i];
        data[i] = 0xff;
        CHECK(!queue.add(&a, &b, source));
        CHECK(!early.snapshot(data.data(), 20) && early.singleLevel());
        data[i] = was;
    }
}

static void checkLoadingService() {
    host::loading::Service service;
    service.supported = MML_LOAD_BLOCKS | MML_LOAD_PRESENT | MML_LOAD_LIGHTMAPS | MML_LOAD_HIDE_PROGRESS;
    service.snapshot = [](MmlLoadingState &s) { s.ram_bytes = 5ull << 30; };
    int clients[2]{};
    auto *a = reinterpret_cast<MmlMod *>(&clients[0]);
    auto *b = reinterpret_cast<MmlMod *>(&clients[1]);
    auto p = host::loading::defaults;
    p.mask = MML_LOAD_BLOCKS;
    p.near_m = 32.f;
    p.block_us = 550;
    CHECK(service.replace(a, &p));
    p.mask = p.disabled = MML_LOAD_PRESENT;
    CHECK(service.replace(b, &p));
    p.mask |= MML_LOAD_BLOCKS;
    CHECK(!service.replace(b, &p));
    CHECK(service.owned(a) == MML_LOAD_BLOCKS && service.owned(b) == MML_LOAD_PRESENT);
    CHECK(service.policy.near_m == 32.f && service.policy.block_us == 550);
    p.mask = MML_LOAD_LIGHTMAPS;
    CHECK(!service.replace(a, &p));
    p.disabled = 0;
    p.light_us = 9000;
    CHECK(!service.replace(a, &p));
    p.light_us = 500;
    p.near_m = std::numeric_limits<float>::quiet_NaN();
    CHECK(!service.replace(a, &p));
    p.near_m = 0;
    --p.size;
    CHECK(!service.replace(a, &p));
    ++p.size;
    CHECK(service.replace(a, &p) && service.policy.near_m == 24.f && service.policy.block_us == 2200);
    MmlLoadingState s{};
    CHECK(!service.state(a, &s));
    s.size = sizeof s;
    CHECK(service.state(a, &s) && s.ram_bytes == 5ull << 30 && s.owned == MML_LOAD_LIGHTMAPS);
    CHECK(s.claimed == (MML_LOAD_PRESENT | MML_LOAD_LIGHTMAPS));
    service.release(a);
    CHECK(service.policy.light_us == 1250 && service.policy.disabled == MML_LOAD_PRESENT);
    p = host::loading::defaults;
    p.mask = p.disabled = MML_LOAD_HIDE_PROGRESS;
    CHECK(service.replace(a, &p) && service.owned(a) == MML_LOAD_HIDE_PROGRESS);
    CHECK(!service.replace(b, &p) && service.owned(b) == MML_LOAD_PRESENT);
    CHECK(service.policy.disabled == (MML_LOAD_PRESENT | MML_LOAD_HIDE_PROGRESS));
    service.release(a);
    CHECK(service.policy.disabled == MML_LOAD_PRESENT && !service.owned(a));
    service.release(b);
    CHECK(!service.policy.mask && !service.policy.disabled);
    p.mask = MML_LOAD_MODELS;
    CHECK(!service.replace(a, &p));
}

static void checkPacingService() {
    namespace p = hf1::pacing;
    auto &service = host::pacing::service;
    static int graph, client, otherClient, submitted;
    static auto *a = reinterpret_cast<MmlMod *>(&client);
    auto *b = reinterpret_cast<MmlMod *>(&otherClient);
    static unsigned seenMin, seenMax;
    auto timer = +[](void *g, unsigned lo, unsigned hi) -> unsigned {
        CHECK(g == &graph);
        seenMin = lo;
        seenMax = hi;
        return lo;
    };
    auto submit = +[](void *g) {
        CHECK(g == &graph);
        ++submitted;
        host::pacing::service.release(a);
    };
    unsigned char capture = 0;
    hf1::PacingSites sites{};
    p::start(sites);
    MmlPacingPolicy q{sizeof q, MML_PACE_GAME, 0, 0};
    CHECK(!service.replace(a, &q));
    sites.timer = sites.present = &graph;
    sites.gameClock = sites.gameDisplay = &graph;
    sites.raceClock = sites.raceDisplay = &graph;
    sites.menuClock = sites.menuDisplay = &graph;
    sites.creditsClock = sites.creditsDisplay = &graph;
    sites.capture = &capture;
    CHECK(sites.complete());
    p::start(sites);
    CHECK(p::step(MML_PACE_GAME, &graph, 83, timer, true, true) == 1 && seenMin == 1 && seenMax == 83);
    CHECK(service.replace(a, &q) && !service.replace(b, &q));
    CHECK(p::step(MML_PACE_MENU, &graph, 249, timer, true) == 16 && seenMax == 249);
    CHECK(p::step(MML_PACE_GAME, &graph, 83, timer, true, true) == 1 && seenMin == 0 && seenMax == 83);
    CHECK(p::seconds(1) > 0 && p::seconds(0) == 0);
    CHECK(!p::present(0, &graph, submit));
    CHECK(p::present(MML_PACE_GAME, &graph, submit));
    CHECK(submitted == 1 && !service.owner && service.sample.frames == 1);
    CHECK(p::step(MML_PACE_GAME, &graph, 83, timer, true) == 16);
    CHECK(service.replace(b, &q));
    CHECK(p::step(MML_PACE_GAME, &graph, 83, timer, false) == 16);
    CHECK(p::step(MML_PACE_GAME, &graph, 83, timer, true) == 1 && seenMin == 0);
    q.loops = MML_PACE_MENU;
    CHECK(service.replace(b, &q));
    CHECK(p::credits(&graph, timer) == 1 && seenMin == 0 && seenMax == 200);
    CHECK(p::step(MML_PACE_GAME, &graph, 83, timer, true, true) == 1 && seenMin == 1);
    p::stop();
    CHECK(!service.sample.supported && !service.owner);
}

int main() {
    checkPacingService();
    checkLoadingService();
    checkFrameWalk();
    checkFaceVisits();
    checkSceneCursor();
    checkLockedCountdown();
    checkBlockStream();
    checkBinNames();
    checkSectorSounds();
    checkSkids();
    checkStock();
    checkCommandNames();
    checkBufferChoice();
    checkLighting();
    pcmSources();
    backgroundCursor();
    archiveRanges();
    preparedMusic();
    preparedCatalog();
    looseMaps();
    loadReaders();
    checkGameRecords();
    for (unsigned stride : {hf1::item32, hf1::item64}) {
        unsigned char player[850]{};
        constexpr unsigned fields = 13 + 0x17e;
        const unsigned end = fields + 16 + 6 + 4 + 12 * stride;
        const size_t size = end + 0x22;
        player[0] = 3;
        player[13] = 6;
        player[fields] = 6;
        std::memcpy(player + fields + 8, "cab12", 6);
        player[end] = 1;
        CHECK(hf1::playerItemSize(player, size) == stride);
        CHECK(!hf1::playerItemSize(player, size - 1));
        player[fields + 3] = 0xff;
        CHECK(!hf1::playerItemSize(player, size));
    }
    unsigned char in[hf1::bag32], wide[hf1::bag64];
    for (unsigned i = 0; i < sizeof in; ++i) in[i] = static_cast<unsigned char>(i + 1);
    hf1::widenInventory(wide, in);
    CHECK(!std::memcmp(in, wide, 4));
    for (unsigned i = 0; i < 12; ++i) {
        CHECK(!std::memcmp(in + 4 + i * 16, wide + 4 + i * 24, 12));
        for (unsigned j = 12; j < 24; ++j) CHECK(wide[4 + i * 24 + j] == 0);
    }
    auto read = [](uint32_t file, void *out, uint32_t size) -> uint32_t {
        CHECK(size == 56);
        for (unsigned i = 0; i < size; ++i) static_cast<unsigned char *>(out)[i] = static_cast<unsigned char>(i + 1);
        return file;
    };
    for (bool actor : {false, true}) {
        unsigned char record[65];
        std::memset(record, 0xff, sizeof record);
        CHECK(hf1::readSegmentSpecial(read, 56, record, actor) == 64);
        for (unsigned i = 0; i < 64; ++i) {
            const unsigned expected = i < (actor ? 44u : 48u) ? i + 1 : (actor && i >= 56 ? i - 7 : 0u);
            CHECK(record[i] == expected);
        }
        CHECK(hf1::readSegmentSpecial(read, 32, record, actor) == 32);
        for (unsigned i = 0; i < 64; ++i) CHECK(record[i] == 0);
        CHECK(record[64] == 0xff);
    }
    hf1::Sites sites{reinterpret_cast<void *>(openImpl), reinterpret_cast<void *>(closeImpl),
                     reinterpret_cast<void *>(tickImpl), reinterpret_cast<void *>(menuImpl),
                     &active, offsetof(Mission, opened), offsetof(Mission, name),
                     reinterpret_cast<void *>(drawImpl), &first, reinterpret_cast<void *>(renderImpl),
                     reinterpret_cast<void *>(sceneImpl), offsetof(Mission, scene)};
    hf1::Sink sink{begin, end, update, pause, [] { CHECK(first.menu == 2); eventLog += 'H'; }, sceneEvent};
    sites.groups = {reinterpret_cast<void *>(groups[0]), reinterpret_cast<void *>(groups[1]),
                    reinterpret_cast<void *>(groups[2]), reinterpret_cast<void *>(groups[3]),
                    reinterpret_cast<void *>(copyImpl)};
    sink.groupBegin = [](int kind, void *visual, void *entry) -> int {
        CHECK(visual == &active && entry == &first && kind == static_cast<int>(++groupBegins));
        return kind == MML_GROUP_SHADOW ? MML_GROUP_SKIP : kind == MML_GROUP_LIT ? 0 : MML_GROUP_OBSERVE;
    };
    sink.groupEnd = [] { ++groupEnds; };
    sink.skinCopy = [](void *visual, unsigned char *dst, unsigned stride, int lod) {
        CHECK(visual == &active && stride == 16 && lod == 2 && dst[0] == 18);
        ++copyHits;
    };
    sites.fogProcess = reinterpret_cast<void *>(fogImpl);
    sink.vertexFog = [](unsigned char *alpha, unsigned stride, unsigned count, int mode) {
        CHECK(mode == 1 && stride == 2 && count == 2);
        eventLog += 'F';
        alpha[0] = alpha[stride] = 0;
        return 1;
    };
    sites.getSector = reinterpret_cast<void *>(sectorImpl);
    sink.sector = selectedSector;
    sites.controlsUpdate = reinterpret_cast<void *>(controlsImpl);
    sites.keyboardUpdate = reinterpret_cast<void *>(keyboardImpl);
    sites.controls = &first;
    sites.keyboard = keyboard;
    sites.graph = &active;
    sink.keys = filtered;
    sink.actions = filteredActions;
    sites.humanCtor = reinterpret_cast<void *>(makeHuman);
    sites.actorDtor = reinterpret_cast<void *>(destroyActor);
    sites.deleteActor = reinterpret_cast<void *>(deleteActor);
    sites.hit = reinterpret_cast<void *>(applyHit);
    sink.actor = trackLife;
    sink.hit = trackHit;
    sites.shoot = reinterpret_cast<void *>(fireImpl);
    sites.explosion = reinterpret_cast<void *>(boomImpl);
    sites.carExplosion = reinterpret_cast<void *>(carImpl);
    sink.effect = checkEffect;
    preflight(sites, sink);
    // A changed or missing store must leave the entire group untouched.
    auto *page = static_cast<unsigned char *>(VirtualAlloc(nullptr, 4096,
        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    CHECK(page);
    for (int i = 0; i < 3; ++i) {
        auto *p = sites.pathNodeStores[i] = page + i * 32;
        p[0] = 0x89; p[1] = 0x4d; p[2] = 0xa0;
    }
    DWORD old;
    page[66] = 0x90;
    CHECK(VirtualProtect(page, 4096, PAGE_EXECUTE_READ, &old));
    CHECK(!hf1::install(sites, sink));
    CHECK(page[2] == 0xa0 && page[34] == 0xa0 && page[66] == 0x90);
    CHECK(VirtualProtect(page, 4096, PAGE_READWRITE, &old));
    page[66] = 0xa0;
    CHECK(VirtualProtect(page, 4096, PAGE_EXECUTE_READ, &old));
    CHECK(sector(&first, &other, &first) == &first);
    live = true;
    CHECK(mml_engine_start(MML_ENGINE_ABI, MML_ENGINE_MISSIONS | MML_ENGINE_PAUSE));
    sites.ai = {reinterpret_cast<void *>(ProbeFirst), reinterpret_cast<void *>(ProbeFirstPoint),
                reinterpret_cast<void *>(ProbeSecond), reinterpret_cast<void *>(ProbeSecondPoint),
                reinterpret_cast<void *>(ProbeCrouch), reinterpret_cast<void *>(ProbeCrouchResult),
                reinterpret_cast<void *>(ProbeNormal), reinterpret_cast<void *>(ProbeNormalResult)};
    CHECK(hf1::install(sites, sink));
    checkAiReaders();
    checkVoices();
    MEMORY_BASIC_INFORMATION r{};
    CHECK(VirtualQuery(page, &r, sizeof r) && r.Protect == PAGE_EXECUTE_READ);
    for (auto *p : sites.pathNodeStores) CHECK(p[0] == 0x89 && p[1] == 0x4d && p[2] == 0x9c);
    CHECK(!openMission(&first, "first", true, 7, true));
    tick(&first, 16);
    menu(&first, false, true);
    menu(&first, false, false);
    CHECK(mml_engine_frame(0.016));
    menu(&first, true, true);
    CHECK(!openMission(&first, "second", true, 9, false));
    tick(&first, 16);
    auto stop = GetStdHandle(STD_INPUT_HANDLE);
    auto *value = new char[16]{"pointer-check"};
    char *ptrs[] = {value, nullptr};
    std::printf("%p %p\n", static_cast<void *>(ptrs), static_cast<void *>(value));
    std::fflush(stdout);
    ULONGLONG deadline = GetTickCount64() + 120000;
    while (GetTickCount64() < deadline) {
        DWORD ready = 0;
        if (!PeekNamedPipe(stop, nullptr, 0, nullptr, &ready, nullptr) || ready) break;
        CHECK(mml_engine_frame(0.010));
        tick(&first, 10);
        Sleep(10);
    }
    closeMission(&first);
    hf1::uninstall();
    for (auto *p : sites.pathNodeStores) CHECK(p[2] == 0xa0);
    CHECK(VirtualFree(page, 0, MEM_RELEASE));
    delete[] value;
    return mml_engine_stop() ? 0 : 1;
}
