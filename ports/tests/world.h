// Typed engine bindings for the callback fixture. No game files involved.
#pragma once
#include "mml/engine_world.h"
#include "mml/engine_camera.h"
#include <cstddef>
#include <cstdlib>
#include <cstring>

namespace scene {
struct Item { unsigned id; int loaded, reserve; };
struct Def {
    char name[32]; unsigned flags; char model[40]; char pad[20]; int loaded, reserve; char rest[84];
};
static_assert(sizeof(Def) == 188);
Def defs[] = {{}, {"Colt 1911",32,"colt",{},7,28}, {"Thompson 1928",32,"thompson",{},50,100},
              {"Colt Detective",32,"detective",{},6,24}, {"Key",0,"key"}};
struct Actor;
struct Wheel {
    Actor *wheelFrame = nullptr;
    float wheelPoint[3]{1, 0, 3}, wheelLoad = 10, wheelNormal[3]{0, 1, 0};
    float wheelVelocity[3]{}, wheelRolling[3]{0, 0, 1}, wheelForce[3]{};
    float wheelSpring = 20, wheelStiffness = 80, wheelLength = .4f, wheelCompression = .25f;
    int wheelType = 3, wheelRow = 0, wheelMaterial = 0;
    float wheelSlip = .2f;
    unsigned wheelFlags = 8;
};
struct Vehicle {
    int reserved = 0;
    float vehPos[3]{1, 2, 3}, vehCentre[3]{1, 2, 3}, vehTurn[3]{}, vehMass = 1038, vehVelocity[3]{4, 0, 0};
    float vehSpeed = 4, vehRps = 35, vehRpsMax = 96;
    bool vehEngineOn = true;
    float vehFuel = 28, vehFuelTank = 53, vehEngineHealth = 50, vehEngineHealthMax = 100;
    float vehSteerMax = .6f, vehSteerWanted = -.4f, vehSteer = -.3f, vehSteerLinearity = 1;
    bool vehDirect = false;
    int vehGear = 3, vehEffective = 2, vehGearMax = 5;
    float vehClutch = .25f, vehAxes[9]{0,0,1,1,0,0,0,1,0};
    unsigned vehFlags = 1;
    float vehStep = .012f, vehStepMax = .028f;
    Wheel **vehWheels = nullptr;
    int vehWheelCount = 0;
};
struct Actor {
    int type;
    const char *name;
    float matrix[16]{};
    float hp = 90, max = 150;
    bool alive = true;
    Actor *car = nullptr;
    float fall = 3.0f;
    float local[16]{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    float rotation[4]{1,0,0,0}, scale[3]{1,1,1};
    unsigned flags = 0x13d, updates = 0;
    Item slots[12]{};
    int action = 3;
    Vehicle vehicle{};
};
const MmlEngineCars carLayout{
    sizeof(MmlEngineCars), offsetof(Actor, vehicle),
    offsetof(Vehicle, vehPos), offsetof(Vehicle, vehCentre),
    offsetof(Vehicle, vehTurn), offsetof(Vehicle, vehMass),
    offsetof(Vehicle, vehVelocity), offsetof(Vehicle, vehSpeed),
    offsetof(Vehicle, vehRps), offsetof(Vehicle, vehRpsMax),
    offsetof(Vehicle, vehEngineOn), offsetof(Vehicle, vehFuel),
    offsetof(Vehicle, vehFuelTank), offsetof(Vehicle, vehEngineHealth),
    offsetof(Vehicle, vehEngineHealthMax), offsetof(Vehicle, vehSteerMax),
    offsetof(Vehicle, vehSteerWanted), offsetof(Vehicle, vehSteer),
    offsetof(Vehicle, vehSteerLinearity), offsetof(Vehicle, vehDirect),
    offsetof(Vehicle, vehGear), offsetof(Vehicle, vehEffective),
    offsetof(Vehicle, vehGearMax), offsetof(Vehicle, vehClutch),
    offsetof(Vehicle, vehAxes), offsetof(Vehicle, vehFlags),
    offsetof(Vehicle, vehStep), offsetof(Vehicle, vehStepMax),
    offsetof(Vehicle, vehWheels), offsetof(Vehicle, vehWheelCount),
    offsetof(Wheel, wheelFrame), offsetof(Wheel, wheelPoint),
    offsetof(Wheel, wheelLoad), offsetof(Wheel, wheelNormal),
    offsetof(Wheel, wheelVelocity), offsetof(Wheel, wheelRolling),
    offsetof(Wheel, wheelForce), offsetof(Wheel, wheelSpring),
    offsetof(Wheel, wheelStiffness), offsetof(Wheel, wheelLength),
    offsetof(Wheel, wheelCompression), offsetof(Wheel, wheelType),
    offsetof(Wheel, wheelRow), offsetof(Wheel, wheelMaterial),
    offsetof(Wheel, wheelSlip), offsetof(Wheel, wheelFlags),
    [](int type, int row) { return type == 3 && row == 0 ? 21 : -1; }
};
Actor oldPlayer{2, "previous"}, cutscene{2, "cutscene"}, npc{27, "merchant"}, car{4, "taxi"}, current{2, "Tommy"};
Actor parked{4, "parked"}, inactive{4, "pool"}, last{4, "radar"};
void *all[] = {&oldPlayer, &car, &npc, nullptr, &cutscene, &parked, &inactive, &last};
void *mission[] = {&oldPlayer, &npc, nullptr};
void *temporary[] = {&npc, &cutscene, &oldPlayer};
struct CarSlot { bool active; Actor *car; };
CarSlot on{true, &parked}, off{false, &inactive}, empty{true, nullptr};
void *traffic[] = {&on, nullptr, &off, &empty, &on};
int cash = 100;
unsigned hud;
void *selected = &oldPlayer;

Actor anchor{5, "anchor"}, pelvis{5, "hip"}, thigh{5, "l_thigh"}, upper{5, "r_arm"},
      elbow{5, "r_elbow"}, neck{5, "neck"};
Actor sun{2, "sun"}, sky{2, "sky"}, ambient{2, "ambient"}, glow{1, "glow"};
Actor *lamps[] = {&sun, &sky, &ambient, &glow};
Actor *joints[] = {&anchor, &pelvis, &thigh, &upper, &elbow, &neck};
MmlEngineFrames frames{
    sizeof(MmlEngineFrames),
    [](void *f, MmlEngineFrame *d) -> int {
        auto *a = static_cast<Actor *>(f);
        bool valid = a == &current || a == &car;
        for (auto *j : joints) if (a == j) valid = true;
        for (auto *lamp : lamps) if (a == lamp) valid = true;
        if (!valid) return 0;
        *d = {a->local, a->rotation, a->scale, &a->flags, a == &car ? 9u : 5u};
        return 1;
    },
    [](void *f, const char *name) -> void * {
        if (f == &current)
            for (auto *j : joints) if (strcmp(j->name, name) == 0) return j;
        return nullptr;
    },
    [](void *f, MmlEngineVisit visit, void *ctx) {
        for (auto *j : joints) if (j->car == f && visit(j, ctx) != 1) break;
    },
    [](void *f) {
        ++static_cast<Actor *>(f)->updates;
        if (f == &current) for (auto *j : joints) {
            std::memcpy(j->matrix + 12, j->local + 12, 12);
            j->flags = (j->flags & 1) | 0x13c;
        }
    },
    [](void *f, int enabled) {
        auto &flags = static_cast<Actor *>(f)->flags;
        flags = (flags & ~1u) | (enabled != 0);
    },
    [](float *q, const float *mat) { q[0] = mat[0]; q[1] = q[2] = q[3] = 0; }
};

// Deliberately use offsets different from both executables.
struct Camera {
    void *head;
    float matrix[16];
    unsigned flags, serial;
    float p[0x2a8 / 4];
    void *sector;
    unsigned tail[72];
};
inline Camera cam{};
inline int region;
inline unsigned updated, invalidated, lenses;
inline void *activeScene;
inline bool held, unrelated;
inline MmlEngineCamera camera{
    sizeof(MmlEngineCamera), offsetof(Camera, matrix), offsetof(Camera, flags), offsetof(Camera, serial),
    offsetof(Camera, p), sizeof(Camera), offsetof(Camera, sector),
    [](void *s) -> void * { activeScene = s; return &cam; },
    [](void *, float fov, float aspect, float n, float f) {
        ++lenses;
        cam.p[0] = fov;
        cam.p[1] = n;
        cam.p[2] = f;
        cam.p[3] = aspect;
        if (n == 1.25f) RaiseException(0xe0310001, 0, 0, nullptr);
    },
    [](void *) {
        ++updated;
        auto *eye = cam.matrix + 12;
        held = mml_engine_sector(activeScene, eye) == &region;
        unrelated = mml_engine_sector(&region, eye) || mml_engine_sector(activeScene, eye + 1);
        cam.sector = nullptr;
        cam.tail[71] = 9;
    },
    [] { ++invalidated; }
};
MmlEngineInventory inventory{
    sizeof(MmlEngineInventory),
    [](const void **base) -> unsigned { *base = defs; return _countof(defs); },
    [](void *p, int n, MmlEngineSlot *v) -> int {
        auto &slot = static_cast<Actor *>(p)->slots[n];
        if (!slot.id) return 0;
        *v = {slot.id, &slot.loaded, &slot.reserve};
        return 1;
    },
    [](void *p, int id, int loaded, int reserve, int give) -> int {
        auto &slot = static_cast<Actor *>(p)->slots[id == 2 ? 6 : id == 4 ? 10 : 0];
        if (give ? !!slot.id : slot.id != unsigned(id)) return 0;
        slot = give ? Item{unsigned(id), loaded, reserve} : Item{};
        return 1;
    }
};
MmlEngineCombat combat{
    sizeof(MmlEngineCombat),
    [](const MmlEngineHit *raw) {
        auto event = *raw;
        auto *person = static_cast<Actor *>(event.human);
        int state = mml_engine_human_hit(&event, 0);
        if (state < 0) return;
        person->hp -= event.damage;
        if (person->hp <= 0) { person->hp = 0; person->alive = false; }
        if (state) mml_engine_human_hit(&event, 1);
    }, 1
};
void *rooms[] = {&region, &cash};
MmlEngineLight data[] = {
    {3, 2, {1, .8f, .4f}, {1, 2}, {}, rooms, 1},
    {4, 1, {1, 1, 1}, {}, {}, rooms + 1, 1},
    {4, 1, {.2f, .3f, .4f}, {}, {}, rooms, 1}
};
bool detached = false;
MmlEngineLights lights{
    sizeof(MmlEngineLights),
    [](void *s, MmlEngineVisit visit, void *ctx, int flares) {
        if (s != &region) return;
        for (auto *lamp : lamps) {
            if ((!flares && lamp == &glow) || (detached && lamp == &sky)) continue;
            if (visit(lamp, ctx) != 0) break;
        }
    },
    [](void *f, MmlEngineLight *out) -> int {
        if (f == &glow) return MML_ENGINE_SKY_FLARE;
        for (int i = 0; i < 3; ++i) if (f == lamps[i]) {
            if (out) *out = data[i];
            return MML_ENGINE_LIGHT;
        }
        return 0;
    },
    [](void *f, const float *color, const float *power, const float *range, int turnOn) {
        for (int i = 0; i < 3; ++i) if (f == lamps[i]) {
            if (color) std::memcpy(data[i].color, color, 12);
            if (power) data[i].power = *power;
            if (range) std::memcpy(data[i].range, range, 8);
            if (turnOn >= 0) lamps[i]->flags = (lamps[i]->flags & ~1u) | unsigned(turnOn != 0);
        }
    }
};
MmlEngineWorld bindings{
    sizeof(MmlEngineWorld),
    []() -> void * { return &cash; },
    [](void *game) { return game == &cash ? selected : nullptr; },
    [](void *const **p) -> unsigned { *p = all; return _countof(all); },
    [](void *a) { return static_cast<Actor *>(a)->type; },
    [](void *a) { return a; },
    [](void *a) { return static_cast<Actor *>(a)->name; },
    [](void *a) -> const float * { return static_cast<Actor *>(a)->matrix; },
    [](void *a) -> int { return static_cast<Actor *>(a)->alive; },
    [](void *a) -> void * { return static_cast<Actor *>(a)->car; },
    [](void *a, float *max) {
        auto &actor = *static_cast<Actor *>(a);
        *max = actor.max;
        return actor.hp;
    },
    [](void *a, float value, unsigned percent) {
        static_cast<Actor *>(a)->hp = value;
        if (percent) hud = percent;
    },
    [](void *p, int *shown) {
        *shown = 1;
        return *static_cast<int *>(p);
    },
    [](void *p, int value) { *static_cast<int *>(p) = value; },
    []() -> void * { return selected == &current ? &region : nullptr; },
    [](void *, float *p, float *d) { p[0] = 2; d[2] = 1; },
    [](void *f) -> void * { return static_cast<Actor *>(f)->car; },
    [](void *h, int track, MmlEngineMotion *out) {
        out->state = static_cast<Actor *>(h)->action;
        out->clip = 17;
        out->fall = static_cast<Actor *>(h)->fall;
        out->previous[0] = 4;
        out->ramp = 0.5f;
        if (track) { out->time_ms = 115; out->length_ms = 250; }
    },
    [](void *h) { static_cast<Actor *>(h)->fall = 0; },
    [](unsigned group, void *const **p) -> unsigned {
        if (group == MML_ENGINE_MISSION_ACTORS) { *p = mission; return _countof(mission); }
        if (group == MML_ENGINE_TEMPORARY_ACTORS) { *p = temporary; return _countof(temporary); }
        *p = traffic; return _countof(traffic);
    },
    [](void *e) -> void * {
        const auto *slot = static_cast<CarSlot *>(e);
        return slot->active ? slot->car : nullptr;
    },
    []() -> void * { return &last; },
    &frames, &camera, &inventory, &combat,
    [](void *f) { return f == &car ? "Models\\port-test.i3d" : nullptr; }, &lights
};
bool bind() {
    static Wheel tires[3];
    static Wheel *wheels[] = {tires, tires + 1, tires + 2};
    for (auto &t : tires) t.wheelFrame = &car;
    tires[1].wheelMaterial = 11;
    tires[2].wheelFlags |= 0x40000000u;
    car.vehicle.vehWheelCount = 3;
    car.vehicle.vehWheels = wheels;
    bindings.cars = &carLayout;
    auto bad = bindings;
    bad.size -= 1;
    if (mml_engine_bind_world(&bad) || mml_engine_bind_world(nullptr)) return false;
    bad = bindings;
    bad.set_money = nullptr;
    return !mml_engine_bind_world(&bad) && mml_engine_bind_world(&bindings) && !mml_engine_bind_world(&bindings);
}
void second() {
    cam.matrix[0] = cam.matrix[5] = cam.matrix[10] = cam.matrix[15] = 1;
    cam.p[0] = 1.1f; cam.p[1] = 0.1f; cam.p[2] = 500.f;
    cam.p[0x64 / 4] = 1.f; cam.p[0x64 / 4 + 5] = 2.f;
    cam.serial = 42; cam.flags = 0x121; cam.sector = &region;
    selected = all[0] = mission[0] = &current;
    sun.matrix[9] = -2;
    glow.matrix[12] = 3;
    glow.matrix[14] = 4;
    parked.matrix[12] = 3;
    last.matrix[12] = -7;
    current.matrix[0] = current.matrix[5] = current.matrix[10] = current.matrix[15] = 1.0f;
    current.matrix[12] = 12.5f;
    current.matrix[13] = -3;
    current.matrix[14] = 8;
    current.car = &car;
    anchor.car = &current;
    pelvis.car = &anchor;
    thigh.car = upper.car = neck.car = &pelvis;
    elbow.car = &upper;
    for (auto *j : joints) std::memcpy(j->matrix, j->local, sizeof j->matrix);
    neck.matrix[13] = neck.local[13] = 1.7f;
    car.matrix[2] = car.matrix[5] = 2;
    car.matrix[8] = -2;
    car.matrix[12] = 4;
    car.matrix[13] = 2;
    car.matrix[14] = 10;
    car.matrix[15] = 1;
    npc.hp = 0;
    npc.alive = false;
}
bool landAndDrive() {
    MmlEngineEffect shot{MML_EFFECT_SHOT, &current, {4,5,6}, {1,2,3}, 100, 0, 8};
    MmlEngineEffect blast{MML_EFFECT_EXPLOSION, &car, {8,9,10}, {}, 250, 9};
    MmlEngineEffect exploded{MML_EFFECT_CAR_EXPLODED, &car};
    if (!mml_engine_effect(&shot) || !mml_engine_effect(&blast) || !mml_engine_effect(&exploded)) return false;
    cutscene.action = 3;
    cutscene.matrix[13] = 5;
    cutscene.fall = 9;
    if (!mml_engine_tick(0.01)) return false;
    cutscene.matrix[13] = 1;
    cutscene.fall = 0;
    cutscene.action = 0;
    if (!mml_engine_tick(0.01)) return false;
    cutscene.car = &car;
    if (!mml_engine_tick(0.01)) return false;
    cutscene.car = nullptr;
    cutscene.alive = false;
    if (!mml_engine_tick(0.01) || !mml_engine_tick(0.01)) return false;
    cutscene.alive = true;
    return true;
}
} // namespace scene
