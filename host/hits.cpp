// What strikes people, before the game's reaction (mml.h hit_filter, human_hit; docs/MODDING.md "Hits before the
// game").
//
// Every hit a person takes passes the mods' filters before the game reacts to it: C_human::Hit (game_hooks.cpp
// hkHumanHit: bullets, explosions, cars, falls, the scripts), the traffic pedestrians' Hit (anims.cpp hkPedHit: pedHit,
// thiscall(element, type, dir, part, attacker, float damage): the traffic generator's fire and explosions, pedCarHit,
// the bullets), and before that, for a bullet, the pedestrian system's own Hit (game_build.h pedBulletHit, the vtable
// +0x7C of every pedestrian's collision object's owner, thiscall(system, type, dir, from, pos, float damage, attacker,
// ?, model frame) ret 0x20): it finds the element by the model struck and wakes it (pedWake: a dead one would cry out at
// its next tick) before it calls pedHit, so the bullet is filtered there, once, and pedHit's own filter is passed by
// while it runs. For a dead element 1.2's goes no further (1.0's calls pedHit, which returns at once): the host tells
// the bullet as PEDESTRIAN_HIT itself then, so a bullet on a corpse is told in both builds. The filters run in the order they were set; each sees the hit (MmlHumanHit) and may change its
// type, dir, pos, damage, attacker and part, which the game then gets; the first that returns MML_HIT_TAKEN ends it:
// the game's Hit does not run (a corpse's hit is the mod's own), and HUMAN_HIT or PEDESTRIAN_HIT tells it with `taken`.
// A filter that faults counts as MML_HIT_GAME. A hit a filter's own code makes (human_hit inside the filter) passes the
// filters by.
//
// human_hit calls the game's own Hit: a C_human's through his vtable +0x7C (C_human::Hit in both builds, a player's
// override first), a pedestrian's pedHit. mafia-ragdoll's knock-down by a body is the game's car hit with no car and no
// damage: a C_human's type 8 with the relative velocity as dir (over 3 m/s: he falls), a pedestrian's type 5 with a
// strength (the damage) over 16 (0x624078 in 1.2: the full knockdown; no car: no health taken).
//
// The bridge has a filter of its own, after the mods': hits.take takes the hits of a person (or everyone's) for a time,
// so an agent tests what a mod's filter would do without one.
//
// Bullets on a mod's shapes (bullet_shape). The bullets' tick (bulletsTick) moves each bullet a stretch a tick and asks
// the collision world what the stretch meets (collRayTest, thiscall(g_collision, from, delta, out hit, out normal,
// int) -> primitive, its +0x44 the owner; game_build.h bulletRay its call's return), with the objects it has gone
// through already in the world's exclusion list (g_collision +0x2B8 the array, +0x2BC the count, both builds:
// DynSetNextCollOwnerMult). Registered capsules replace a dead person's native bullet volumes, some of which
// may still be in the moving grid. For living actors the capsules supplement the native test. The nearest
// valid hit supplies its point, normal and native collision object, so the game still handles the shot and Hit.
// `shape` identifies the selected capsule. A dead C_human's hit skips the native part and terminal-distance
// gates once that capsule has won. Native obstacles and the end of the flight still bound the ray.
// The original exclusion list prevents repeat hits as the bullet continues through the scene.
//
// Bridge methods (game thread): human.hit {actor | pedestrian, type, dir, pos, damage, attacker, part}, hits.take
// {actor | pedestrian | all, ms, clear}, hits.shape {actor | pedestrian, capsules, clear}, hits.state.
#include "host.h"
#include "bullet_events.h"
#include "body_collision.h"
#include <intrin.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include "json.hpp"
#include "mml/game/game_build.h"
#include "mml/game/game.h"

using json = nlohmann::json;

namespace host {
#include "hit_filters.inc"
namespace {

constexpr int kVtHit = 0x7C;

const game::ExeBuild &E() { return game::Exe(); }

template <class F> bool Guarded(F &f) {
    __try { f(); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void *g_inBullet;            // the element pedBulletHit filtered, while the game's code under it runs
bool g_bulletToPedHit;       // ... and the game's code went on to pedHit (its PEDESTRIAN_HIT told there)
V3 g_inBulletPos;            // ... and the point the bullet struck (pedHit is given no place: the event tells this one)
bool g_inBulletHasPos;
int g_inBulletShape;
bool g_bulletHooked;
std::string g_bulletWhy = "not tried";

using PedBulletFn = int(__fastcall *)(void *sys, void *edx, int type, V3 *dir, V3 *from, V3 *pos, float damage, void *attacker,
                                      int a7, void *frame);
PedBulletFn oPedBullet;

// ---- bullets on the mods' shapes
constexpr int kExclArray = 0x2B8, kExclCount = 0x2BC, kExclThird = 0x2B0, kObjFlags = 0x08, kObjOwner = 0x44, kPedColl = 0xC4;
bool AliveFlag(void *human);
using BodyUpdate = void(__fastcall *)(void *, void *);
BodyUpdate originalBodyUpdate;
BodyCollisions bodies({
    0x688, 0x690, 0x694, kObjFlags, 0x0C,
    [](void *who) { return game::g_exe && HumanKnown(who); },
    AliveFlag,
    [](void *who, int mode) {
        if (mode == -2) { originalBodyUpdate(who, nullptr); return; }
        using Action = void(__fastcall *)(void *, void *, unsigned);
        const auto &native = game::HumanCollision();
        reinterpret_cast<Action>(mode < 0 ? native.deactivate : native.activate)(
            who, nullptr, mode < 0 ? 0u : static_cast<unsigned>(mode));
    }
});
void __fastcall BodyUpdateGate(void *who, void *edx) {
    if (!bodies.blocks(who)) originalBodyUpdate(who, edx);
}
bool EnsureBodyUpdate() {
    if (originalBodyUpdate) return true;
    if (!game::g_exe) return false;
    const auto at = game::HumanCollision().update;
    constexpr uint8_t expected[] = {0x81,0xec,0x80,0,0,0,0x55,0x8b,0xe9,0x56,0x57,0x8a,0x85,0x94,6,0,0};
    uint8_t actual[sizeof expected]{};
    if (!MemRead(at, actual, sizeof actual) || memcmp(actual, expected, sizeof actual)) return false;
    std::string err;
    return HookAdd(nullptr, at, reinterpret_cast<void *>(&BodyUpdateGate),
                   reinterpret_cast<void **>(&originalBodyUpdate), &err);
}

using RayFn = void *(__fastcall *)(void *coll, void *edx, const V3 *from, const V3 *delta, V3 *hit, V3 *normal, int flag);
RayFn oRay;
bool g_rayHooked;
std::string g_rayWhy = "not needed yet (no shapes)";
using BoneRayFn = int(__fastcall *)(void *, void *, const V3 *, const V3 *, float);
BoneRayFn oBoneRay;
uintptr_t g_boneRayReturn;
bool g_projectilePost;
unsigned BulletCountOffset() { return E().humanCollCount; }
unsigned BulletArrayOffset() { return E().humanColl; }
bool BulletHuman(void *person) { return HumanKnown(person); }
bool BulletAlive(void *person) { return AliveFlag(person); }
bool BulletDead(void *person) {
    uint8_t alive = 1;
    return HumanKnown(person) &&
        MemRead(reinterpret_cast<uintptr_t>(person) + game::kActorAlive, &alive, 1) && !alive;
}
bool BulletPart(void *human, const V3 *from, const V3 *delta, float distanceSq) {
    return oBoneRay(static_cast<uint8_t *>(human) + E().humanParts, nullptr, from, delta, distanceSq) != 0;
}
} // namespace
#include "projectiles.inc"
namespace {

void *__fastcall hkRay(void *coll, void *edx, const V3 *from, const V3 *delta, V3 *hit, V3 *normal, int flag) {
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) != E().bulletRay) return oRay(coll, edx, from, delta, hit, normal, flag);
    void *r = CastProjectile(coll, edx, from, delta, hit, normal, flag);
    if (!g_projectilePost) ReportBulletRay(r, from, delta, hit, normal);
    return r;
}

bool ResolveProjectile(MmlMidContext *ctx, void *stack, const V3 &from, const V3 &delta, const V3 &nativeHit) {
    if (!g_projectiles) return false;
    void *engine = reinterpret_cast<void *>(ctx->ebp);
    auto begin = reinterpret_cast<uintptr_t>(game::at<void *>(engine, game::kGameShots));
    auto end = reinterpret_cast<uintptr_t>(game::at<void *>(engine, game::kGameShots + 4));
    const unsigned index = game::at<unsigned>(stack, 0x38);
    if (!begin || end <= begin || index >= (end - begin) / game::kShotSize) return false;
    auto *shot = reinterpret_cast<void *>(begin + index * game::kShotSize);
    return ResolveProviders(game::at<void *>(shot, game::kShotShooter), game::at<V3>(shot, game::kShotFrom),
        game::at<float>(shot, game::kShotDamage), from, delta, ctx->eax ? &nativeHit : nullptr,
        game::at<uint8_t>(shot, game::kShotHits) ? &game::at<V3>(shot, game::kShotHitPos) : nullptr,
        [&](const V3 &point, const V3 &way) {
            if (game::at<uintptr_t>(engine, game::kGameShots) != begin ||
                game::at<uintptr_t>(engine, game::kGameShots + 4) != end) return false;
            game::at<V3>(shot, game::kShotWay) = way;
            game::at<V3>(shot, game::kShotNow) = point;
            game::at<void *>(shot, game::kShotPrim) = nullptr;
            game::at<uint8_t>(shot, game::kShotHits) = 0;
            game::at<V3>(stack, 0xBC) = point;
            game::at<float>(stack, 0x14C) = Dot(way, way);
            ctx->eax = 0;
            return true;
        });
}

void ProjectilePost(MmlMidContext *ctx, void *) {
    auto *stack = reinterpret_cast<void *>(ctx->esp);
    const auto &from = game::at<V3>(stack, 0x40), &delta = game::at<V3>(stack, 0x18);
    const auto &hit = game::at<V3>(stack, 0xB0), &normal = game::at<V3>(stack, 0xF4);
    bool consumed = false;
    auto resolve = [&] { consumed = ResolveProjectile(ctx, stack, from, delta, hit); };
    Guarded(resolve);
    if (!consumed) ReportBulletRay(reinterpret_cast<void *>(ctx->eax), &from, &delta, &hit, &normal);
}

// The native final-stretch check discards human hits within 1 m of the endpoint, including hands on the ground.
// Our dead-body hit is already clipped to that endpoint and to the nearest native obstacle. Skip only this branch.
void TerminalHumanHit(MmlMidContext *ctx, void *) {
    if (g_last.authoritative && reinterpret_cast<void *>(ctx->edi) == g_last.person) ctx->eflags |= 0x40; // ZF
}

int __fastcall hkBoneRay(void *skeleton, void *edx, const V3 *from, const V3 *delta, float lengthSq) {
    if (g_last.authoritative && reinterpret_cast<uintptr_t>(_ReturnAddress()) == g_boneRayReturn &&
        skeleton == static_cast<uint8_t *>(g_last.person) + E().humanParts)
        return 1; // Native nonzero gate. The hit event reports the real capsule, not this sentinel.
    return oBoneRay(skeleton, edx, from, delta, lengthSq);
}

bool EnsureRay(std::string *err) {
    if (g_rayHooked) return true;
    if (!game::g_exe || !E().collRayTest || !E().bulletRay || !E().humanColl || !E().humanBoneRayTest) {
        *err = g_rayWhy = "bullets not known for this build";
        return false;
    }
    bool oldBuild = E().bulletRay == 0x5E4CAC;
    uintptr_t terminal = oldBuild ? 0x5E56AF : 0x5A9D5F;
    g_boneRayReturn = oldBuild ? 0x5E5771 : 0x5A9E21;
    uint8_t branch[6]{}, boneCall[5]{};
    int32_t rel = 0;
    if (MemRead(g_boneRayReturn - 5, boneCall, sizeof boneCall)) memcpy(&rel, boneCall + 1, sizeof rel);
    constexpr uint8_t terminalBranch[] = {0x0f, 0x85, 0x81, 0x02, 0, 0};
    if (!MemRead(terminal, branch, sizeof branch) || memcmp(branch, terminalBranch, sizeof branch) != 0 ||
        boneCall[0] != 0xe8 || g_boneRayReturn + rel != E().humanBoneRayTest) {
        *err = g_rayWhy = "the bullet terminal/part call sites do not match";
        return false;
    }
    if (!HookMid(nullptr, terminal, TerminalHumanHit, nullptr, err)) { g_rayWhy = *err; return false; }
    if (!HookAddOuter(E().humanBoneRayTest, reinterpret_cast<void *>(&hkBoneRay), reinterpret_cast<void **>(&oBoneRay), err)) {
        HookRemove(nullptr, terminal);
        g_rayWhy = *err;
        return false;
    }
    g_rayHooked = HookAddOuter(E().collRayTest, reinterpret_cast<void *>(&hkRay), reinterpret_cast<void **>(&oRay), err);
    if (!g_rayHooked) {
        HookRemoveLink(nullptr, E().humanBoneRayTest, reinterpret_cast<void *>(&hkBoneRay));
        HookRemove(nullptr, terminal);
    }
    g_rayWhy = g_rayHooked ? "hooked" : *err;
    return g_rayHooked;
}

bool EnsureProjectileTrace(std::string *error) {
    if (!EnsureRay(error)) return 0;
    if (!g_projectilePost) {
        uint8_t site[8]{};
        int32_t offset = 0;
        if (MemRead(E().bulletRay - 5, site, sizeof site)) memcpy(&offset, site + 1, sizeof offset);
        if (site[0] != 0xE8 || E().bulletRay + offset != E().collRayTest ||
            site[5] != 0x53 || site[6] != 0x53 || site[7] != 0xB9) {
            *error = "native projectile return site differs";
            return 0;
        }
        if (!HookMid(nullptr, E().bulletRay, ProjectilePost, nullptr, error)) return 0;
        g_projectilePost = true;
    }
    return true;
}


int __fastcall hkPedBullet(void *sys, void *edx, int type, V3 *dir, V3 *from, V3 *pos, float damage, void *attacker, int a7,
                           void *frame) {
    void *element = g_inFilter ? nullptr : PedestrianOfFrame(frame);
    if (!element) return oPedBullet(sys, edx, type, dir, from, pos, damage, attacker, a7, frame);
    MmlHumanHit h{};
    h.type = type;
    if (dir) h.dir = {dir->x, dir->y, dir->z};
    if (pos) h.pos = {pos->x, pos->y, pos->z};
    h.damage = damage;
    h.attacker = attacker;
    h.was_alive = h.alive = PedestrianHealth(element) > 0;
    h.shape = HitsShapeOf(element, &h);
    auto tell = [&] {
        MmlEvent ev{};
        ev.size = sizeof ev;
        ev.type = MML_EVENT_PEDESTRIAN_HIT;
        ev.actor = element;
        ev.other = frame;
        ev.hit = &h;
        Dispatch(ev);
    };
    if (HitsFilter(element, 1, &h)) {
        tell();
        return 1;
    }
    V3 d{h.dir.x, h.dir.y, h.dir.z}, at{h.pos.x, h.pos.y, h.pos.z};
    g_inBullet = element;
    g_bulletToPedHit = false;
    g_inBulletHasPos = pos != nullptr;
    g_inBulletPos = at;
    g_inBulletShape = h.shape;
    int r = oPedBullet(sys, edx, h.type, dir ? &d : nullptr, from, pos ? &at : nullptr, h.damage, h.attacker, a7, frame);
    g_inBullet = nullptr;
    // 1.2's system Hit goes no further for a dead element (1.0's calls pedHit, which returns at once): the bullet is
    // told all the same, so both builds tell a bullet on a corpse
    if (!g_bulletToPedHit) {
        h.alive = PedestrianHealth(element) > 0;
        tell();
    }
    return r;
}

std::string Hex(const void *p) {
    char b[16];
    snprintf(b, sizeof b, "0x%08X", static_cast<unsigned>(reinterpret_cast<uintptr_t>(p)));
    return b;
}

bool AliveFlag(void *human) {
    uint8_t a = 0;
    auto f = [&] { a = game::at<uint8_t>(human, game::kActorAlive); };
    Guarded(f);
    return a != 0;
}

// whom a bridge call names: `pedestrian` (an element's address: not an actor, no vtable of the game's), else `actor`
bool Person(const json &p, void **out, std::string *err) {
    *out = nullptr;
    if (p.contains("pedestrian")) {
        std::string a = p.value("pedestrian", "");
        char *end = nullptr;
        uintptr_t v = static_cast<uintptr_t>(strtoul(a.c_str(), &end, 16));
        if (a.empty() || (end && *end)) { *err = "pedestrian: an element's address (pedestrians.list)"; return false; }
        if (!PedestrianKnown(reinterpret_cast<void *>(v))) { *err = "pedestrian: " + a + " is not a traffic pedestrian (pedestrians.list)"; return false; }
        *out = reinterpret_cast<void *>(v);
        return true;
    }
    std::string a = p.value("actor", "player");
    if (a == "player") *out = HumanPlayer();
    else if (!ParseActor(a, out, err)) { *err = "actor: " + *err; return false; }
    return true;
}

V3 Vec(const json &j) {
    if (!j.is_array() || j.size() != 3) return {0, 0, 0};
    return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()};
}

} // namespace

void HitsInit() {
    if (!game::g_exe || !E().pedBulletHit) { g_bulletWhy = "not known for this build"; return; }
    std::string err;
    g_bulletHooked = HookAdd(nullptr, E().pedBulletHit, reinterpret_cast<void *>(&hkPedBullet), reinterpret_cast<void **>(&oPedBullet), &err);
    g_bulletWhy = g_bulletHooked ? "hooked" : err;
    if (!g_bulletHooked) HWARN("hits: the pedestrians' bullet Hit is not hooked (a bullet on a pedestrian is filtered in pedHit, after the element woke): %s", err.c_str());
}


bool HitsInPedBullet(void *element, MmlHumanHit *hit) {
    if (!element || element != g_inBullet) return false;
    g_bulletToPedHit = true;
    if (g_inBulletHasPos) hit->pos = {g_inBulletPos.x, g_inBulletPos.y, g_inBulletPos.z};
    hit->shape = g_inBulletShape;
    return true;
}

int BulletShapeSet(MmlMod *mod, void *person, const MmlCapsule *parts, int count, std::string *err) {
    if (!game::g_exe) { *err = "no game"; return 0; }
    return ShapeSet(mod, person, parts, count, err) ? 1 : 0;
}

int HumanCorpseCollision(MmlMod *mod, void *person, bool suppress) {
    if (suppress && (GetCurrentThreadId() != MainThread() || !EnsureBodyUpdate())) return 0;
    return bodies.set(mod, person, suppress);
}

void HitsActorGone(void *actor) {
    bodies.actorGone(actor);
    g_shapes.erase(std::remove_if(g_shapes.begin(), g_shapes.end(), [&](const Shape &s) { return s.person == actor; }), g_shapes.end());
    g_takes.erase(std::remove_if(g_takes.begin(), g_takes.end(), [&](const Take &t) { return t.who == actor; }), g_takes.end());
    if (g_last.person == actor) g_last = {};
}
void HitsMissionClose() {
    bodies.missionGone();
    g_shapes.clear();
    g_takes.clear();
    g_last = {};
    g_repeat = {};
}


int HumanHitCall(void *person, const MmlHumanHit *hit, std::string *err) {
    if (!game::g_exe) { *err = "no game"; return 0; }
    if (!person || !hit) { *err = "no person or no hit"; return 0; }
    V3 dir{hit->dir.x, hit->dir.y, hit->dir.z}, pos{hit->pos.x, hit->pos.y, hit->pos.z}, normal{0, 0, 0};
    bool done = false;
    if (HumanKnown(person)) {
        uint32_t type = 0;
        auto t = [&] { type = game::at<uint32_t>(person, game::kActorType); };
        if (!Guarded(t) || (type != 2 && type != 27)) { *err = "not a person (a C_human) the loader knows"; return 0; }
        using HitFn = int(__fastcall *)(void *, void *, int, V3 *, V3 *, V3 *, float, void *, unsigned, void *);
        auto f = [&] {
            auto fn = reinterpret_cast<HitFn>((*reinterpret_cast<void ***>(person))[kVtHit / 4]);
            fn(person, nullptr, hit->type, &dir, &pos, &normal, hit->damage, hit->attacker, static_cast<unsigned>(hit->part), nullptr);
        };
        done = Guarded(f);
    } else if (PedestrianKnown(person)) {
        if (!E().pedHit) { *err = "the pedestrians' Hit is not known for this build"; return 0; }
        using PedHitFn = void(__fastcall *)(void *, void *, int, V3 *, int, void *, float);
        auto f = [&] { reinterpret_cast<PedHitFn>(E().pedHit)(person, nullptr, hit->type, &dir, hit->part, hit->attacker, hit->damage); };
        done = Guarded(f);
    } else {
        *err = "neither a person (humans_list) nor a traffic pedestrian (pedestrians_list)";
        return 0;
    }
    if (!done) { *err = "the game's Hit faulted"; return 0; }
    g_called++;
    return 1;
}

void HitsModGone(MmlMod *mod) {
    bodies.modGone(mod);
    HitFilterSet(mod, nullptr, nullptr);
    ProjectileRemove(mod);
    g_shapes.erase(std::remove_if(g_shapes.begin(), g_shapes.end(), [&](const Shape &s) { return s.mod == mod; }), g_shapes.end());
}

bool HitsMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (method != "human.hit" && method != "hits.state" && method != "hits.take" && method != "hits.shape") return false;
    *ok = false;
    json p = json::parse(paramsJson.empty() ? "null" : paramsJson, nullptr, false);
    if (!p.is_object()) p = json::object();
    auto dump = [](const json &j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); };
    try {
        if (method == "hits.state") {
            json filters = json::array();
            for (const Filter &f : g_filters) filters.push_back(ModIdOf(f.mod));
            DWORD now = GetTickCount();
            json takes = json::array();
            for (const Take &t : g_takes)
                if (static_cast<int>(t.until - now) > 0)
                    takes.push_back({{"who", t.who ? Hex(t.who) : "everyone"}, {"ms_left", static_cast<int>(t.until - now)}, {"taken", t.taken}});
            json shapes = json::array();
            for (const Shape &s : g_shapes)
                shapes.push_back({{"who", Hex(s.person)}, {"pedestrian", s.pedestrian}, {"mod", ModIdOf(s.mod)}, {"capsules", s.parts.size()},
                                  {"object", ObjectOf(s) != nullptr}});
            json bullets = {{"ray", g_rayWhy}, {"stretches", g_stretches}, {"shape_hits", g_shapeHits}, {"part_misses", g_partMisses},
                            {"native_corpse_skips", g_nativeCorpseSkips},
                            {"excluded", g_excluded}, {"repeats", g_repeats}, {"faults", g_rayFaults}};
            *reply = dump({{"filters", filters}, {"bridge_takes", takes}, {"shapes", shapes}, {"bullets", bullets}, {"seen", g_seen}, {"taken", g_taken}, {"faults", g_faults}, {"human_hit_calls", g_called},
                           {"pedestrian_bullets", g_bulletWhy}});
            *ok = true;
            return true;
        }
        if (method == "hits.take") {   // an agent's test: whom the bridge's filter takes hits from, and for how long
            if (p.value("clear", false)) {
                g_takes.clear();
                *reply = dump({{"cleared", true}});
                *ok = true;
                return true;
            }
            void *t = nullptr;
            std::string e;
            if (!p.value("all", false)) {
                if (!Person(p, &t, &e)) { *reply = "hits.take: " + e; return true; }
                if (!t) { *reply = "hits.take: no such person (no game, or no player)"; return true; }
            }
            int ms = std::min(std::max(p.value("ms", 10000), 1), 600000);
            g_takes.push_back({t, GetTickCount() + static_cast<DWORD>(ms), 0});
            *reply = dump({{"who", t ? Hex(t) : "everyone"}, {"ms", ms}});
            *ok = true;
            return true;
        }
        void *who = nullptr;
        std::string err;
        if (method == "hits.shape") {   // an agent's test: a person's body as capsules for the bullets, as a mod gives one
            if (!Person(p, &who, &err)) { *reply = "hits.shape: " + err; return true; }
            if (!who) { *reply = "hits.shape: no such person (no game, or no player)"; return true; }
            std::vector<MmlCapsule> caps;
            if (!p.value("clear", false))
                for (const json &c : p.value("capsules", json::array())) {
                    if (!c.is_array() || c.size() != 7) { *reply = "hits.shape: each capsule [ax, ay, az, bx, by, bz, radius]"; return true; }
                    MmlCapsule k{};
                    for (int i = 0; i < 3; i++) { k.a[i] = c[i].get<float>(); k.b[i] = c[3 + i].get<float>(); }
                    k.radius = c[6].get<float>();
                    caps.push_back(k);
                }
            if (!ShapeSet(nullptr, who, caps.data(), static_cast<int>(caps.size()), &err)) { *reply = "hits.shape: " + err; return true; }
            *reply = dump({{"who", Hex(who)}, {"capsules", caps.size()}, {"ray", g_rayWhy}});
            *ok = true;
            return true;
        }
        if (!Person(p, &who, &err)) { *reply = "human.hit: " + err; return true; }
        MmlHumanHit h{};
        h.type = p.value("type", 0);
        h.damage = p.value("damage", 0.0f);
        h.part = p.value("part", 0);
        V3 d = Vec(p.value("dir", json::array({0, 0, 0}))), at = Vec(p.value("pos", json::array({0, 0, 0})));
        h.dir = {d.x, d.y, d.z};
        h.pos = {at.x, at.y, at.z};
        if (p.contains("attacker")) {
            std::string at2 = p.value("attacker", "");
            if (at2 == "player") h.attacker = HumanPlayer();
            else if (!ParseActor(at2, &h.attacker, &err)) { *reply = "human.hit: attacker: " + err; return true; }
        }
        MmlPedestrian before{}, after{};
        bool isPed = PedestrianKnown(who);
        bool wasAlive = isPed ? (PedestrianRead(who, &before), before.alive != 0) : AliveFlag(who);
        if (!HumanHitCall(who, &h, &err)) { *reply = "human.hit: " + err; return true; }
        bool alive = isPed ? (PedestrianRead(who, &after), after.alive != 0) : AliveFlag(who);
        json r = {{"who", Hex(who)}, {"pedestrian", isPed}, {"was_alive", wasAlive}, {"alive", alive}};
        if (isPed) r["health"] = after.health;
        *reply = dump(r);
        *ok = true;
    } catch (const json::exception &e) {
        *reply = e.what();
    }
    return true;
}

} // namespace host
