// A shared SDK and bridge over the embedding engine's typed scene queries.
// No actor, iterator, string or frame pointer is cached between calls.
#include "scene.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <vector>

namespace host {
namespace engine {
MmlEngineWorld world{};

bool ready() {
    return GetCurrentThreadId() == MainThread() && world.size &&
           (MissionState() == MML_MISSION_RUNNING || MissionState() == MML_MISSION_PAUSED);
}
bool valid(MmlMod *m) { return ready() && ModAlive(m); }
bool isPerson(int type) { return type == 2 || type == 3 || type == 27; }

struct Roster {
    void *const *data = nullptr;
    unsigned count = 0;
    bool read() {
        count = world.actors(&data);
        return count <= 1000000 && (count == 0 || data);
    }
    bool has(void *actor) const {
        return actor && count && std::find(data, data + count, actor) != data + count;
    }
};
bool known(void *actor, bool person) {
    Roster roster;
    return actor && roster.read() && roster.has(actor) && (!person || isPerson(world.type(actor)));
}
void *player() {
    void *result = nullptr;
    if (ready()) attempt([&] {
        void *game = world.game();
        void *p = game ? world.player(game) : nullptr;
        if (known(p, true)) result = p;
    });
    return result;
}
int people(void **out, int max) {
    int total = 0;
    if (!ready() || !attempt([&] {
        Roster roster;
        if (!roster.read()) return;
        for (unsigned i = 0; i != roster.count; ++i) {
            void *p = roster.data[i];
            if (!p || !isPerson(world.type(p))) continue;
            if (out && total < max) out[total] = p;
            ++total;
        }
    })) return 0;
    return total;
}

float health(void *person, float *maximum) {
    float hp = -1, max = 0;
    if (ready()) attempt([&] { if (known(person, true)) hp = world.health(person, &max); });
    if (!std::isfinite(hp) || !std::isfinite(max)) return -1;
    if (maximum) *maximum = max;
    return hp;
}
int setHealth(void *person, float value) {
    float max = 0;
    if (!std::isfinite(value) || value <= 0 || health(person, &max) <= 0) return 0;
    if (max > 0) value = std::min(value, max);
    unsigned hud = max > 0 && person == player() ? std::max(1L, std::lround(100.0f * (value / max))) : 0;
    return attempt([&] { world.set_health(person, value, hud); });
}
int money(int *shown) {
    int value = INT_MIN;
    if (ready()) attempt([&] { if (void *g = world.game()) value = world.money(g, shown); });
    return value;
}
int setMoney(int amount) {
    bool ok = false;
    return ready() && attempt([&] {
        if (void *g = world.game()) {
            world.set_money(g, amount);
            ok = true;
        }
    }) && ok;
}
void *frame(void *actor) {
    void *result = nullptr;
    if (ready()) attempt([&] { if (known(actor, false)) result = world.frame(actor); });
    return result;
}
int matrix(void *f, float *out) {
    float values[16];
    if (!ready() || !f || !out || !attempt([&] { memcpy(values, world.matrix(f), sizeof values); })) return 0;
    for (float value : values) if (!std::isfinite(value)) return 0;
    memcpy(out, values, sizeof values);
    return 1;
}

V3 vector3(const float *p) { return {p[0], p[1], p[2]}; }
MmlVec3 xyz(const V3 &v) { return {v.x, v.y, v.z}; }
bool finite(const MmlVec3 &p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

bool actorState(void *actor, MmlActorState *out) {
    if (!out || out->size < sizeof *out || !world.pose) return false;
    MmlActorState a{};
    if (!attempt([&] {
        if (!known(actor, false)) return;
        a.kind = world.type(actor);
        a.alive = world.alive(actor);
        a.frame = world.frame(actor);
        memcpy(&a.class_token, actor, sizeof a.class_token);
        float pos[3]{}, dir[3]{};
        world.pose(actor, pos, dir);
        a.local_position = xyz(vector3(pos));
        a.facing = xyz(vector3(dir));
        a.size = sizeof a;
    }) || !a.size || !finite(a.local_position) || !finite(a.facing)) return false;
    *out = a;
    return true;
}

bool position(void *actor, MmlVec3 *out) {
    MmlActorState a{sizeof a};
    if (!out || !actorState(actor, &a)) return false;
    if (!a.frame) { *out = a.local_position; return true; }
    float m[16];
    if (!matrix(a.frame, m)) return false;
    *out = {m[12], m[13], m[14]};
    return true;
}

bool parentOf(void *f, void **out) {
    return f && world.parent && attempt([&] { *out = world.parent(f); });
}
bool localPoint(void *f, const MmlVec3 *p, MmlVec3 *out) {
    void *parent = nullptr;
    if (!p || !out || !finite(*p) || !parentOf(f, &parent)) return false;
    if (!parent) { *out = *p; return true; }
    float m[16];
    if (!matrix(parent, m)) return false;
    const auto value = xyz(M3::Raw(m).Inverse().Apply(V3{p->x, p->y, p->z} - vector3(m + 12)));
    if (!finite(value)) return false;
    *out = value;
    return true;
}

// The native state ids are shared. Do not infer motion from animation or a
// change in world coordinates: that would include the carrier's velocity.
bool movingHuman(void *actor) {
    if (!known(actor, false)) return false;
    const int kind = world.type(actor);
    return kind == MML_ACTOR_PLAYER || kind == MML_ACTOR_HUMAN;
}
bool motion(void *actor, uint32_t flags, MmlHumanMotionState *out) {
    if (!out || out->size < sizeof *out || !world.motion) return false;
    MmlEngineMotion input{};
    MmlHumanMotionState state{};
    void *model = nullptr;
    if (!attempt([&] {
        if (!movingHuman(actor)) return;
        world.motion(actor, (flags & MML_HUMAN_MOTION_TRACK) != 0, &input);
        model = world.frame(actor);
        state.vehicle = world.vehicle(actor);
        state.size = sizeof state;
    }) || !state.size || !std::isfinite(input.fall)) return false;
    state.state = input.state;
    state.clip = input.clip;
    state.time_ms = static_cast<int>(input.time_ms);
    state.length_ms = static_cast<int>(input.length_ms);
    state.fall_speed = input.fall;
    if ((flags & MML_HUMAN_MOTION_VELOCITY) &&
        (input.state == MML_HUMAN_STATE_STAND || input.state == MML_HUMAN_STATE_MOVE ||
         input.state == MML_HUMAN_STATE_AIR || input.state == MML_HUMAN_STATE_RUN_JUMP)) {
        auto v = vector3(input.velocity);
        if (Dot(v, v) < 1e-16f) v = vector3(input.previous) * input.ramp;
        if (input.state == MML_HUMAN_STATE_AIR || input.state == MML_HUMAN_STATE_RUN_JUMP) v.y -= input.fall;
        state.local_velocity = xyz(v);
        void *parent = nullptr;
        if (model && !parentOf(model, &parent)) return false;
        if (parent) {
            float m[16];
            if (!matrix(parent, m)) return false;
            v = M3::FromWorld(m).Apply(v);
        }
        state.world_velocity = xyz(v);
        if (!finite(state.local_velocity) || !finite(state.world_velocity)) return false;
    }
    *out = state;
    return true;
}

bool sceneLists() { return world.objects && world.traffic_car && world.last_car; }

// Keep the lifetime registry for validation and humans_list. An actor can
// exist for several missions or wait in the traffic pool without being out
// in this scene. Snapshot only this call's lists before dereferencing them.
bool collectActors(int kind, bool nearby, std::vector<void *> &actors) {
    bool complete = false;
    return ready() && sceneLists() && attempt([&] {
        Roster roster;
        if (!roster.read()) return;
        if (!roster.count) { complete = true; return; }
        std::vector<void *> registered(roster.data, roster.data + roster.count);
        std::sort(registered.begin(), registered.end(), std::less<void *>{});
        auto current = [&](void *a) {
            return a && std::binary_search(registered.begin(), registered.end(), a, std::less<void *>{});
        };
        const bool cars = kind < 0 || kind == MML_ACTOR_CAR;
        for (auto group : {MML_ENGINE_MISSION_ACTORS, MML_ENGINE_TEMPORARY_ACTORS, MML_ENGINE_TRAFFIC}) {
            if (group == MML_ENGINE_TRAFFIC && !cars) break;
            void *const *data = nullptr;
            const unsigned n = world.objects(group, &data);
            if (n > 1000000 || (n && !data)) return;
            for (unsigned i = 0; i != n; ++i) {
                void *p = data[i];
                if (p && group == MML_ENGINE_TRAFFIC) p = world.traffic_car(p);
                if (p) actors.push_back(p);
            }
        }
        void *game = world.game();
        void *me = game ? world.player(game) : nullptr;
        if (current(me) && isPerson(world.type(me))) {
            if (!nearby && (kind < 0 || kind == MML_ACTOR_PLAYER)) actors.push_back(me);
            if (cars) actors.push_back(world.vehicle(me));
        }
        if (cars && nearby) actors.push_back(world.last_car());
        std::sort(actors.begin(), actors.end(), std::less<void *>{});
        actors.erase(std::unique(actors.begin(), actors.end()), actors.end());
        std::erase_if(actors, [&](void *a) { return !current(a) || (kind >= 0 && world.type(a) != kind); });
        complete = true;
    }) && complete;
}

struct Near {
    void *actor, *frame;
    int kind;
    MmlVec3 pos;
    float distance;
};
bool nearbyActors(const V3 &at, float radius, int type, std::vector<Near> &hits) {
    std::vector<void *> actors;
    if (!finite(xyz(at)) || !std::isfinite(radius) || radius < 0 || type < 0 ||
        !collectActors(type ? type : -1, true, actors)) return false;
    if (!attempt([&] {
        for (void *a : actors) {
            void *f = world.frame(a);
            float m[16];
            if (!matrix(f, m)) continue;
            const auto v = vector3(m + 12);
            const auto d = v - at;
            const float length = std::sqrt(Dot(d, d));
            if (length <= radius) hits.push_back({a, f, world.type(a), xyz(v), length});
        }
    })) return false;
    std::stable_sort(hits.begin(), hits.end(), [](const Near &a, const Near &b) { return a.distance < b.distance; });
    return true;
}

std::string hex(void *p) {
    char buf[2 * sizeof(void *) + 3];
    std::snprintf(buf, sizeof buf, "0x%p", p);
    return buf;
}
void *resolve(const Json &args) {
    std::string id = args.value("actor", "player");
    if (id == "player") return player();
    if (id == "car" && ready()) {
        void *car = nullptr;
        if (attempt([&] {
            if (auto *me = player()) car = world.vehicle(me);
            if (!car && world.last_car) car = world.last_car();
            if (!known(car, false) || world.type(car) != MML_ACTOR_CAR) car = nullptr;
        })) return car;
        return nullptr;
    }
    if (id.size() < 3 || id[0] != '0' || (id[1] != 'x' && id[1] != 'X')) return nullptr;
    uintptr_t raw = 0;
    auto parsed = std::from_chars(id.data() + 2, id.data() + id.size(), raw, 16);
    return parsed.ec == std::errc{} && parsed.ptr == id.data() + id.size() ? reinterpret_cast<void *>(raw) : nullptr;
}

bool point(const Json &v, MmlVec3 &p) {
    if (v.is_string()) return position(resolve({{"actor", v}}), &p);
    if (!v.is_array() || v.size() != 3) return false;
    p = {v[0].get<float>(), v[1].get<float>(), v[2].get<float>()};
    return finite(p);
}
Json list() {
    Json items = Json::array();
    auto *me = player();
    Roster all;
    if (ready() && attempt([&] { if (!all.read()) all.count = 0; })) {
        for (unsigned i = 0; i != all.count; ++i) {
            void *h = nullptr, *vehicle = nullptr, *f = nullptr;
            int type = 0;
            float hp = -1, max = 0;
            char model[256]{};
            bool alive = false;
            if (!attempt([&] {
                h = all.data[i];
                if (!h || !isPerson(type = world.type(h))) return;
                hp = world.health(h, &max);
                alive = world.alive(h) != 0;
                vehicle = world.vehicle(h);
                f = world.frame(h);
                if (f) if (const char *name = world.name(f)) strncpy_s(model, name, _TRUNCATE);
            }) || !isPerson(type)) continue;
            Json item{{"actor", hex(h)}, {"player", h == me}, {"type", type}, {"alive", alive}, {"health", hp}};
            float m[16];
            if (matrix(f, m)) item["pos"] = {m[12], m[13], m[14]};
            if (*model) item["model"] = AcpToUtf8(model);
            if (vehicle) item["vehicle"] = hex(vehicle);
            items.push_back(std::move(item));
        }
    }
    return {{"count", items.size()}, {"humans", std::move(items)}};
}
} // namespace engine
using namespace engine;

void *HumanPlayer() { return engine::player(); }
void *ActorFrame(void *actor) { return engine::frame(actor); }
int FrameWorld(void *f, float out[16]) { return engine::matrix(f, out); }
int WorldNear(const float *at, float radius, int type, void **out, int cap) {
    std::vector<Near> hits;
    if (!at || !nearbyActors(vector3(at), radius, type, hits)) return 0;
    const int count = static_cast<int>(hits.size());
    if (out) for (int i = 0; i < std::min(cap, count); ++i) out[i] = hits[i].actor;
    return count;
}
bool EngineZonesReady() {
    return EngineSupportsEvent(MML_EVENT_ACTOR_DESTROYED) && world.pose && world.parent && sceneLists();
}
int ActorWorldPosition(void *actor, MmlVec3 *p) { return engine::position(actor, p); }

namespace {
struct State { bool ok; bool alive; void *vehicle; int state; float fall; float y; };
State ReadState(void *h) {
    State st{};
    // HappenFrame has just read these pointers from the live roster.
    st.ok = attempt([&] {
        st.alive = world.alive(h) != 0;
        st.vehicle = world.vehicle(h);
        if (!st.vehicle && world.motion && world.type(h) != 3) {
            MmlEngineMotion motion{};
            world.motion(h, 0, &motion);
            st.state = motion.state;
            st.fall = motion.fall;
            if (void *f = world.frame(h)) st.y = world.matrix(f)[13];
            else if (world.pose) {
                float p[3]{}, d[3]{};
                world.pose(h, p, d);
                st.y = p[1];
            }
        }
    });
    return st;
}
MmlEvent Ev(MmlEventType type) {
    MmlEvent ev{};
    ev.size = sizeof ev;
    ev.type = type;
    return ev;
}
} // namespace
int HumansList(void **out, int max) { return people(out, max); }
int StateMoney() { int shown = 0; return money(&shown); }
int StateItems(void *h, MmlItem *out, int max) { return items(h, out, max, true); }
#include "state_events.inc"

void engine::forgetState(void *actor) {
    std::erase_if(g_seen, [&](const Seen &s) { return s.human == actor; });
    for (auto &s : g_seen) {
        if (s.lastHitBy == actor) s.lastHitBy = nullptr;
        if (s.vehicle == actor) s.vehicle = nullptr;
    }
}

bool EngineWorldScene(void *scene) {
    bool isWorld = false;
    return scene && world.scene && attempt([&] { isWorld = world.scene() == scene; }) && isWorld;
}

bool EngineWorldReady() { return world.size != 0; }

void EngineWorldInstall(MmlHost &api) {
    if (!EngineWorldReady()) return;
    api.human_player = [](MmlMod *m) { return valid(m) ? HumanPlayer() : nullptr; };
    api.humans_list = [](MmlMod *m, void **out, int cap) { return valid(m) ? people(out, cap) : 0; };
    api.actor_frame = [](MmlMod *m, void *p) { return valid(m) ? frame(p) : nullptr; };
    api.frame_world = [](MmlMod *m, void *f, float *out) { return valid(m) ? matrix(f, out) : 0; };
    api.human_health = [](MmlMod *m, void *p, float *max) { return valid(m) ? health(p, max) : -1.0f; };
    api.human_health_set = [](MmlMod *m, void *p, float v) { return valid(m) ? setHealth(p, v) : 0; };
    api.money = [](MmlMod *m) { int shown = 0; return valid(m) ? money(&shown) : INT_MIN; };
    if (sceneLists()) {
        api.actors_list = [](MmlMod *m, int kind, void **out, int cap) {
            std::vector<void *> actors;
            if (!valid(m) || cap < 0 || (!out && cap) || !collectActors(kind, false, actors)) return 0;
            const int count = static_cast<int>(actors.size());
            if (out) std::copy_n(actors.begin(), std::min(cap, count), out);
            return count;
        };
        api.world_near = [](MmlMod *m, const float *at, float radius, int type, void **out, int cap) {
            return valid(m) ? WorldNear(at, radius, type, out, cap) : 0;
        };
    }
    if (world.pose) {
        api.actor_state = [](MmlMod *m, void *p, MmlActorState *a) -> int { return valid(m) && actorState(p, a); };
        api.actor_world_position = [](MmlMod *m, void *p, MmlVec3 *out) -> int { return valid(m) && position(p, out); };
    }
    if (world.parent) {
        api.frame_parent = [](MmlMod *m, void *f) -> void * {
            void *parent = nullptr;
            return valid(m) && parentOf(f, &parent) ? parent : nullptr;
        };
        api.frame_world_to_parent = [](MmlMod *m, void *f, const MmlVec3 *p, MmlVec3 *out) -> int {
            return valid(m) && localPoint(f, p, out);
        };
        if (world.motion) api.human_motion_state = [](MmlMod *m, void *h, uint32_t flags, MmlHumanMotionState *s) -> int {
            return valid(m) && motion(h, flags, s);
        };
    }
    if (world.clear_fall) api.human_clear_fall_speed = [](MmlMod *m, void *h) -> int {
        bool changed = false;
        return valid(m) && attempt([&] {
            if (movingHuman(h)) { world.clear_fall(h); changed = true; }
        }) && changed;
    };
    api.money_set = [](MmlMod *m, int value) { return valid(m) ? setMoney(value) : 0; };
    installInventory(api);
    installCombat(api);
    installFrames(api);
}

bool EngineWorldMethod(const std::string &method, const std::string &params, std::string *reply, bool *ok) {
    if (method != "player" && method != "humans.list" && method != "human.health" &&
        method != "world.near" && method != "state.money" &&
        method != "human.skeleton" && method != "human.pose" && !inventoryMethod(method)) return false;
    *ok = false;
    auto fail = [&](const char *message) { *reply = method + ": " + message; return true; };
    if (!EngineWorldReady()) return fail("no scene bindings in this engine");
    try {
        Json p = Json::parse(params);
        if (!p.is_object()) return fail("expected an object");
        Json out;
        if (method == "humans.list") out = list();
        else if (inventoryMethod(method)) {
            std::string error;
            if (!inventoryMethod(method, p, out, error)) return fail(error.c_str());
        } else if (method == "human.skeleton" || method == "human.pose") {
            const char *why = "no frame bindings";
            if (!poseMethod(method, p, out, why)) return fail(why);
        } else if (method == "world.near") {
            MmlVec3 at{};
            if (!point(p.contains("at") ? p["at"] : Json("player"), at)) return fail("expected a point or current actor");
            std::vector<Near> hits;
            if (!nearbyActors({at.x, at.y, at.z}, p.value("radius", 30.f), p.value("type", 0), hits))
                return fail("invalid query or scene lists unavailable");
            Json actors = Json::array();
            const size_t limit = std::max(1, p.value("max", 50));
            for (const auto &hit : hits) {
                if (actors.size() == limit) break;
                Json item{{"actor", hex(hit.actor)}, {"type", hit.kind},
                          {"distance", std::round(hit.distance * 100) / 100},
                          {"pos", {hit.pos.x, hit.pos.y, hit.pos.z}}};
                char n[256]{};
                if (attempt([&] { if (const char *name = world.name(hit.frame)) strncpy_s(n, name, _TRUNCATE); })
                    && *n) item["name"] = AcpToUtf8(n);
                actors.push_back(std::move(item));
            }
            out = {{"count", hits.size()}, {"at", {at.x, at.y, at.z}}, {"actors", std::move(actors)}};
        } else if (method == "player") {
            auto *me = player();
            if (!me) return fail("no current player");
            // Match the retail core's player reply. A roster entry has a bare
            // vehicle address, the player method has an actor and its type.
            void *model = nullptr, *vehicle = nullptr, *vt = nullptr;
            int type = 0, vehicleType = 0;
            float hp = 0, maximum = 0, pos[3]{}, facing[3]{};
            bool alive = false;
            char name[256]{};
            if (!attempt([&] {
                type = world.type(me);
                memcpy(&vt, me, sizeof vt);
                alive = world.alive(me) != 0;
                hp = world.health(me, &maximum);
                vehicle = world.vehicle(me);
                if (vehicle) vehicleType = world.type(vehicle);
                if (world.pose) world.pose(me, pos, facing);
                model = world.frame(me);
                if (model) if (const char *n = world.name(model)) strncpy_s(name, n, _TRUNCATE);
            })) return fail("player left the scene");
            out = {{"actor", hex(me)}, {"address", hex(me)}, {"player", true}, {"type", type},
                   {"vtable", hex(vt)}, {"alive", alive}, {"health", hp}, {"vehicle", nullptr}};
            if (vehicle) out["vehicle"] = {{"actor", hex(vehicle)}, {"type", vehicleType}};
            if (world.pose) {
                out["pos_local"] = {pos[0], pos[1], pos[2]};
                out["facing"] = {facing[0], facing[1], facing[2]};
            }
            if (model) {
                out["frame"] = hex(model);
                out["model"] = AcpToUtf8(name);
                float m[16];
                if (matrix(model, m)) out["pos"] = {m[12], m[13], m[14]};
            }
        } else if (method == "human.health") {
            void *h = resolve(p);
            if (p.contains("set") && (!p["set"].is_number() || !setHealth(h, p["set"].get<float>())))
                return fail("need a living person and positive health");
            float max = 0, hp = health(h, &max);
            if (hp < 0) return fail("no such person");
            out = {{"actor", hex(h)}, {"health", hp}, {"max", max}};
        } else {
            int shown = 0, current = money(&shown);
            if (p.contains("set") || p.contains("add")) {
                if (current == INT_MIN) return fail("no game");
                bool add = !p.contains("set");
                const auto &v = p[add ? "add" : "set"];
                if (!v.is_number_integer() || v.get<double>() < INT_MIN || v.get<double>() > INT_MAX)
                    return fail("expected a signed 32-bit amount");
                auto value = v.get<int64_t>() + (add ? current : 0);
                if (!setMoney(static_cast<int>(std::clamp<int64_t>(value, INT_MIN + 1, INT_MAX))))
                    return fail("could not update score");
                current = money(&shown);
            }
            out = {{"money", current == INT_MIN ? Json() : Json(current)}};
            if (current != INT_MIN) out["shown"] = shown != 0;
        }
        *reply = out.dump(-1, ' ', false, Json::error_handler_t::replace);
        *ok = true;
    } catch (const std::exception &) { return fail("invalid arguments"); }
    return true;
}
bool EngineWorldBind(const MmlEngineWorld *bindings) {
    if (world.size || !bindings ||
        (bindings->size != offsetof(MmlEngineWorld, scene) && bindings->size != offsetof(MmlEngineWorld, pose) &&
         bindings->size != offsetof(MmlEngineWorld, objects) && bindings->size != offsetof(MmlEngineWorld, frames) &&
         bindings->size != offsetof(MmlEngineWorld, camera) && bindings->size != offsetof(MmlEngineWorld, inventory) &&
         bindings->size != offsetof(MmlEngineWorld, combat) && bindings->size != offsetof(MmlEngineWorld, model_name) &&
         bindings->size != offsetof(MmlEngineWorld, lights) && bindings->size != offsetof(MmlEngineWorld, geometry) &&
         bindings->size != offsetof(MmlEngineWorld, collision) && bindings->size != offsetof(MmlEngineWorld, resources) &&
         bindings->size != offsetof(MmlEngineWorld, cars) && bindings->size != offsetof(MmlEngineWorld, control) &&
         bindings->size != offsetof(MmlEngineWorld, factory) && bindings->size != offsetof(MmlEngineWorld, railway) &&
         bindings->size != offsetof(MmlEngineWorld, game_camera) && bindings->size != offsetof(MmlEngineWorld, effects) &&
         bindings->size != offsetof(MmlEngineWorld, prop_bodies) && bindings->size < sizeof world) ||
        !bindings->game || !bindings->player || !bindings->actors || !bindings->type || !bindings->frame ||
        !bindings->name || !bindings->matrix || !bindings->alive || !bindings->vehicle || !bindings->health ||
        !bindings->set_health || !bindings->money || !bindings->set_money) return 0;
    memcpy(&world, bindings, std::min<size_t>(bindings->size, sizeof world));
    return 1;
}
} // namespace host

int __cdecl mml_engine_bind_world(const MmlEngineWorld *bindings) {
    return !host::MainThread() && host::EngineWorldBind(bindings);
}
