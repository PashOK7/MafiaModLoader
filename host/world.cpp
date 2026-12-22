// The world for agents and mods: actors made new by the game's own functions (a car or a person of any model), moved
// and turned, armed; the game's car list and items found by name (mml.h actor_spawn, actor_remove, actor_teleport,
// item_id, give_item; docs/SCRIPTS.md "The world without a program").
//
// A new actor is made the way the scripts' ACTOR_DUPLICATE makes its copy and DAN_INTERNAL_1 its car (both read in
// both builds' code; game_build.h "Actors made new"): a model frame from the I3D driver, the model file opened into
// it by the game's model cache, the frame named, placed, turned and linked into the sector at its place; the actor
// made by C_mission::CreateActor, initialised on the frame (it then owns the frame: +0x6C, as the duplicate sets
// it), kept out of saved games (+0x65, as the cheat car sets it) and added to the game's temporary actors. A car's
// particles are switched on and the car settled on its wheels (CalmVehicle 100), as the cheat car's, when there is
// ground under it (over water or in the air it falls in the game's time). A person is the
// game's NPC kind (27, C_entity) with no script: he stands until a program tells him what to do.
//
// Moving and arming are the scripts' own commands, run at once by the game's interpreter (ScriptExec): actor_setpos
// (with its tails: a car stopped, the lights' sector worked out again), car_repair, human_addweapon. Turning is what
// ACTOR_SETDIR does with the direction it works out: the actor's facing (+0x30), the frame's SetDir and Update.
//
// The places people walk between: the mission's web (check.bin), its nodes near a point (WebNodes, web_nodes).
//
// Bridge methods (game thread): world.spawn, world.remove {actor}, world.teleport, world.give, world.cars {query},
// world.items {query}, world.road {at}, world.web {at, radius, max}, world.spawned (docs/PROTOCOL.md).
#include "host.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "json.hpp"
#include "mml/engine_navigation.h"
#ifdef MML_ENGINE_PORT
#include "../ports/scene.h"
#include "../ports/services.h"
#else
#include "mml/game/game.h"
#include "mml/game/game_build.h"
#endif

using json = nlohmann::json;

namespace host {
namespace {

#ifdef MML_ENGINE_PORT
using engine::world;
constexpr int kFrameModel = 9;
bool SpawnKnown() { return EngineActorFactoryReady(); }
bool Active() { return engine::ready() && world.game(); }
int Kind(void *actor) { return actor ? world.type(actor) : 0; }
void *Occupied(void *actor) { return world.vehicle(actor); }
V3 WorldPosition(void *a) {
    MmlVec3 p{};
    ActorWorldPosition(a, &p);
    return {p.x, p.y, p.z};
}
bool Surface(V3 p, float up, float down, float *height) {
    float a[] = {p.x, p.y + up, p.z}, b[] = {p.x, p.y - down, p.z};
    MmlHit h{};
    if (!WorldRay(a, b, MML_WORLD_STATIC, nullptr, &h)) return false;
    const unsigned material = h.flags >> 24;
    if (material == 31 || material == 44) return false;
    if (height) *height = h.pos[1];
    return true;
}
#else
enum { kItemSize = 188, kActorOwnsFrame = 0x6C, kActorNotSaved = 0x65, kFrameModel = 9 };
enum { kVtSetDir = 0x0C, kVtUpdate = 0x18, kVtSetName = 0x28, kVtLinkTo = 0x2C, kVtActorRelease = 0x44, kVtActorInit = 0x48 };

using CreateFrameFn = void *(__stdcall *)(void *driver, int type);
using OpenFn = int(__fastcall *)(uintptr_t cache, void *edx, void *frame, const char *file, int, int, int, int);
using ReleaseFn = int(__stdcall *)(void *frame);
using SetNameFn = int(__stdcall *)(void *frame, const char *name);
using SetDirFn = int(__stdcall *)(void *frame, const V3 *dir, float roll);
using UpdateFn = int(__stdcall *)(void *frame);
using LinkToFn = int(__stdcall *)(void *frame, void *parent, uint32_t flags);
using SetPosFn = void(__fastcall *)(void *frame, void *edx, const V3 *pos);
using SceneMovedFn = int(__fastcall *)(void *scene, void *edx, void *frame);
using CreateActorFn = void *(__fastcall *)(void *mission, void *edx, int type);
using InitFn = char(__fastcall *)(void *actor, void *edx, void *frame);
using ActorFn = void(__fastcall *)(void *self, void *edx, void *actor);
using ActorReleaseFn = int(__fastcall *)(void *actor, void *edx);
using CalmFn = void(__fastcall *)(void *vehicle, void *edx, int steps);

const game::ExeBuild &E() { return game::Exe(); }
bool SpawnKnown() { return game::g_exe && E().modelCache && E().missionCreateActor && E().gameAddTemp && E().i3dDriver; }

uint32_t R32(uintptr_t a) { uint32_t v = 0; MemRead(a, &v, 4); return v; }
bool Active() { return game::g_exe && game::Mission() && game::Game(); }
int Kind(void *actor) { return actor ? game::at<int>(actor, game::kActorType) : 0; }
void *Occupied(void *actor) { return game::at<void *>(actor, game::kHumanVehicle); }
V3 WorldPosition(void *a) { return game::ActorWorldPos(a); }
bool Surface(V3 p, float up, float down, float *height) {
    V3 hit{}, n{};
    uint32_t prim = 0;
    if (!game::TestLine(p + V3{0, up, 0}, p - V3{0, down, 0}, &hit, &n, &prim) ||
        game::IsWaterSurface(prim)) return false;
    if (height) *height = hit.y;
    return true;
}
#endif
std::string Hex(uintptr_t v) {
    char b[24];
    snprintf(b, sizeof b, "0x%0*llX", static_cast<int>(2 * sizeof v), static_cast<unsigned long long>(v));
    return b;
}
#ifndef MML_ENGINE_PORT
void *Vt(void *obj, int off) { return reinterpret_cast<void *>(R32(R32(reinterpret_cast<uintptr_t>(obj)) + off)); }
#endif

uintptr_t g_faultAt;
int Note(EXCEPTION_POINTERS *e) {
    g_faultAt = reinterpret_cast<uintptr_t>(e->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_EXECUTE_HANDLER;
}
template <class F> DWORD Guarded(F &f) {
    __try { f(); return 0; } __except (Note(GetExceptionInformation())) { return GetExceptionCode(); }
}
std::string Faulted(const char *what, DWORD ex) {
    return std::string(what) + " faulted (" + Hex(ex) + " at " + DescribeAddress(g_faultAt) + ")";
}

// The actors made here (any mod's, the bridge's): the ones actor_remove may take out.
struct Spawned { void *actor; MmlMod *mod; int kind; std::string model; };
std::vector<Spawned> g_spawned;
std::vector<void *> g_removing;   // taken out by actor_remove, destroyed at the game's next tick
int g_spawnCount;

#include "item_catalog.inc"

// ---- the game's tables
struct CarRec { int id; std::string name, prefix; };
std::vector<CarRec> Cars() {
    std::vector<CarRec> out;
#ifdef MML_ENGINE_PORT
    if (!SpawnKnown()) return out;
    for (unsigned i = 1; i < 1000; ++i) {
        const char *id = nullptr, *label = nullptr;
        unsigned n = 0;
        if (!engine::attempt([&] { n = world.factory->cars(i, &id, &label); }) || n > 1000 || i >= n) break;
        if (!id || !label) continue;
        std::string prefix = Str(reinterpret_cast<uintptr_t>(id), 32), name = Str(reinterpret_cast<uintptr_t>(label), 32);
#else
    if (!game::g_exe || !E().carDb) return out;
    uint32_t n = R32(E().carDb), recs = R32(E().carDb + 4);
    if (!recs || n > 1000) return out;
    for (uint32_t i = 0; i < n; i++) {
        uintptr_t r = recs + i * static_cast<uint32_t>(E().carDbStride);
        std::string prefix = Str(r, 32), name = Str(r + 0x60, 32);
#endif
        if (prefix.empty() || prefix == "-") continue;   // (record 0 is a placeholder)
        out.push_back({static_cast<int>(i), name, prefix});
    }
    return out;
}
#ifndef MML_ENGINE_PORT
std::vector<ItemRec> Items() {
    std::vector<ItemRec> out;
    if (!game::g_exe || !E().items) return out;
    uint32_t recs = R32(E().items), n = R32(E().items + 4);
    if (!recs || n > 1000) return out;
    for (uint32_t i = 0; i < n; i++) {
        uintptr_t r = recs + i * kItemSize;
        out.push_back({static_cast<int>(i), Str(r, 32), Str(r + 0x24, 32), R32(r + 0x20), static_cast<int>(R32(r + 0x60)),
                       static_cast<int>(R32(r + 0x64))});
    }
    return out;
}
#endif
// The frames C_ShotSkeleton::TestCollision reads without checking (a person's bones; MafiaOnline's list, each name
// seen in the game's own human models): a model without one of them would fault the first shot at it.
const char *const kHumanFrames[] = {"r_hand", "r_elbow", "r_arm", "r_foot", "r_shin", "r_thigh", "l_hand", "l_elbow", "l_arm",
                                    "l_foot", "l_shin", "l_thigh", "base", "back1", "back2", "back3", "neck", "notify"};

V3 Flat(V3 d) {
    d.y = 0;
    float l = std::sqrt(d.x * d.x + d.z * d.z);
    return l > 1e-5f ? V3{d.x / l, 0, d.z / l} : V3{0, 0, 1};
}

// An actor's place and its forward (horizontal, its model's z axis): the car for a player who sits in one.
void *Reference(void *actor) {
#ifdef MML_ENGINE_PORT
    if (actor && actor == engine::player())
        if (void *car = world.vehicle(actor)) return car;
#else
    if (actor && actor == game::Player())
        if (void *car = game::PlayerCar()) return car;
#endif
    return actor;
}
V3 Forward(void *actor) {
#ifdef MML_ENGINE_PORT
    void *f = world.frame(actor);
    if (const float *w = f ? world.matrix(f) : nullptr) return Flat({w[8], w[9], w[10]});
    float pos[3]{}, dir[3]{};
    world.pose(actor, pos, dir);
    return Flat(engine::vector3(dir));
#else
    void *f = game::at<void *>(actor, game::kActorFrame);
    const float *w = f ? game::WorldMatrix(f) : nullptr;
    return Flat(w ? V3{w[8], w[9], w[10]} : game::at<V3>(actor, game::kActorFacing));
#endif
}

} // namespace

#ifdef MML_ENGINE_PORT
bool EngineActorFactoryReady() {
    const auto *a = world.factory;
    return EngineScriptsReady() && EnginePropsReady() && EngineCollisionReady() &&
           world.pose && world.objects && a && a->size >= sizeof *a && a->cars && a->release &&
           a->unlink && a->orient && a->create && a->init && a->remove;
}
#endif

void *WorldSpawn(MmlMod *mod, int kind, const char *model, const MmlVec3 *pos, const MmlVec3 *dir, std::string *err) {
    if (!SpawnKnown()) { *err = "making actors is not known for this build"; return nullptr; }
    int state = MissionState();
    if ((state != MML_MISSION_RUNNING && state != MML_MISSION_PAUSED) || !Active()) { *err = "no mission loaded"; return nullptr; }
    if (kind != MML_ACTOR_CAR && kind != MML_ACTOR_HUMAN) { *err = "kind: MML_ACTOR_CAR (4) or MML_ACTOR_HUMAN (27)"; return nullptr; }
    if (!model || !*model || !pos) { *err = "model, pos: needed"; return nullptr; }
    std::string file = model;
    if (kind == MML_ACTOR_CAR && file.find('.') == std::string::npos) {   // a name of the car list
        std::vector<CarRec> cars = Cars();
        int id = Pick(cars, file, "car", [](const CarRec &c) { return std::vector<std::string>{c.name, c.prefix}; }, err);
        if (id < 0) return nullptr;
        for (const CarRec &c : cars) if (c.id == id) file = c.prefix + "00.i3d";
    }
    if (file.find('.') == std::string::npos) file += ".i3d";
    V3 p{pos->x, pos->y, pos->z};
    V3 d = dir ? V3{dir->x, dir->y, dir->z} : V3{0, 0, 1};
    if (kind == MML_ACTOR_HUMAN || !dir) d = Flat(d);
    else {
        float l = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        d = l > 1e-5f ? V3{d.x / l, d.y / l, d.z / l} : V3{0, 0, 1};
    }
#ifdef MML_ENGINE_PORT
    if (!engine::finite(*pos) || (dir && !engine::finite(*dir))) { *err = "invalid actor pose"; return nullptr; }
    void *frame = nullptr;
    int opened = -1;
    auto open = [&] {
        frame = world.resources->create(kFrameModel);
        if (frame) opened = world.resources->model(frame, file.c_str());
    };
    if (DWORD ex = Guarded(open)) { *err = Faulted("opening the model", ex); return nullptr; }
    if (!frame) { *err = "the driver made no frame"; return nullptr; }
    auto release = [&] { world.factory->release(frame); };
#else
    void *mission = game::Mission();
    const game::ExeBuild &x = E();
    void *driver = reinterpret_cast<void *>(R32(x.i3dDriver));
    if (!driver) { *err = "no I3D driver"; return nullptr; }

    // The model frame, from the driver, the file opened into it by the model cache.
    void *frame = nullptr;
    int opened = -1;
    auto open = [&] {
        frame = reinterpret_cast<CreateFrameFn>(Vt(driver, x.drvCreateFrame))(driver, kFrameModel);
        if (frame) opened = reinterpret_cast<OpenFn>(x.modelOpen)(x.modelCache, nullptr, frame, file.c_str(), 0, 0, 0, 0);
    };
    if (DWORD ex = Guarded(open)) { *err = Faulted("opening the model", ex); return nullptr; }
    if (!frame) { *err = "the driver made no frame"; return nullptr; }
    auto release = [&] { reinterpret_cast<ReleaseFn>(Vt(frame, 0))(frame); };
#endif
    if (opened != 0) {
        Guarded(release);
        *err = "no model \"" + file + "\" (the game's models\\ folder and archives: a car's file is <its list prefix><colour>.i3d, `world.cars`)";
        return nullptr;
    }
    if (kind == MML_ACTOR_HUMAN) {
        const char *missing = nullptr;
#ifdef MML_ENGINE_PORT
        auto check = [&] { for (const char *n : kHumanFrames) if (!world.frames->find(frame, n)) { missing = n; break; } };
#else
        auto check = [&] { for (const char *n : kHumanFrames) if (!game::FindChild(frame, n)) { missing = n; break; } };
#endif
        DWORD ex = Guarded(check);
        if (ex || missing) {
            Guarded(release);
            *err = ex ? Faulted("looking into the model", ex) : "\"" + file + "\" is not a person's model (it has no frame \"" + missing + "\")";
            return nullptr;
        }
    }
    // Named, placed, turned, linked into the sector at its place; then the actor made on it.
    std::string base = file.substr(0, file.rfind('.'));
    size_t slash = base.find_last_of("\\/");
    if (slash != std::string::npos) base = base.substr(slash + 1);
    std::string name = base + "_mml" + std::to_string(++g_spawnCount);
    void *actor = nullptr;
    bool inited = false;
    // CalmVehicle steps the car's physics (83 ms a step) until it is still or 100 ms of real time have passed:
    // with no ground under it (open water, the air) it falls all that while, hundreds of km in one call (seen:
    // y -315418 over the river: the river's face is a static face the ray meets, but no car stands on it). Calmed
    // only with ground close under it, water not counted (asked before the car is made: once made, the ray would
    // meet the car's own collision); else it falls in the game's own time.
    // (The water's faces are static faces too: the river's plane under the whole city is no ground.)
    bool calm = kind == MML_ACTOR_CAR && Surface(p, 1, 5, nullptr);
    auto make = [&] {
#ifdef MML_ENGINE_PORT
        if (!engine::placeFrame(frame, &p, nullptr, nullptr)) return;
        const float direction[] = {d.x, d.y, d.z};
        world.factory->orient(frame, nullptr, name.c_str(), direction);
        world.resources->sector(frame);
        actor = world.factory->create(kind);
        if (actor) inited = world.factory->init(actor, frame, kind, calm) != 0;
        if (!inited) world.factory->unlink(frame);
#else
        reinterpret_cast<SetNameFn>(Vt(frame, kVtSetName))(frame, name.c_str());
        reinterpret_cast<SetPosFn>(x.frameSetPos)(frame, nullptr, &p);
        reinterpret_cast<SetDirFn>(Vt(frame, kVtSetDir))(frame, &d, 0.0f);
        reinterpret_cast<UpdateFn>(Vt(frame, kVtUpdate))(frame);
        reinterpret_cast<SceneMovedFn>(x.sceneMoved)(game::at<void *>(mission, game::kMissionScene), nullptr, frame);
        actor = reinterpret_cast<CreateActorFn>(x.missionCreateActor)(mission, nullptr, kind);
        if (!actor) return;
        inited = reinterpret_cast<InitFn>(Vt(actor, kVtActorInit))(actor, nullptr, frame) != 0;
        if (!inited) { reinterpret_cast<ActorReleaseFn>(Vt(actor, kVtActorRelease))(actor, nullptr); return; }
        game::at<uint8_t>(actor, kActorOwnsFrame) = kind != MML_ACTOR_CAR;
        game::at<uint8_t>(actor, kActorNotSaved) = 1;    // (DAN_INTERNAL_1)
        if (kind == MML_ACTOR_CAR) game::at<uint8_t>(actor, x.carParticles) = 1;
        reinterpret_cast<ActorFn>(x.gameAddTemp)(game::Game(), nullptr, actor);
        if (calm) reinterpret_cast<CalmFn>(x.vehicleCalm)(&game::at<uint8_t>(actor, x.vehicle), nullptr, 100);
#endif
    };
    if (DWORD ex = Guarded(make)) { *err = Faulted("making the actor", ex); return nullptr; }   // (left as it is)
    if (!actor) { Guarded(release); *err = "the mission made no actor of type " + std::to_string(kind); return nullptr; }
#ifdef MML_ENGINE_PORT
    if (!inited) Guarded(release);
#endif
    if (!inited) { *err = "the actor's Init refused \"" + file + "\""; return nullptr; }   // (as the duplicate: the frame stays)
    // C_Vehicle::Init retained the model. C_car::GameDone releases it, then clears both
    // pointers before C_actor::~C_actor. Drop the creator's reference just like DAN_INTERNAL_1.
    if (kind == MML_ACTOR_CAR) {
        if (DWORD ex = Guarded(release)) HWARN("world: releasing creator's car model %s", Faulted("", ex).c_str());
    }
    g_spawned.push_back({actor, mod, kind, file});
    HLOG("%s spawned %s %s (%s) at %.1f %.1f %.1f", mod ? ModIdOf(mod) : "the bridge", kind == MML_ACTOR_CAR ? "a car" : "a person",
         Hex(reinterpret_cast<uintptr_t>(actor)).c_str(), file.c_str(), p.x, p.y, p.z);
    return actor;
}

bool WorldRemove(void *actor, std::string *err) {
    auto it = std::find_if(g_spawned.begin(), g_spawned.end(), [&](const Spawned &s) { return s.actor == actor; });
    if (it == g_spawned.end()) { *err = Hex(reinterpret_cast<uintptr_t>(actor)) + " was not made by world.spawn / actor_spawn (or is gone)"; return false; }
    if (!Active()) { *err = "no mission"; return false; }
    // A person in a car is the car's child (his frame in its frame): neither is taken out while one is in the other
    // (MafiaOnline: the game's removal does not get the people out first).
    int type = Kind(actor);
    if ((type == 2 || type == 27) && Occupied(actor)) { *err = "he sits in a car: get him out first"; return false; }
    if (type == MML_ACTOR_CAR) {
        std::vector<void *> all;
#ifdef MML_ENGINE_PORT
        if (!engine::collectActors(-1, false, all)) { *err = "could not check seat occupants"; return false; }
#else
        game::ListActors(&all);
#endif
        for (void *a : all) {
            int t = Kind(a);
            if ((t == 2 || t == 27) && Occupied(a) == actor) {
                *err = std::string(t == 2 ? "the player" : "someone (" + Hex(reinterpret_cast<uintptr_t>(a)) + ")") + " sits in it";
                return false;
            }
        }
    }
    auto remove = [&] {
#ifdef MML_ENGINE_PORT
        world.factory->remove(actor);
#else
        if (E().hudCar && game::LastCar() == actor)   // the HUD's car (the speedometer's) would point at a freed actor
            game::at<void *>(reinterpret_cast<void *>(E().hud), E().hudCar) = nullptr;
        reinterpret_cast<ActorFn>(E().gameRemoveTemp)(game::Game(), nullptr, actor);
#endif
    };
    if (DWORD ex = Guarded(remove)) { *err = Faulted("removing it", ex); return false; }
    HLOG("removed %s (%s)", Hex(reinterpret_cast<uintptr_t>(actor)).c_str(), it->model.c_str());
    g_spawned.erase(it);
    g_removing.push_back(actor);
    return true;
}

bool WorldSeat(void *human, void *car, int seat, std::string *err) {
#ifdef MML_ENGINE_PORT
    if (!Active() || !engine::known(human, true) || !engine::known(car, false)) { *err = "unknown person or car"; return false; }
#else
    if (!game::g_exe) { *err = "not a known build of the game"; return false; }
#endif
    int type = Kind(human);
    if (type != 2 && type != 27) { *err = "not a person (the player, type 2, or a character, type 27)"; return false; }
    if (Kind(car) != MML_ACTOR_CAR) { *err = "not a car"; return false; }
    if (seat < 0 || seat > 7) { *err = "seat: 0 the driver's, 1 beside him, 2 and 3 behind"; return false; }
    void *acts[2] = {human, car};
    char code[64];
    snprintf(code, sizeof code, "human_force_settocar 0, 1, %d", seat);
    return ScriptExec(code, nullptr, acts, 2, nullptr, 0, nullptr, nullptr, err);
}

bool WorldTeleport(void *actor, const MmlVec3 &pos, const MmlVec3 *dir, bool repair, std::string *err) {
#ifdef MML_ENGINE_PORT
    if (!Active() || !engine::known(actor, false) || !engine::finite(pos) || (dir && !engine::finite(*dir))) {
        *err = "invalid actor or pose"; return false;
    }
    actor = Reference(actor);
    void *frame = actor ? world.frame(actor) : nullptr;
#else
    if (!game::g_exe || !E().progCtor) { *err = "moving actors is not known for this build"; return false; }
    actor = Reference(actor);
    void *frame = actor ? game::at<void *>(actor, game::kActorFrame) : nullptr;
#endif
    if (!frame) { *err = "the actor has no frame"; return false; }
    int type = Kind(actor);
    if (dir) {
        V3 d{dir->x, dir->y, dir->z};
        d = Flat(d);   // (a car turned about y too: its pitch and roll are the ground's, set by car_repair)
        auto turn = [&] {
#ifdef MML_ENGINE_PORT
            const float direction[] = {d.x, d.y, d.z};
            world.factory->orient(frame, actor, nullptr, direction);
#else
            game::at<V3>(actor, game::kActorFacing) = d;
            reinterpret_cast<SetDirFn>(Vt(frame, kVtSetDir))(frame, &d, 0.0f);
            reinterpret_cast<UpdateFn>(Vt(frame, kVtUpdate))(frame);
#endif
        };
        if (DWORD ex = Guarded(turn)) { *err = Faulted("turning it", ex); return false; }
    }
    std::string code = "getactorframe 0, 0\nfrm_setpos 0, 0\nactor_setpos 0, 0";
    if (type == MML_ACTOR_CAR && repair) code += "\ncar_repair 0";
    float flts[3] = {pos.x, pos.y, pos.z};
    return ScriptExec(code.c_str(), nullptr, &actor, 1, flts, 3, nullptr, nullptr, err);
}

std::string WorldCarName(int index) {
    for (const CarRec &c : Cars()) if (c.id == index) return c.name;
    return std::string();
}

#ifndef MML_ENGINE_PORT
std::string WorldItemName(int id) {
    std::vector<ItemRec> items = Items();
    return id >= 0 && id < static_cast<int>(items.size()) ? items[static_cast<size_t>(id)].name : std::string();
}

int WorldItemId(const char *name, std::string *err) {
    std::vector<ItemRec> items = Items();
    if (items.empty()) { *err = "the items are not known for this build (or not loaded)"; return -1; }
    return Pick(items, name ? name : "", "item", [](const ItemRec &i) { return std::vector<std::string>{i.name}; }, err);
}

#endif

bool WorldGive(void *human, int item, int loaded, int reserve, std::string *err) {
#ifndef MML_ENGINE_PORT
    if (!game::g_exe) { *err = "not a known build of the game"; return false; }
    int type = human ? game::at<int>(human, game::kActorType) : 0;
    if (type != 2 && type != 27) { *err = "not a person (the player, type 2, or a character, type 27)"; return false; }
    std::vector<ItemRec> items = Items();
    if (item < 0 || item >= static_cast<int>(items.size())) { *err = "no item " + std::to_string(item) + " (world.items)"; return false; }
    if (loaded < 0) loaded = items[static_cast<size_t>(item)].magazine;
    if (reserve < 0) reserve = items[static_cast<size_t>(item)].reserve;
#else
    // The engine adapter has already validated the actor, id and counts.
    if (!EngineScriptsReady() || loaded < 0 || reserve < 0) return false;
#endif
    char code[96];
    snprintf(code, sizeof code, "human_addweapon 0, %d, %d, %d", item, loaded, reserve);
    return ScriptExec(code, nullptr, &human, 1, nullptr, 0, nullptr, nullptr, err);
}

// C_human::GameDone adds its model back to the scene and drops the GameInit
// reference. LinkTo(nullptr) only severs the parent. DeleteFrame returns the
// scene's reference before the actor destructor drops the last one.
void WorldActorGone(void *actor) {
    g_spawned.erase(std::remove_if(g_spawned.begin(), g_spawned.end(), [&](const Spawned &s) { return s.actor == actor; }), g_spawned.end());
    auto it = std::find(g_removing.begin(), g_removing.end(), actor);
    if (it == g_removing.end()) return;
    g_removing.erase(it);
#ifdef MML_ENGINE_PORT
    auto unlink = [&] { if (void *f = world.frame(actor)) world.factory->unlink(f); };
#else
    void *frame = game::at<void *>(actor, game::kActorFrame);
    if (!frame) return;
    auto unlink = [&] {
        reinterpret_cast<LinkToFn>(Vt(frame, kVtLinkTo))(frame, nullptr, 0);
        auto *m = game::Mission();
        auto *scene = m ? game::at<void *>(m, game::kMissionScene) : nullptr;
        if (scene && game::at<void *>(frame, 0x10C) == scene)
            reinterpret_cast<int(__stdcall *)(void *, void *)>(Vt(scene, 0x60))(scene, frame);
    };
#endif
    if (DWORD ex = Guarded(unlink)) HWARN("world: unlinking a removed actor's model %s", Faulted("", ex).c_str());
}
void WorldMissionClose() {
    g_spawned.clear();
    g_removing.clear();
}

#ifdef MML_ENGINE_PORT
static MmlEngineNavigation navigation{};
bool EngineNavigationBind(const MmlEngineNavigation *p) {
    if (!p || p->size < sizeof navigation || !p->road || !p->web) return false;
    navigation = *p;
    return true;
}
bool EngineNavigationReady() { return navigation.road && navigation.web && EngineWorldReady(); }
#else
static_assert(sizeof(MmlEngineWebNode) == game::kWebNodeSize && sizeof(MmlEngineWebLink) == game::kWebLinkSize);
static_assert(offsetof(MmlEngineWebNode, links) == game::kWebNodeLinks &&
              offsetof(MmlEngineWebNode, count) == game::kWebNodeLinkCount &&
              offsetof(MmlEngineWebNode, kind) == game::kWebNodeKind && offsetof(MmlEngineWebNode, id) == game::kWebNodeId);
#endif

// Ask C_roads::GetNearNode. Expose a zero-based index internally and -1 for no node.
int RoadNear(const float at[3], float out[3]) {
    if (!at || !std::isfinite(at[0]) || !std::isfinite(at[1]) || !std::isfinite(at[2])) return -1;
#ifdef MML_ENGINE_PORT
    if (!EngineNavigationReady() || !Active()) return -1;
    int index = -1;
    float pos[3]{};
    if (!engine::attempt([&] { index = navigation.road(at, pos); }) || index < 0 || index >= 0xffff) return -1;
    if (out) memcpy(out, pos, sizeof pos);
    return index;
#else
    if (!game::g_exe || !game::Exe().roadsNearNode || !game::Mission()) return -1;
    uintptr_t roads = R32(reinterpret_cast<uintptr_t>(game::Mission()) + game::kMissionRoads);
    if (!roads) return -1;
    using NearFn = unsigned(__fastcall *)(uintptr_t roads, void *edx, float x, float y, float z);
    unsigned node = 0xFFFF;
    auto ask = [&] { node = reinterpret_cast<NearFn>(game::Exe().roadsNearNode)(roads, nullptr, at[0], at[1], at[2]) & 0xFFFF; };
    if (Guarded(ask) || node == 0xFFFF) return -1;
    uint32_t b = R32(roads + game::kRoadsNodes), e = R32(roads + game::kRoadsNodesEnd);
    if (!b || e <= b || node >= (e - b) / game::kRoadNodeSize) return -1;
    if (out && !MemRead(b + node * game::kRoadNodeSize, out, 12)) return -1;
    return static_cast<int>(node);
#endif
}

// Packed mission check.bin nodes gain one pointer-width link block at load.
// Snapshot the table first and only fetch links for returned nodes.
int WebNodes(const float at[3], float radius, MmlWebNode *out, int max) {
    if (!at || !(radius > 0) || !std::isfinite(radius)) return 0;
#ifdef MML_ENGINE_PORT
    if (!EngineNavigationReady() || !Active()) return 0;
    const MmlEngineWebNode *first = nullptr;
    unsigned count = 0;
    if (!engine::attempt([&] { count = navigation.web(&first); })) return 0;
    const auto nodes = reinterpret_cast<uintptr_t>(first);
#else
    if (!game::g_exe || !game::Mission()) return 0;
    uintptr_t web = R32(reinterpret_cast<uintptr_t>(game::Mission()) + game::kMissionWeb);
    if (!web) return 0;
    const uint32_t nodes = R32(web + game::kWebNodes), count = R32(web + game::kWebNodeCount);
#endif
    if (!nodes || !count || count > 200000) return 0;
    std::vector<MmlEngineWebNode> raw(count);
    if (!MemRead(nodes, raw.data(), raw.size() * sizeof(raw[0]))) return 0;
    struct Close { float d2; uint32_t i; };
    std::vector<Close> close;
    const float r2 = radius * radius;
    for (uint32_t i = 0; i < count; i++) {
        float p[3];
        memcpy(p, raw[i].pos, sizeof p);
        const float dx = p[0] - at[0], dy = p[1] - at[1], dz = p[2] - at[2], d2 = dx * dx + dy * dy + dz * dz;
        if (d2 <= r2) close.push_back({d2, i});
    }
    std::sort(close.begin(), close.end(), [](const Close &a, const Close &b) { return a.d2 < b.d2; });
    for (size_t k = 0; out && k < close.size() && k < static_cast<size_t>((std::max)(max, 0)); k++) {
        const auto &n = raw[close[k].i];
        MmlWebNode &o = out[k];
        o = MmlWebNode{};
        memcpy(o.pos, n.pos, sizeof n.pos);
        o.index = static_cast<int>(close[k].i);
        o.kind = n.kind;
        o.id = n.id;
        o.link_count = n.count;
        const int read = (std::min)(o.link_count, MML_WEB_LINKS);
        MmlEngineWebLink links[MML_WEB_LINKS];
        if (!n.links || !read || !MemRead(reinterpret_cast<uintptr_t>(n.links), links, read * sizeof(links[0]))) continue;
        for (int j = 0; j < read; j++) {
            o.link[j] = links[j].node;
            o.link_flags[j] = links[j].flags;
            o.link_cost[j] = links[j].cost;
        }
    }
    return static_cast<int>(close.size());
}

namespace {
V3 Vec(const json &v) { return V3{v.at(0).get<float>(), v.at(1).get<float>(), v.at(2).get<float>()}; }
json Arr(const V3 &v) { return json::array({std::round(v.x * 1000) / 1000, std::round(v.y * 1000) / 1000, std::round(v.z * 1000) / 1000}); }
bool IsVec(const json &v) { return v.is_array() && v.size() == 3 && v[0].is_number() && v[1].is_number() && v[2].is_number(); }

// A place for the bridge: [x, y, z], or an actor ("player", "car", an address) and `ahead` metres in front of it
// (the car for a player in one). fwd: that actor's forward (or +z for coordinates); fromActor: it was an actor.
bool Place(const json &p, const char *key, float aheadDefault, V3 *pos, V3 *fwd, bool *fromActor, std::string *err) {
    json at = p.contains(key) ? p[key] : json("player");
    *fromActor = !IsVec(at);
    if (!*fromActor) {
        *pos = Vec(at);
        *fwd = {0, 0, 1};
        return true;
    }
    if (!at.is_string()) { *err = std::string(key) + ": [x, y, z] or an actor (\"player\", \"car\", \"0x...\")"; return false; }
    void *a = nullptr;
    if (!ParseActor(at.get<std::string>(), &a, err)) { *err = std::string(key) + ": " + *err; return false; }
    a = Reference(a);
    *fwd = Forward(a);
    float ahead = p.value("ahead", aheadDefault);
    *pos = WorldPosition(a) + *fwd * ahead;
    return true;
}
// The ground under a place (the static world's), when there is some within 3 m above and 30 m below; water is not
// ground (a place over the river keeps its height: what is put there falls in).
void Ground(V3 *pos, float lift) {
    float y;
    if (Surface(*pos, 3, 30, &y)) pos->y = y + lift;
}
json Describe(void *actor) {
    json j = {{"actor", Hex(reinterpret_cast<uintptr_t>(actor))}, {"type", Kind(actor)}};
#ifdef MML_ENGINE_PORT
    if (void *f = world.frame(actor)) j["name"] = Str(reinterpret_cast<uintptr_t>(world.name(f)), 64);
#else
    if (void *f = game::at<void *>(actor, game::kActorFrame)) j["name"] = Str(R32(reinterpret_cast<uintptr_t>(f) + game::kFrameName), 64);
#endif
    j["pos"] = Arr(WorldPosition(actor));
    j["facing"] = Arr(Forward(actor));
    return j;
}
} // namespace

#ifndef MML_ENGINE_PORT
int ActorState(void *actor, MmlActorState *state) {
    if (!game::g_exe || !actor || !state) return 0;
    __try {
        if (state->size < sizeof *state) return 0;
        *state = {sizeof *state, game::at<int>(actor, game::kActorType), game::at<uint8_t>(actor, game::kActorAlive) != 0,
                  game::at<uintptr_t>(actor, 0), game::at<void *>(actor, game::kActorFrame),
                  game::at<MmlVec3>(actor, game::kActorPos), game::at<MmlVec3>(actor, game::kActorFacing)};
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int ActorWorldPosition(void *actor, MmlVec3 *world) {
    if (!game::g_exe || !actor || !world) return 0;
    __try {
        const V3 p = game::ActorWorldPos(actor);
        *world = {p.x, p.y, p.z};
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int ActorsList(int kind, void **out, int capacity) {
    if (!game::g_exe || capacity < 0 || (!out && capacity)) return 0;
    thread_local std::vector<void *> actors;
    actors.clear();
    int count = 0;
    auto read = [&] {
        game::ListActors(&actors);
        if (kind < 0 || kind == MML_ACTOR_CAR) {
            game::ListTrafficCars(&actors);
            if (void *vehicle = game::PlayerCar()) actors.push_back(vehicle);
        }
        if (kind < 0 || kind == MML_ACTOR_PLAYER)
            if (void *player = game::Player()) actors.push_back(player);
        if (kind >= 0) std::erase_if(actors, [kind](void *actor) { return game::at<int>(actor, game::kActorType) != kind; });
        std::sort(actors.begin(), actors.end(), std::less<void *>{});
        const auto end = std::unique(actors.begin(), actors.end());
        count = static_cast<int>(end - actors.begin());
        if (capacity) std::copy_n(actors.begin(), std::min(count, capacity), out);
    };
    return Guarded(read) ? 0 : count;
}
#endif

bool WorldMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
#ifdef MML_ENGINE_PORT
    if (method != "world.spawn" && method != "world.seat" && method != "world.remove" &&
        method != "world.teleport" && method != "world.cars" && method != "world.spawned" &&
        method != "world.web" && method != "world.road") return false;
    bool nav = method == "world.web" || method == "world.road";
    if (!(nav ? EngineNavigationReady() : EngineActorFactoryReady())) return false;
#else
    if (method.compare(0, 6, "world.") != 0) return false;
#endif
    *ok = false;
    json p;
    try { p = json::parse(paramsJson.empty() || paramsJson == "null" ? "{}" : paramsJson); } catch (...) {}
    if (!p.is_object()) p = json::object();
    auto dump = [](const json &j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); };
    std::string err;
    try {
        if (method == "world.spawn") {
            // {car: name | number, color} | {human: model} | {model, kind: "car" | "human"}; at, ahead, dir, ground
            int kind = 0;
            std::string model;
            if (p.contains("car")) {
                kind = MML_ACTOR_CAR;
                const json &c = p["car"];
                std::vector<CarRec> cars = Cars();
                std::string want = c.is_number_integer() ? std::to_string(c.get<int>()) : c.is_string() ? c.get<std::string>() : "";
                int id = Pick(cars, want, "car", [](const CarRec &r) { return std::vector<std::string>{r.name, r.prefix}; }, &err);
                if (id < 0) { *reply = "car: " + err + " (world.cars lists them)"; return true; }
                int color = p.value("color", 0);
                if (color < 0 || color > 99) { *reply = "color: 0..99 (the files <prefix>00.i3d, <prefix>01.i3d...)"; return true; }
                char tail[8];
                snprintf(tail, sizeof tail, "%02d.i3d", color);
                for (const CarRec &r : cars) if (r.id == id) model = r.prefix + tail;
            } else if (p.contains("human")) {
                kind = MML_ACTOR_HUMAN;
                model = p.value("human", "");
            } else {
                model = p.value("model", "");
                std::string k = p.value("kind", "");
                kind = k == "car" ? MML_ACTOR_CAR : k == "human" ? MML_ACTOR_HUMAN : 0;
                if (!kind) { *reply = "car: a car's name or number, or human: a person's model (\"Paulie\"), or model with kind \"car\" | \"human\""; return true; }
            }
            V3 pos, fwd;
            bool fromActor = false;
            if (!Place(p, "at", kind == MML_ACTOR_CAR ? 8.0f : 2.5f, &pos, &fwd, &fromActor, &err)) { *reply = err; return true; }
            if (p.value("ground", true)) Ground(&pos, kind == MML_ACTOR_CAR ? 0.5f : 0.0f);
            V3 d = kind == MML_ACTOR_HUMAN && fromActor ? fwd * -1.0f : fwd;   // a person faces who he was put before
            if (p.contains("dir")) {
                if (!IsVec(p["dir"])) { *reply = "dir: [x, y, z]"; return true; }
                d = Vec(p["dir"]);
            }
            void *car = nullptr;   // a person put into a car's seat at once
            if (p.contains("in")) {
                if (kind != MML_ACTOR_HUMAN || !p["in"].is_string() || !ParseActor(p["in"].get<std::string>(), &car, &err)) {
                    *reply = "in: a car (\"car\", \"0x...\") for a person" + (err.empty() ? "" : ": " + err);
                    return true;
                }
                car = Reference(car);
            }
            MmlVec3 mp{pos.x, pos.y, pos.z}, md{d.x, d.y, d.z};
            void *a = WorldSpawn(nullptr, kind, model.c_str(), &mp, &md, &err);
            if (!a) { *reply = err; return true; }
            if (car && !WorldSeat(a, car, p.value("seat", 1), &err)) { *reply = "spawned " + Hex(reinterpret_cast<uintptr_t>(a)) + ", not seated: " + err; return true; }
            json j = Describe(a);
            j["model"] = model.find('.') == std::string::npos ? model + ".i3d" : model;
            *reply = dump(j);
        } else if (method == "world.seat") {
            // {actor: a person, car (default "car"), seat (default 1)}
            void *a = nullptr, *car = nullptr;
            if (!ParseActor(p.value("actor", ""), &a, &err)) { *reply = "actor: " + err; return true; }
            if (!ParseActor(p.value("car", "car"), &car, &err)) { *reply = "car: " + err; return true; }
            if (!WorldSeat(a, Reference(car), p.value("seat", 1), &err)) { *reply = err; return true; }
            *reply = dump(Describe(a));
        } else if (method == "world.remove") {
            void *a = nullptr;
            if (!ParseActor(p.value("actor", ""), &a, &err) || !WorldRemove(a, &err)) { *reply = "actor: " + err; return true; }
            *reply = dump({{"removed", Hex(reinterpret_cast<uintptr_t>(a))}});
        } else if (method == "world.teleport") {
            // {actor (default "player"), to: [x, y, z] | an actor, ahead, dir, repair}
            void *a = nullptr;
            if (!ParseActor(p.value("actor", "player"), &a, &err)) { *reply = "actor: " + err; return true; }
            if (!p.contains("to")) { *reply = "to: [x, y, z] or an actor (\"car\", \"0x...\")"; return true; }
            V3 pos, fwd;
            bool fromActor = false;
            if (!Place(p, "to", 3.0f, &pos, &fwd, &fromActor, &err)) { *reply = err; return true; }
            if (fromActor && p.value("ground", true)) Ground(&pos, 0.0f);
            MmlVec3 mp{pos.x, pos.y, pos.z}, md{};
            bool turn = p.contains("dir");
            if (turn) {
                if (!IsVec(p["dir"])) { *reply = "dir: [x, y, z]"; return true; }
                V3 d = Vec(p["dir"]);
                md = {d.x, d.y, d.z};
            }
            if (!WorldTeleport(a, mp, turn ? &md : nullptr, p.value("repair", true), &err)) { *reply = err; return true; }
            *reply = dump(Describe(Reference(a)));
#ifndef MML_ENGINE_PORT
        } else if (method == "world.give") {
            // {actor (default "player"), item: name | number, loaded, reserve}
            void *a = nullptr;
            if (!ParseActor(p.value("actor", "player"), &a, &err)) { *reply = "actor: " + err; return true; }
            const json &w = p.contains("item") ? p["item"] : p.contains("weapon") ? p["weapon"] : json();
            std::string want = w.is_number_integer() ? std::to_string(w.get<int>()) : w.is_string() ? w.get<std::string>() : "";
            int id = WorldItemId(want.c_str(), &err);
            if (id < 0) { *reply = "item: " + err + " (world.items lists them)"; return true; }
            if (!WorldGive(a, id, p.value("loaded", -1), p.value("reserve", -1), &err)) { *reply = err; return true; }
            ItemRec it = Items()[static_cast<size_t>(id)];
            *reply = dump({{"actor", Hex(reinterpret_cast<uintptr_t>(a))}, {"item", id}, {"name", it.name},
                           {"loaded", p.value("loaded", -1) < 0 ? it.magazine : p.value("loaded", -1)},
                           {"reserve", p.value("reserve", -1) < 0 ? it.reserve : p.value("reserve", -1)}});
#endif
        } else if (method == "world.cars") {
            std::string q = Lower(p.value("query", ""));
            json list = json::array();
            for (const CarRec &c : Cars())
                if (q.empty() || Lower(c.name).find(q) != std::string::npos || Lower(c.prefix).find(q) != std::string::npos)
                    list.push_back({{"id", c.id}, {"name", c.name}, {"model", c.prefix + "00.i3d"}});
            *reply = dump({{"count", list.size()}, {"cars", list},
                           {"note", "world.spawn {car: name or id, color}: color picks the file (<prefix>01.i3d...); not every car has more than 00"}});
#ifndef MML_ENGINE_PORT
        } else if (method == "world.items") {
            std::string q = Lower(p.value("query", ""));
            json list = json::array();
            for (const ItemRec &i : Items())
                if (q.empty() || Lower(i.name).find(q) != std::string::npos) {
                    json j = {{"id", i.id}, {"name", i.name}, {"kind", ItemKind(i.flags)}, {"model", i.model},
                              {"magazine", i.magazine}, {"reserve", i.reserve}, {"flags", Hex(i.flags)}};
                    std::string owner = ItemOwner(i.id);
                    if (!owner.empty()) j["mod"] = owner;
                    list.push_back(j);
                }
            *reply = dump({{"count", list.size()}, {"items", list}});
#endif
        } else if (method == "world.road") {
            // {at: [x, y, z] | an actor (default "player")}
            V3 pos, fwd;
            bool fromActor = false;
            if (!Place(p, "at", 0.0f, &pos, &fwd, &fromActor, &err)) { *reply = err; return true; }
            float at[3] = {pos.x, pos.y, pos.z}, node[3] = {};
            int id = RoadNear(at, node);
            json j = {{"at", Arr(pos)}};
            if (id < 0) {
                j["node"] = nullptr;
                j["why"] = Active() ? "no road node (this mission has no road network)" : "no mission";
            } else {
                V3 n{node[0], node[1], node[2]};
                j["node"] = id;
                j["pos"] = Arr(n);
                const float dx = n.x - pos.x, dy = n.y - pos.y, dz = n.z - pos.z;
                j["distance"] = std::round(std::sqrt(dx*dx + dy*dy + dz*dz) * 100) / 100;
            }
            *reply = dump(j);
        } else if (method == "world.web") {
            // {at: [x, y, z] | an actor (default "player"), radius (30), max (50)}
            V3 pos, fwd;
            bool fromActor = false;
            if (!Place(p, "at", 0.0f, &pos, &fwd, &fromActor, &err)) { *reply = err; return true; }
            const float radius = p.value("radius", 30.0f);
            const int max = (std::max)(0, (std::min)(p.value("max", 50), 2000));
            float at[3] = {pos.x, pos.y, pos.z};
            std::vector<MmlWebNode> nodes(static_cast<size_t>(max));
            const int n = WebNodes(at, radius, nodes.data(), max);
            json list = json::array();
            for (int k = 0; k < n && k < max; k++) {
                const MmlWebNode &w = nodes[k];
                json links = json::array();
                for (int j = 0; j < w.link_count && j < MML_WEB_LINKS; j++)
                    links.push_back({{"to", w.link[j]}, {"one_way", (w.link_flags[j] & MML_WEB_ONE_WAY) != 0}, {"flags", w.link_flags[j]},
                                     {"cost", std::round(w.link_cost[j] * 100) / 100}});
                list.push_back({{"index", w.index}, {"pos", Arr(V3{w.pos[0], w.pos[1], w.pos[2]})}, {"kind", w.kind}, {"id", w.id},
                                {"links", links}, {"link_count", w.link_count}});
            }
            json j = {{"at", Arr(pos)}, {"radius", radius}, {"count", n}, {"nodes", list}};
            if (!n) j["why"] = Active() ? "no node within the radius (or this mission has no web)" : "no mission";
            *reply = dump(j);
        } else if (method == "world.spawned") {
            json list = json::array();
            for (const Spawned &s : g_spawned) {
                json j = Describe(s.actor);
                j["by"] = s.mod ? ModIdOf(s.mod) : "bridge";
                j["model"] = s.model;
                list.push_back(j);
            }
            *reply = dump({{"known", SpawnKnown()}, {"spawned", list}});
        } else {
            *reply = "unknown method '" + method + "': world.spawn, world.remove, world.teleport, world.seat, world.give, world.cars, world.items, world.road, world.web, world.spawned";
            return true;
        }
        *ok = true;
    } catch (const json::exception &e) {
        *reply = e.what();
    }
    return true;
}

} // namespace host

#ifdef MML_ENGINE_PORT
int __cdecl mml_engine_bind_navigation(const MmlEngineNavigation *p) {
    return !host::MainThread() && host::EngineNavigationBind(p);
}
#endif
