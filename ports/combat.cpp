// The engine supplies a synchronous Hit and lifetime callbacks. The filter
// chain, invulnerability holders, event format and killer tracking are retail's.
#include "scene.h"
#include "services.h"
#include "combat_events.h"
#include "bullets.h"
#include "../host/body_collision.h"
#include <algorithm>
#include <cmath>
#include <memory>

namespace host {
namespace {
using namespace engine;
BodyCollisions bodies;
bool IsPerson(void *h) {
    bool found = false;
    return ready() && attempt([&] {
        found = known(h, false) && (world.type(h) == 2 || world.type(h) == 27);
    }) && found;
}
bool alive(void *h) {
    bool flag = false;
    return attempt([&] { flag = world.alive(h) != 0; }) && flag;
}
bool actor(void *a) {
    bool found = false;
    return attempt([&] { found = known(a, false); }) && found;
}
void copyHit(MmlEngineHit &dest, const MmlHumanHit &h) {
    dest.attacker = h.attacker;
    dest.type = h.type;
    dest.part = h.part;
    memcpy(dest.dir, &h.dir, sizeof dest.dir);
    memcpy(dest.pos, &h.pos, sizeof dest.pos);
    dest.damage = h.damage;
    dest.was_alive = h.was_alive;
}
} // namespace
#include "hit_filters.inc"
#include "invulnerable.inc"
#include "ballistics.inc"

bool EngineBodyCollisionBind(const MmlEngineBodyCollision *api) {
    if (!api || api->size < sizeof *api || !api->proxies || !api->count || !api->enabled ||
        !api->flags || !api->cell || !api->apply || bodies.bound()) return false;
    bodies = BodyCollisions({api->proxies, api->count, api->enabled, api->flags, api->cell, IsPerson, alive, api->apply});
    return true;
}
bool EngineBodyCollisionReady() { return bodies.bound() && engine::world.alive && engine::combatReady(); }
int HumanCorpseCollision(MmlMod *m, void *human, bool suppress) { return bodies.set(m, human, suppress); }
void HitsModGone(MmlMod *m) {
    bodies.modGone(m);
    ProjectileRemove(m);
    std::erase_if(g_shapes, [=](const Shape &s) { return s.mod == m; });
    HitFilterSet(m, nullptr, nullptr);
}
void HitsActorGone(void *a) {
    bodies.actorGone(a);
    std::erase_if(g_shapes, [=](const Shape &s) { return s.person == a; });
    if (g_last.person == a) g_last = {};
    std::erase_if(g_takes, [=](const Take &t) { return t.who == a; });
}
void HitsMissionClose() {
    bodies.missionGone();
    g_shapes.clear();
    pendingShapes.clear();
    g_last = {};
    g_repeat = {};
    g_takes.clear();
}

namespace engine {
bool combatReady() { return world.combat && world.combat->size >= offsetof(MmlEngineCombat, effects) && world.combat->hit; }
bool effectsReady() {
    return world.combat && world.combat->size >= sizeof(*world.combat) && world.combat->effects;
}
int nativeEffect(const MmlEngineEffect &e) {
    switch (e.kind) {
    case MML_EFFECT_SHOT:
        ShotEvent(e.actor, xyz(vector3(e.pos)), xyz(vector3(e.dir)), e.damage, e.count);
        break;
    case MML_EFFECT_EXPLOSION:
        ExplosionEvent(e.actor, xyz(vector3(e.pos)), e.range, e.damage);
        break;
    case MML_EFFECT_CAR_EXPLODED:
        CarExplodedEvent(e.actor);
        break;
    default: return 0;
    }
    return 1;
}
void actorLife(void *a, bool created) {
    if (created) forgetState(a);
    MmlEvent event{};
    event.size = sizeof event;
    event.type = created ? MML_EVENT_HUMAN_CREATED : MML_EVENT_ACTOR_DESTROYED;
    event.actor = a;
    Dispatch(event);
    if (!created) {
        PropsActorGone(a);
        InteractActorGone(a);
        HudActorGone(a);
        ScriptActorGone(a);
        ScaleActorGone(a);
        OrdersActorGone(a);
        AnimsActorGone(a);
        WorldActorGone(a);
        ControlActorGone(a);
        StateActorGone(a);
        HitsActorGone(a);
        CameraFollowGone(a);
        GameCameraActorGone(a);
        forgetActor(a);
        forgetState(a);
    }
}
int nativeHit(MmlEngineHit &record, bool after, bool pedestrian) {
    void *h = record.human;
    if (!after && !pedestrian && StateInvulnerable(h)) return -1;
    MmlHumanHit hit{};
    hit.type = record.type;
    hit.dir = xyz(vector3(record.dir));
    hit.pos = xyz(vector3(record.pos));
    hit.damage = record.damage;
    hit.attacker = record.attacker;
    hit.part = record.part;
    hit.alive = pedestrian ? PedestrianHealth(h) > 0 : alive(h);
    hit.was_alive = after ? record.was_alive : hit.alive;
    hit.shape = impactShape(record, hit, pedestrian, after);
    if (!after) {
        if (!HitsFilter(h, pedestrian ? 1 : 0, &hit)) {
            if (hit.shape) pendingShapes.emplace_back(&record, hit.shape);
            copyHit(record, hit);
            return 1;
        }
    } else if (!pedestrian) HappenHit(h, hit.attacker);
    MmlEvent event{};
    event.size = sizeof event;
    event.type = pedestrian ? MML_EVENT_PEDESTRIAN_HIT : MML_EVENT_HUMAN_HIT;
    if (pedestrian) {
        EngineCountPedHit();
        event.other = EnginePedModel(h);
    }
    event.actor = h;
    event.hit = &hit;
    Dispatch(event);
    return after ? 1 : -1;
}
bool apply(void *person, const MmlHumanHit *hit) {
    if (!hit || !combatReady() || !std::isfinite(hit->damage) ||
        !finite(hit->dir) || !finite(hit->pos) || (hit->attacker && !actor(hit->attacker))) return false;
    if (!IsPerson(person)) {
        if (!EnginePedHit(person, hit)) return false;
        ++g_called;
        return true;
    }
    MmlEngineHit record{};
    record.human = person;
    copyHit(record, *hit);
    if (!attempt([&] { world.combat->hit(&record); })) return false;
    ++g_called;
    return true;
}
void installCombat(MmlHost &api) {
    if (!combatReady()) return;
    api.human_invulnerable = [](MmlMod *m, void *h, int on) -> int {
        std::string err;
        return valid(m) ? StateInvulnerableSet(m, h, on < 0 ? -1 : !!on, &err) : -1;
    };
    api.hit_filter = [](MmlMod *m, MmlHitFilterFn fn, void *user) -> int {
        return GetCurrentThreadId() == MainThread() && ModAlive(m) && HitFilterSet(m, fn, user);
    };
    api.human_hit = [](MmlMod *m, void *h, const MmlHumanHit *hit) -> int { return valid(m) && apply(h, hit); };
}
} // namespace engine

bool HitsMethod(const std::string &method, const std::string &params, std::string *reply, bool *ok) {
    if (method != "human.hit" && method != "human.invulnerable" && method != "hits.state" &&
        method != "hits.take" && method != "hits.shape")
        return false;
    *ok = false;
    auto fail = [&](const std::string &why) { *reply = method + ": " + why; return true; };
    if (!combatReady()) return fail("combat unavailable");
    try {
        Json p = Json::parse(params), out;
        if (!p.is_object()) return fail("expected an object");
        if (p.contains("pedestrian") && !EnginePedestriansReady()) return fail("traffic pedestrian binding unavailable");
        if (method == "hits.state") {
            Json filters = Json::array(), takes = Json::array();
            for (auto &f : g_filters) filters.push_back(ModIdOf(f.mod));
            DWORD now = GetTickCount();
            for (auto &t : g_takes) if (int(t.until - now) > 0) {
                takes.push_back({{"who", t.who ? hex(t.who) : "everyone"}, {"ms_left", int(t.until - now)},
                                 {"taken", t.taken}});
            }
            Json shapes = Json::array();
            for (const auto &s : g_shapes) {
                bool found = false;
                attempt([&] { found = ObjectOf(s) != nullptr; });
                shapes.push_back({{"who", hex(s.person)}, {"pedestrian", s.pedestrian}, {"object", found},
                                  {"mod", ModIdOf(s.mod)}, {"capsules", s.parts.size()}});
            }
            Json hits = {{"ray", EngineBulletsReady() ? "hooked" : "unavailable"}, {"stretches", g_stretches},
                         {"shape_hits", g_shapeHits}, {"part_misses", g_partMisses}, {"excluded", g_excluded},
                         {"native_corpse_skips", g_nativeCorpseSkips}, {"repeats", g_repeats}, {"faults", g_rayFaults},
                         {"providers", g_projectiles ? g_projectiles->size() : 0}};
            out = {{"shapes", shapes}, {"bullets", hits}, {"filters", filters}, {"bridge_takes", takes}, {"seen", g_seen},
                   {"taken", g_taken}, {"faults", g_faults}, {"human_hit_calls", g_called}};
        } else if (method == "hits.take" && p.value("clear", false)) {
            g_takes.clear();
            out = {{"cleared", true}};
        } else {
            const bool all = method == "hits.take" && p.value("all", false);
            const bool walker = !all && p.contains("pedestrian");
            void *h = all ? nullptr : walker ? resolve({{"actor", p.at("pedestrian")}}) : resolve(p);
            if (walker && (method == "human.invulnerable" || !PedestrianKnown(h))) return fail("invalid pedestrian");
            if (!walker && !all && !IsPerson(h)) return fail("invalid person");
            if (method == "hits.shape") {
                if (!EngineBulletsReady()) return fail("native bullet binding unavailable");
                std::vector<MmlCapsule> parts;
                if (!p.value("clear", false)) {
                    const auto &caps = p.at("capsules");
                    if (!caps.is_array() || caps.size() > 64) return fail("expected up to 64 capsules");
                    for (const auto &v : caps) {
                        if (!v.is_array() || v.size() != 7) return fail("expected ax, ay, az, bx, by, bz, radius");
                        MmlCapsule part{};
                        for (int i = 0; i < 3; ++i) { part.a[i] = v.at(i); part.b[i] = v.at(i+3); }
                        part.radius = v.at(6);
                        parts.push_back(part);
                    }
                }
                std::string err;
                if (!ShapeSet(nullptr, h, parts.data(), static_cast<int>(parts.size()), &err)) return fail(err);
                out = {{"who", hex(h)}, {"capsules", parts.size()}, {"ray", "hooked"}};
            } else if (method == "hits.take") {
                int ms = std::clamp(p.value("ms", 10000), 1, 600000);
                g_takes.push_back({h, GetTickCount() + DWORD(ms), 0});
                out = {{"who", h ? hex(h) : "everyone"}, {"ms", ms}};
            } else if (method == "human.invulnerable") {
                std::string err;
                int on = p.contains("on") ? int(p.at("on").get<bool>()) : -1;
                int result = StateInvulnerableSet(nullptr, h, on, &err);
                if (result < 0) return fail(err);
                Json by = Json::array();
                for (auto &claim : g_invulnerable) if (claim.human == h)
                    for (auto *m : claim.by) by.push_back(m ? ModIdOf(m) : "bridge");
                out = {{"actor", hex(h)}, {"invulnerable", result == 1}, {"held_by", by}};
            } else {
                MmlHumanHit hit{};
                hit.type = p.value("type", 0);
                hit.part = p.value("part", 0);
                hit.damage = p.value("damage", 0.f);
                if (p.contains("attacker")) {
                    hit.attacker = resolve({{"actor", p.at("attacker")}});
                    if (!actor(hit.attacker)) return fail("invalid attacker");
                }
                if ((p.contains("dir") && !point(p.at("dir"), hit.dir)) ||
                    (p.contains("pos") && !point(p.at("pos"), hit.pos))) return fail("invalid point");
                bool was = walker ? PedestrianHealth(h) > 0 : alive(h);
                if (!apply(h, &hit)) return fail("native hit unavailable");
                bool now = walker ? PedestrianKnown(h) && PedestrianHealth(h) > 0 : actor(h) && alive(h);
                out = {{"who", hex(h)}, {"pedestrian", walker}, {"was_alive", was}, {"alive", now}};
            }
        }
        *reply = out.dump(-1, ' ', false, Json::error_handler_t::replace);
        *ok = true;
    } catch (const std::exception &) { return fail("invalid arguments"); }
    return true;
}
} // namespace host

int __cdecl mml_engine_bind_bullets(const MmlEngineBullets *api) {
    return !host::MainThread() && host::EngineBulletsBind(api);
}
void *__cdecl mml_engine_bullet_ray(void *game, unsigned index, const float *from, const float *delta,
                                     float *point, float *normal, MmlEngineBulletEnd *end) {
    return host::bulletStep(game, index, from, delta, point, normal, *end);
}
int __cdecl mml_engine_bullet_shape(void *human) {
    return host::g_last.authoritative && host::g_last.person == human;
}

int __cdecl mml_engine_body_update(void *human) {
    return host::bodies.blocks(human);
}
int __cdecl mml_engine_bind_body_collision(const MmlEngineBodyCollision *api) {
    return !host::MainThread() && host::EngineBodyCollisionBind(api);
}
