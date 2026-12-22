// What happens in the game, as events (mml.h MML_EVENT_SHOT and the others; docs/MODDING.md "What happens").
//
// - SHOT: C_game::NewShoot (game_build.h newShoot), where every weapon's shot goes into the game's shot queue: the
//   shooter, where from, the direction, the damage, how many pellets. The game resolves it after (what it strikes
//   comes as HUMAN_HIT for people, BULLET_HIT for the rest).
// - BULLET_HIT: NewShoot finds the static world's impact at once (testLine) and keeps it in the bullet's record in
//   the shot queue (game.h kGameShots); the bullets' tick (C_game::TickShoot) moves each bullet and asks collRayTest
//   (its call returns to bulletRay) for the moving objects on the frame's stretch. What that returns struck, unless
//   it is a person (the game then tests his parts and hits him or lets the bullet go on: HUMAN_HIT, PEDESTRIAN_HIT
//   tell it) or the shooter; with nothing moving on the way, a bullet come to its static impact struck there (the
//   tick's own test). The record is the one now at the stretch's end: its shooter, damage, direction, impact.
// - EXPLOSION: C_game::NewExplosion (newExplosion): grenades, cars, the scripts' explosions: the source, where, the
//   radius and the damage.
// - CAR_EXPLODED: C_car::CarExplosion (carExplosion), the car.
// - CAR_CRASH: C_car::Was_Collision (carCrash), each contact of a car's body or wheels with the world or another car
//   (each car of the two gets its own); a car pressed on a wall touches it every frame, so only contacts that change
//   the car's speed by 1 m/s or more are told (the game's own sparks begin at 5, its debris at 6).
// - HUMAN_DIED, VEHICLE_ENTERED, VEHICLE_LEFT, HUMAN_FELL, ITEM_GAINED, ITEM_LOST: every frame each person the host
//   knows (humans.cpp) is looked at: his alive flag (+0x5D) going out is a death however it came (a hit, a fall, the
//   water, a script's human_death), with the last who hit him in the 3 s before as the killer; the vehicle he uses
//   (+0x98) changing is an entry or a leaving; his state leaving 3 (the air) is a landing, with the fall's fastest
//   speed and its height from the highest point; his inventory's items (by id: their count, their rounds) changing is
//   an item gained or lost (moved between his slots is no change, rounds spent are not told). MONEY_CHANGED: the
//   freeride's money (C_game +0x3640) the same way. Read, not hooked: every way into a car, out of life or into the
//   inventory is seen alike, a frame late at most.
#include "host.h"
#include "bullet_events.h"
#include "combat_events.h"
#include <intrin.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <vector>
#include "mml/game/game_build.h"
#include "mml/game/game.h"

namespace host {
namespace {

using NewShootFn = char(__fastcall *)(void *game, void *edx, void *actor, MmlVec3 pos, MmlVec3 dir, float damage, int particle,
                                      void *frame, int shots);
using NewExplosionFn = void(__fastcall *)(void *game, void *edx, void *source, MmlVec3 *pos, float radius, float damage, bool world,
                                          bool large, bool smoke, int sound);
using CarExplosionFn = char(__fastcall *)(void *car, void *edx, uint32_t flags);
using RayFn = void *(__fastcall *)(void *coll, void *edx, const V3 *from, const V3 *delta, V3 *hit, V3 *normal, int flag);
using CarCrashFn = char(__fastcall *)(void *car, const V3 *impulse, const V3 *a3, const V3 *pos, float a5, const V3 *a6, void *struck,
                                      const uint32_t *prim, int a9);
NewShootFn oNewShoot;
NewExplosionFn oNewExplosion;
CarExplosionFn oCarExplosion;
RayFn oRay;
CarCrashFn oCarCrash;
bool g_hooked, g_rayHooked, g_crashHooked;
uintptr_t g_bulletRay;

constexpr float kCrashSpeed = 1.0f;   // m/s: the least change of a car's speed told as CAR_CRASH

MmlEvent Ev(MmlEventType type) {
    MmlEvent ev{};
    ev.size = sizeof ev;
    ev.type = type;
    return ev;
}

char __fastcall hkNewShoot(void *game, void *edx, void *actor, MmlVec3 pos, MmlVec3 dir, float damage, int particle, void *frame, int shots) {
    char r = oNewShoot(game, edx, actor, pos, dir, damage, particle, frame, shots);
    ShotEvent(actor, pos, dir, damage, shots);
    return r;
}
void __fastcall hkNewExplosion(void *game, void *edx, void *source, MmlVec3 *pos, float radius, float damage, bool world, bool large,
                               bool smoke, int sound) {
    oNewExplosion(game, edx, source, pos, radius, damage, world, large, smoke, sound);
    ExplosionEvent(source, pos ? *pos : MmlVec3{}, radius, damage);
}
char __fastcall hkCarExplosion(void *car, void *edx, uint32_t flags) {
    char r = oCarExplosion(car, edx, flags);
    CarExplodedEvent(car);
    return r;
}

// The last static impact told: the tick may test a bullet's stretch again in the same frame (after a person it
// passed), and its record is gone once its impact is made.
V3 g_toldFrom{};
void *g_toldShooter;

// After a bullet's stretch was tested (collRayTest gave `prim`, or null): what it struck and whose bullet, or false
// (nothing; a person, whose hit the game tells; the shooter; a fault).
bool ReadBullet(const uint32_t *prim, const V3 &from, const V3 &delta, const V3 &at, const V3 &n, MmlBulletHit *b) {
    __try {
        const game::ExeBuild &x = game::Exe();
        void *owner = prim && (prim[0] & 0xC0) == 0x40 ? game::at<void *>(const_cast<uint32_t *>(prim), 0x44) : nullptr;
        if (owner) {
            int t = game::at<int>(owner, game::kActorType);
            if (t == 2 || t == 27) return false;                                              // a person's parts: HUMAN_HIT
            if (x.pedSystemVtable && game::at<uintptr_t>(owner, 0) == x.pedSystemVtable) return false;   // PEDESTRIAN_HIT
        }
        // the bullet's record: the one now at the stretch's end
        V3 end = from + delta;
        uint8_t *rec = nullptr;
        float best = 0.01f;
        if (void *g = game::Game()) {
            uint8_t *r0 = game::at<uint8_t *>(g, game::kGameShots), *r1 = game::at<uint8_t *>(g, game::kGameShots + 4);
            if (r0 && r1 > r0 && (r1 - r0) / game::kShotSize < 4096)
                for (uint8_t *r = r0; r + game::kShotSize <= r1; r += game::kShotSize) {
                    V3 d = game::at<V3>(r, game::kShotNow) - end;
                    float d2 = Dot(d, d);
                    if (d2 < best) { best = d2; rec = r; }
                }
        }
        void *shooter = rec ? game::at<void *>(rec, game::kShotShooter) : nullptr;
        float damage = rec ? game::at<float>(rec, game::kShotDamage) : 0.0f;
        V3 way = rec ? game::at<V3>(rec, game::kShotWay) : delta;
        V3 dir = way;
        float l = std::sqrt(Dot(dir, dir));
        if (l > 1e-6f) dir = dir * (1.0f / l);
        if (prim) {
            if (owner && owner == shooter) return false;   // (the game passes over the shooter's own objects)
            *b = MmlBulletHit{shooter, {at.x, at.y, at.z}, {n.x, n.y, n.z}, {dir.x, dir.y, dir.z}, damage, owner, prim[0], prim};
            return true;
        }
        // nothing moving on the way: the static impact, when the bullet has come to it (the tick's own test)
        if (!rec || !game::at<uint8_t>(rec, game::kShotHits)) return false;
        V3 start = game::at<V3>(rec, game::kShotFrom), gone = game::at<V3>(rec, game::kShotNow) - start;
        if (Dot(gone, gone) + 1.0f < Dot(way, way)) return false;
        if (shooter == g_toldShooter && start.x == g_toldFrom.x && start.y == g_toldFrom.y && start.z == g_toldFrom.z) return false;
        g_toldFrom = start;
        g_toldShooter = shooter;
        const uint32_t *sp = game::at<const uint32_t *>(rec, game::kShotPrim);
        uint32_t flags = sp ? sp[0] : static_cast<uint32_t>(game::at<uint8_t>(rec, game::kShotSurface)) << 24;
        V3 hp = game::at<V3>(rec, game::kShotHitPos), hn = game::at<V3>(rec, game::kShotHitNormal);
        *b = MmlBulletHit{shooter, {hp.x, hp.y, hp.z}, {hn.x, hn.y, hn.z}, {dir.x, dir.y, dir.z}, damage, nullptr, flags, sp};
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void *__fastcall hkRay(void *coll, void *edx, const V3 *from, const V3 *delta, V3 *hit, V3 *normal, int flag) {
    void *r = oRay(coll, edx, from, delta, hit, normal, flag);
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) == g_bulletRay) ReportBulletRay(r, from, delta, hit, normal);
    return r;
}

bool ReadCrash(void *car, const V3 *impulse, const V3 *pos, const uint32_t *prim, float threshold, MmlCarCrash *c) {
    __try {
        const game::ExeBuild &x = game::Exe();
        float mass = game::at<float>(car, x.vehicle + x.vehMass);
        float j = std::sqrt(Dot(*impulse, *impulse));
        if (!(mass > 0) || !std::isfinite(mass) || !std::isfinite(j / mass) || j / mass < threshold) return false;
        *c = MmlCarCrash{{pos->x, pos->y, pos->z}, {impulse->x, impulse->y, impulse->z}, j / mass, prim ? prim[0] : 0u};
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

char __fastcall hkCarCrash(void *car, const V3 *impulse, const V3 *a3, const V3 *pos, float a5, const V3 *a6, void *struck,
                           const uint32_t *prim, int a9) {
    char r = oCarCrash(car, impulse, a3, pos, a5, a6, struck, prim, a9);
    MmlCarCrash c{};
    bool trace = CarTraceWantsContact(car);
    const bool observe = VehicleSubscribers(MML_EVENT_VEHICLE_CONTACT) && GetCurrentThreadId() == MainThread()
                         && car == game::PlayerCar();
    const float minimum = observe ? 0.0f : (trace ? 0.25f : kCrashSpeed);
    if (!impulse || !pos || !ReadCrash(car, impulse, pos, prim, minimum, &c)) return r;
    if (trace && c.speed >= 0.25f) CarTraceContact(c, struck, _ReturnAddress());
    if (observe) {
        MmlEvent ev = Ev(MML_EVENT_VEHICLE_CONTACT);
        ev.actor = car;
        ev.other = struck;
        ev.crash = &c;
        DispatchVehicleSample(ev);
    }
    if (c.speed >= kCrashSpeed) {
        MmlEvent ev = Ev(MML_EVENT_CAR_CRASH);
        ev.actor = car;
        ev.other = struck;
        ev.crash = &c;
        Dispatch(ev);
    }
    return r;
}

struct State { bool ok; bool alive; void *vehicle; int state; float fall; float y; };
State ReadState(void *h) {
    State s{};
    __try {
        s.alive = game::at<uint8_t>(h, game::kActorAlive) != 0;
        s.vehicle = game::at<void *>(h, game::kHumanVehicle);
        int st = game::Exe().humanState;
        s.state = st ? game::at<int>(h, st) : 0;
        s.fall = game::at<float>(h, game::kHumanFallSpeed);
        s.y = game::ActorWorldPos(h).y;
        s.ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s.ok = false;
    }
    return s;
}

} // namespace

void ReportBulletRay(const void *primitive, const V3 *from, const V3 *delta, const V3 *hit, const V3 *normal) {
    if (!from || !delta || !hit || !normal) return;
    MmlBulletHit b{};
    if (!ReadBullet(static_cast<const uint32_t *>(primitive), *from, *delta, *hit, *normal, &b)) return;
    MmlEvent ev = Ev(MML_EVENT_BULLET_HIT);
    ev.actor = b.shooter;
    ev.bullet = &b;
    Dispatch(ev);
}

bool VehicleContactAvailable() { return g_crashHooked; }

void HappenInit() {
    if (g_hooked || !game::g_exe) return;
    const game::ExeBuild &x = game::Exe();
    if (!x.newShoot || !x.newExplosion || !x.carExplosion) return;
    std::string err;
    bool ok = HookAdd(nullptr, x.newShoot, reinterpret_cast<void *>(&hkNewShoot), reinterpret_cast<void **>(&oNewShoot), &err) &&
              HookAdd(nullptr, x.newExplosion, reinterpret_cast<void *>(&hkNewExplosion), reinterpret_cast<void **>(&oNewExplosion), &err) &&
              HookAdd(nullptr, x.carExplosion, reinterpret_cast<void *>(&hkCarExplosion), reinterpret_cast<void **>(&oCarExplosion), &err);
    if (!ok) { HWARN("happen: the shots', explosions' hooks: %s (those events are not sent)", err.c_str()); return; }
    g_hooked = true;
    if (x.collRayTest && x.bulletRay) {
        g_bulletRay = x.bulletRay;
        g_rayHooked = HookAdd(nullptr, x.collRayTest, reinterpret_cast<void *>(&hkRay), reinterpret_cast<void **>(&oRay), &err);
        if (!g_rayHooked) HWARN("happen: the bullets' ray: %s (no BULLET_HIT)", err.c_str());
    }
    if (x.carCrash) {
        g_crashHooked = HookAdd(nullptr, x.carCrash, reinterpret_cast<void *>(&hkCarCrash), reinterpret_cast<void **>(&oCarCrash), &err);
        if (!g_crashHooked) HWARN("happen: the cars' crashes: %s (no CAR_CRASH)", err.c_str());
    }
}

static_assert(game::kHumanStateAir == MML_HUMAN_STATE_AIR);
#include "state_events.inc"

} // namespace host
