#include "host.h"
#ifdef MML_ENGINE_PORT
#include "../ports/scene.h"
#include "../ports/services.h"
#include "../ports/transport.h"
#include <algorithm>
#else
#include "mml/game/game.h"
#endif
#include <cmath>
#include <cstring>

namespace host {
namespace {

constexpr int kRailDying = 17, kRailPassengerDead = 18, kRailDriverDead = 20, kRailSuspended = 22;
#ifdef MML_ENGINE_PORT
thread_local MmlEngineShot *g_shot;
#else
thread_local MmlTransportShot *g_shot;
#endif
uint32_t g_shotSequence;

void Notify(MmlEventType type, MmlTransportOccupant occupant) {
    if (type == MML_EVENT_TRANSPORT_OCCUPANT_KILL && g_shot && g_shot->carrier == occupant.carrier) {
        g_shot->occupant_model = occupant.model;
        occupant.shot_id = g_shot->id;
    }
    if (!Subscribed(type)) return;
    MmlEvent event{};
    event.size = sizeof event;
    event.type = type;
    event.transport_occupant = &occupant;
    Dispatch(event);
}

#ifndef MML_ENGINE_PORT
constexpr int kTrafficActive = 0, kTrafficCar = 12, kTrafficDriver = 28, kTrafficPassenger = 32;
constexpr int kRailRoster = 0x254, kRailDriver = 0x2B0;
constexpr int kRailState = 0, kRailModel = 4, kRailCarriage = 0x18, kRailSavedState = 0x44;
constexpr int kRailGrid = 0xFC, kRailGridStride = 16, kRailSpeed = 0xD4;
constexpr int kRailTargetSpeed = 0xD0, kRailPhase = 0xDC;
constexpr int kHumanPendingVehicle = 0x9C, kHumanCarriage = 0x584;
bool g_killHooks, g_cloneHook, g_shotHooks;
using HitFn = int(__fastcall *)(void *, void *, int, MmlVec3 *, MmlVec3 *, MmlVec3 *, float, void *, int, void *);
HitFn oCarHit, oRailHit;

template <class Visit>
void *FindInRoster(uintptr_t address, Visit visit) {
    const auto array = reinterpret_cast<void **const *>(address);
    auto first = reinterpret_cast<uintptr_t>(array[0]);
    const auto end = reinterpret_cast<uintptr_t>(array[1]);
    if (!first || end < first || (end - first) % sizeof(void *) || end - first > 1024 * sizeof(void *))
        return nullptr;
    for (; first < end; first += sizeof(void *)) {
        auto *record = *reinterpret_cast<void **>(first);
        if (record && visit(record)) return record;
    }
    return nullptr;
}

uint32_t RailFlags(void *carrier, void *record, int state) {
    const bool driver = record == static_cast<uint8_t *>(carrier) + kRailDriver;
    uint32_t flags = MML_TRANSPORT_OCCUPANT_PRESENT;
    if (driver) flags |= MML_TRANSPORT_OCCUPANT_DRIVER;
    if (state == kRailDying) flags |= MML_TRANSPORT_OCCUPANT_DYING;
    if (state == kRailPassengerDead || (state == kRailDriverDead && driver)) flags |= MML_TRANSPORT_OCCUPANT_DEAD;
    return flags;
}

uint32_t TrafficFlags(void *car, bool driver) {
    uint32_t flags = MML_TRANSPORT_OCCUPANT_PRESENT;
    if (driver) {
        flags |= MML_TRANSPORT_OCCUPANT_DRIVER;
        if (game::at<uint8_t>(car, game::Exe().trafficDriverDead)) flags |= MML_TRANSPORT_OCCUPANT_DEAD;
    }
    return flags;
}

bool TrafficRecord(void *record, void *car) {
    return game::at<uint8_t>(record, kTrafficActive) && game::at<void *>(record, kTrafficCar) == car;
}

MmlTransportOccupant TrafficOccupant(void *car, void *model) {
    bool driver = false;
    auto *record = FindInRoster(game::Exe().trafficElements, [&](void *p) {
        if (!TrafficRecord(p, car)) return false;
        driver = game::at<void *>(p, kTrafficDriver) == model;
        return driver || game::at<void *>(p, kTrafficPassenger) == model;
    });
    return {sizeof(MmlTransportOccupant), MML_TRANSPORT_ROAD, record ? TrafficFlags(car, driver) : 0,
            car, model, record, nullptr, 0};
}

void TrafficKill(MmlMidContext *ctx, void *) {
    if (!ctx->ecx || !ctx->edx || (!g_shot && !Subscribed(MML_EVENT_TRANSPORT_OCCUPANT_KILL))) return;
    const auto occupant = TrafficOccupant(reinterpret_cast<void *>(ctx->ecx), reinterpret_cast<void *>(ctx->edx));
    if (occupant.identity) Notify(MML_EVENT_TRANSPORT_OCCUPANT_KILL, occupant);
}

void RailKill(MmlMidContext *ctx, void *) {
    if (!g_shot && !Subscribed(MML_EVENT_TRANSPORT_OCCUPANT_KILL)) return;
    auto *record = reinterpret_cast<void *>(ctx->ecx);
    auto *carrier = reinterpret_cast<void **>(ctx->esp)[1];
    if (!record || !carrier) return;
    auto *model = game::at<void *>(record, kRailModel);
    if (!model) return;
    int state = game::at<int>(record, kRailState);
    if (state == kRailSuspended) state = game::at<int>(record, kRailSavedState);
    Notify(MML_EVENT_TRANSPORT_OCCUPANT_KILL,
           {sizeof(MmlTransportOccupant), MML_TRANSPORT_RAIL, RailFlags(carrier, record, state),
            carrier, model, record, nullptr, game::at<int>(record, kRailCarriage)});
}

void DriverClone(MmlMidContext *ctx, void *) {
    if (!ctx->ebp || !ctx->esi || !ctx->edi || !Subscribed(MML_EVENT_TRAFFIC_DRIVER_CLONE)) return;
    auto occupant = TrafficOccupant(reinterpret_cast<void *>(ctx->ebp), reinterpret_cast<void *>(ctx->esi));
    if (!(occupant.flags & MML_TRANSPORT_OCCUPANT_DRIVER)) return;
    occupant.clone = reinterpret_cast<void *>(ctx->edi);
    Notify(MML_EVENT_TRAFFIC_DRIVER_CLONE, occupant);
}

bool MatchBytes(uintptr_t address, const void *bytes, size_t size) {
    uint8_t actual[6];
    return address && size <= sizeof actual && MemRead(address, actual, size) && memcmp(actual, bytes, size) == 0;
}

uint32_t CurrentFlags(const MmlTransportOccupant &o) {
    if (o.kind == MML_TRANSPORT_ROAD) {
        const auto current = TrafficOccupant(o.carrier, o.model);
        return current.identity == o.identity ? current.flags : 0;
    }
    if (o.kind != MML_TRANSPORT_RAIL) return 0;
    auto *record = FindInRoster(reinterpret_cast<uintptr_t>(o.carrier) + kRailRoster,
                                [&](void *p) { return p == o.identity; });
    if (!record || game::at<void *>(record, kRailModel) != o.model) return 0;
    return RailFlags(o.carrier, record, game::at<int>(record, kRailState));
}

#endif
#ifdef MML_ENGINE_PORT
const MmlEngineRailway &Rail() { return *engine::world.railway; }
bool RailwayBound() { return EngineRailwayReady() && engine::ready(); }
bool IsRailway(void *a) { return a && engine::known(a, false) && engine::world.type(a) == MML_ACTOR_RAILWAY; }
bool IsHuman(void *a) { return a && engine::known(a, true); }
void *RailFrame(void *a) { return engine::world.frame(a); }
void *GridCollision() { return engine::world.collision->self; }
int Nearest(void *rail, const MmlVec3 *point) { return Rail().nearest(rail, &point->x); }
bool GridRay(void *c, void *g, const MmlVec3 *p, const MmlVec3 &d, MmlVec3 &hit, MmlVec3 &n) {
    return Rail().ray(c, g, &p->x, &d.x, &hit.x, &n.x, 2) != nullptr;
}
void PlatformTransition(void *h, bool enter) { Rail().platform(h, enter); }
void RefreshRider(void *f) { engine::refreshFrame(f, true); }
#else
struct RailLayout {
    unsigned count, frames, speed, target, phase, grids, stride, current, pending, carriage;
};
constexpr RailLayout Rail() {
    return {game::kRailwayVagonCount, game::kRailwayVagons, kRailSpeed, kRailTargetSpeed, kRailPhase,
            kRailGrid, kRailGridStride, game::kHumanVehicle, kHumanPendingVehicle, kHumanCarriage};
}
bool RailwayBound() { return game::g_exe != nullptr; }
void *RailFrame(void *a) { return game::at<void *>(a, game::kActorFrame); }
void *GridCollision() { return game::Collision(); }
int Nearest(void *rail, const MmlVec3 *point) {
    using FindFn = int(__thiscall *)(void *, const MmlVec3 *);
    return reinterpret_cast<FindFn>(game::Exe().tramCarOf)(rail, point);
}
bool GridRay(void *c, void *g, const MmlVec3 *p, const MmlVec3 &d, MmlVec3 &hit, MmlVec3 &n) {
    using Ray = void *(__thiscall *)(void *, void *, const MmlVec3 *, const MmlVec3 *, MmlVec3 *, MmlVec3 *, int);
    return reinterpret_cast<Ray>(game::Exe().testLineInVehicle)(c, g, p, &d, &hit, &n, 2) != nullptr;
}
void PlatformTransition(void *h, bool enter) {
    using Platform = void(__thiscall *)(void *, bool);
    reinterpret_cast<Platform>(game::Exe().humanPlatform)(h, enter);
}
void RefreshRider(void *f) { FrameRefresh(f, true); }
bool IsRailway(void *railway) {
    return railway && game::at<int>(railway, game::kActorType) == MML_ACTOR_RAILWAY;
}

bool IsHuman(void *human) {
    if (!human) return false;
    const int kind = game::at<int>(human, game::kActorType);
    return kind == MML_ACTOR_PLAYER || kind == MML_ACTOR_HUMAN;
}
#endif
template<class T> T &RailField(void *obj, unsigned offset) {
    return *reinterpret_cast<T *>(static_cast<uint8_t *>(obj) + offset);
}

bool HasCarriage(void *railway, int carriage) {
    return carriage >= 0 && IsRailway(railway) && carriage <= RailField<int>(railway, Rail().count);
}

void *CarriageFrame(void *railway, int carriage) {
    if (!carriage) return RailFrame(railway);
    const auto *frames = RailField<void **>(railway, Rail().frames);
    return frames ? frames[carriage - 1] : nullptr;
}

bool Finite(const MmlVec3 &v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

#ifndef MML_ENGINE_PORT
int TransportHit(HitFn original, uint32_t kind, void *carrier, void *edx, int type, MmlVec3 *dir,
                 MmlVec3 *from, MmlVec3 *pos, float damage, void *attacker, int flags, void *frame) {
    auto *previous = g_shot;
    MmlTransportShot shot{};
    if (type == 0 && dir && from && damage > 0 && std::isfinite(damage) &&
        Subscribed(MML_EVENT_TRANSPORT_SHOT) && Finite(*dir) && Finite(*from)) {
        if (++g_shotSequence == 0) ++g_shotSequence;
        shot = {sizeof shot, g_shotSequence, kind, carrier, nullptr, attacker, *from, *dir, damage, 0};
    }
    int result;
    g_shot = shot.id ? &shot : nullptr;
    __try {
        result = original(carrier, edx, type, dir, from, pos, damage, attacker, flags, frame);
    } __finally {
        g_shot = previous;
    }
    if (shot.id) {
        MmlEvent event{};
        event.size = sizeof event;
        event.type = MML_EVENT_TRANSPORT_SHOT;
        event.transport_shot = &shot;
        Dispatch(event);
    }
    return result;
}

int __fastcall CarHit(void *carrier, void *edx, int type, MmlVec3 *dir, MmlVec3 *from, MmlVec3 *pos,
                      float damage, void *attacker, int flags, void *frame) {
    return TransportHit(oCarHit, MML_TRANSPORT_ROAD, carrier, edx, type, dir, from, pos, damage, attacker, flags, frame);
}
int __fastcall RailHit(void *carrier, void *edx, int type, MmlVec3 *dir, MmlVec3 *from, MmlVec3 *pos,
                       float damage, void *attacker, int flags, void *frame) {
    return TransportHit(oRailHit, MML_TRANSPORT_RAIL, carrier, edx, type, dir, from, pos, damage, attacker, flags, frame);
}

} // namespace

bool EnsureTransportHook(MmlEventType type, std::string *error) {
    if (!game::g_exe) { *error = "game build unavailable"; return false; }
    const auto &e = game::Exe();
    if (type == MML_EVENT_TRANSPORT_SHOT) {
        if (g_shotHooks) return true;
        if (!EnsureTransportHook(MML_EVENT_TRANSPORT_OCCUPANT_KILL, error)) return false;
        constexpr uint8_t car12[] = {0x8B, 0x44, 0x24, 0x04, 0x81, 0xEC};
        constexpr uint8_t car10[] = {0x81, 0xEC, 0xF0, 0, 0, 0};
        constexpr uint8_t rail[] = {0x83, 0xEC, 0x58, 0x8B, 0x44, 0x24};
        if (!MatchBytes(e.carReceiveHit, game::g_exe == &game::kExe10 ? car10 : car12, sizeof car10) ||
            !MatchBytes(e.railwayReceiveHit, rail, sizeof rail)) {
            *error = "native transport hit sites differ";
            return false;
        }
        if (!HookAdd(nullptr, e.carReceiveHit, reinterpret_cast<void *>(&CarHit),
                     reinterpret_cast<void **>(&oCarHit), error)) return false;
        if (!HookAdd(nullptr, e.railwayReceiveHit, reinterpret_cast<void *>(&RailHit),
                     reinterpret_cast<void **>(&oRailHit), error)) {
            HookRemove(nullptr, e.carReceiveHit);
            return false;
        }
        g_shotHooks = true;
        return true;
    }
    if (type == MML_EVENT_TRAFFIC_DRIVER_CLONE) {
        if (g_cloneHook) return true;
        constexpr uint8_t clone[] = {0x8A, 0x87, 0xAC, 0, 0, 0};
        if (!MatchBytes(e.trafficDriverClone, clone, sizeof clone)) {
            *error = "native traffic driver clone site differs";
            return false;
        }
        return g_cloneHook = HookMid(nullptr, e.trafficDriverClone, DriverClone, nullptr, error);
    }
    if (g_killHooks) return true;
    uint8_t traffic[] = {0xA1, 0, 0, 0, 0, 0x83};
    memcpy(traffic + 1, &e.trafficElements, sizeof(uint32_t));
    constexpr uint8_t rail[] = {0x56, 0x8B, 0xF1, 0x83, 0x3E, 0x16};
    if (!MatchBytes(e.trafficOccupantKill, traffic, sizeof traffic) ||
        !MatchBytes(e.railOccupantKill, rail, sizeof rail)) {
        *error = "native transport kill sites differ";
        return false;
    }
    if (!HookMid(nullptr, e.trafficOccupantKill, TrafficKill, nullptr, error)) return false;
    if (!HookMid(nullptr, e.railOccupantKill, RailKill, nullptr, error)) {
        HookRemove(nullptr, e.trafficOccupantKill);
        return false;
    }
    g_killHooks = true;
    return true;
}

uint32_t TransportOccupantFlags(const MmlTransportOccupant *occupant) {
    if (!game::g_exe || !occupant) return 0;
    __try {
        if (occupant->size < offsetof(MmlTransportOccupant, shot_id) ||
            !occupant->identity || !occupant->carrier || !occupant->model)
            return 0;
        return CurrentFlags(*occupant);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void TransportObserveHumanHit() {
    if (g_shotHooks && g_shot) g_shot->human_hit = 1;
}

bool TrafficDriverAvailable(void *car) {
    // The traffic manager uses a model instead of a human seat owner.
    // If there are two models Corovacka would pick the passenger first.
    return game::g_exe && car && FindInRoster(game::Exe().trafficElements, [car](void *record) {
        return TrafficRecord(record, car) && !game::at<void *>(record, kTrafficPassenger) &&
               FrameIsOn(game::at<void *>(record, kTrafficDriver)) == 1;
    });
}
bool TrafficHasCar(void *car) {
    return game::g_exe && car && FindInRoster(game::Exe().trafficElements, [car](void *record) { return TrafficRecord(record, car); });
}
#else
MmlEngineTransport transport{};

MmlTransportOccupant TrafficOccupant(void *car, void *model) {
    if (!car || !model) return {};
    void *const *data = nullptr;
    auto n = engine::world.objects(MML_ENGINE_TRAFFIC, &data);
    if (!data || n > 65536) return {};
    for (unsigned i = 0; i < n; ++i) {
        auto *r = data[i];
        if (!r || engine::world.traffic_car(r) != car) continue;
        const bool driver = RailField<void *>(r, transport.driver_model) == model;
        if (!driver && RailField<void *>(r, transport.passenger_model) != model) continue;
        uint32_t flags = MML_TRANSPORT_OCCUPANT_PRESENT;
        if (driver) {
            flags |= MML_TRANSPORT_OCCUPANT_DRIVER;
            if (RailField<unsigned char>(car, transport.killed)) flags |= MML_TRANSPORT_OCCUPANT_DEAD;
        }
        return {sizeof(MmlTransportOccupant), MML_TRANSPORT_ROAD, flags, car, model, r, nullptr, 0};
    }
    return {};
}
MmlTransportOccupant RailOccupant(void *car, void *record) {
    if (!record || !IsRailway(car)) return {};
    const bool driver = record == static_cast<unsigned char *>(car) + transport.rail_driver;
    if (!driver) {
        void *const *persons = nullptr;
        auto n = transport.roster(car, &persons);
        if (!persons || n > 65536 || std::find(persons, persons + n, record) == persons + n) return {};
    }
    void *model = RailField<void *>(record, transport.model);
    if (!model) return {};
    int state = RailField<int>(record, 0);
    if (state == kRailSuspended) state = RailField<int>(record, transport.saved_state);
    uint32_t flags = MML_TRANSPORT_OCCUPANT_PRESENT;
    if (driver) flags |= MML_TRANSPORT_OCCUPANT_DRIVER;
    if (state == kRailDying) flags |= MML_TRANSPORT_OCCUPANT_DYING;
    if (state == kRailPassengerDead || (state == kRailDriverDead && driver)) flags |= MML_TRANSPORT_OCCUPANT_DEAD;
    return {sizeof(MmlTransportOccupant), MML_TRANSPORT_RAIL, flags, car, model, record, nullptr,
            RailField<int>(record, transport.wagon)};
}

} // namespace

bool EngineTransportBind(const MmlEngineTransport *api) {
    if (!api || api->size < sizeof *api || !api->driver_model || !api->passenger_model || !api->killed ||
        !api->rail_driver || !api->model || !api->wagon || !api->saved_state || !api->roster) return false;
    transport = *api;
    return true;
}
bool TrafficDriverAvailable(void *car) {
    if (!car || !EngineTransportReady()) return false;
    void *const *data = nullptr;
    auto n = engine::world.objects(MML_ENGINE_TRAFFIC, &data);
    if (!data || n > 65536) return false;
    for (unsigned i = 0; i < n; ++i) {
        auto *r = data[i];
        if (r && engine::world.traffic_car(r) == car)
            return !RailField<void *>(r, transport.passenger_model) &&
                   FrameIsOn(RailField<void *>(r, transport.driver_model)) == 1;
    }
    return false;
}
bool EngineTransportReady() {
    return transport.size && engine::world.objects && engine::world.traffic_car &&
           EngineRailwayReady() && engine::combatReady();
}
uint32_t TransportOccupantFlags(const MmlTransportOccupant *o) {
    if (!o || !engine::ready() || !transport.size) return 0;
    __try {
        if (o->size < offsetof(MmlTransportOccupant, shot_id) || !o->carrier || !o->identity || !o->model) return 0;
        MmlTransportOccupant now{};
        if (o->kind == MML_TRANSPORT_ROAD) now = TrafficOccupant(o->carrier, o->model);
        if (o->kind == MML_TRANSPORT_RAIL) now = RailOccupant(o->carrier, const_cast<void *>(o->identity));
        return now.identity == o->identity && now.model == o->model ? now.flags : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void TransportObserveHumanHit() { if (g_shot) g_shot->human_hit = 1; }

void EngineOccupant(unsigned kind, void *carrier, void *subject, void *clone) {
    const auto type = clone ? MML_EVENT_TRAFFIC_DRIVER_CLONE : MML_EVENT_TRANSPORT_OCCUPANT_KILL;
    if (!transport.size || !engine::ready() || (!g_shot && !Subscribed(type))) return;
    auto o = kind == MML_TRANSPORT_ROAD ? TrafficOccupant(carrier, subject) : RailOccupant(carrier, subject);
    if (!o.identity || (clone && !(o.flags & MML_TRANSPORT_OCCUPANT_DRIVER))) return;
    o.clone = clone;
    Notify(type, o);
}
void EngineShotBegin(MmlEngineShot *s, unsigned kind, void *carrier, int type,
                     const void *direction, const void *origin, float damage, void *attacker) {
    *s = {};
    s->previous = g_shot;
    g_shot = nullptr;
    if (!transport.size || type || !direction || !origin || !(damage > 0) || !std::isfinite(damage) ||
        !engine::ready() || !Subscribed(MML_EVENT_TRANSPORT_SHOT)) return;
    memcpy(s->origin, origin, sizeof s->origin);
    memcpy(s->direction, direction, sizeof s->direction);
    for (int i = 0; i < 3; ++i) if (!std::isfinite(s->origin[i]) || !std::isfinite(s->direction[i])) return;
    if (++g_shotSequence == 0) ++g_shotSequence;
    s->id = g_shotSequence;
    s->kind = kind;
    s->carrier = carrier;
    s->attacker = attacker;
    s->damage = damage;
    g_shot = s;
}
void EngineShotEnd(MmlEngineShot *s) {
    g_shot = s->previous;
    if (!s->id) return;
    MmlTransportShot shot{sizeof shot, s->id, s->kind, s->carrier, s->occupant_model, s->attacker,
                          {s->origin[0], s->origin[1], s->origin[2]},
                          {s->direction[0], s->direction[1], s->direction[2]}, s->damage, s->human_hit};
    MmlEvent event{};
    event.size = sizeof event;
    event.type = MML_EVENT_TRANSPORT_SHOT;
    event.transport_shot = &shot;
    Dispatch(event);
}

bool EngineRailwayReady() {
    const auto *r = engine::world.railway;
    return r && r->size >= sizeof *r && r->nearest && r->platform && r->ray && r->stride &&
           engine::world.frames && EngineCollisionReady();
}
#endif

int RailwayMotionState(void *railway, MmlRailwayMotionState *state) {
    if (!RailwayBound() || !railway || !state) return 0;
    __try {
        if (state->size < sizeof *state || !IsRailway(railway)) return 0;
        *state = {sizeof *state, RailField<float>(railway, Rail().speed), RailField<float>(railway, Rail().target),
                  RailField<int>(railway, Rail().phase)};
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int RailwayCarriageAt(void *railway, const MmlVec3 *world) {
    if (!RailwayBound() || !world) return -1;
    __try {
        if (!IsRailway(railway) || !Finite(*world)) return -1;
        const int carriage = Nearest(railway, world);
        return HasCarriage(railway, carriage) ? carriage : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void *RailwayCarriageFrame(void *railway, int carriage, float *speed) {
    if (!RailwayBound()) return nullptr;
    __try {
        if (!HasCarriage(railway, carriage)) return nullptr;
        void *frame = CarriageFrame(railway, carriage);
        if (frame && speed) *speed = RailField<float>(railway, Rail().speed);
        return frame;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

int RailwayCabinRay(void *railway, int carriage, const MmlVec3 *from, const MmlVec3 *to,
                   MmlVec3 *point, MmlVec3 *normal) {
    if (!RailwayBound() || !from || !to || !point || !normal) return 0;
    __try {
        if (!HasCarriage(railway, carriage) || !Finite(*from) || !Finite(*to)) return 0;
        auto *grids = RailField<uint8_t *>(railway, Rail().grids);
        void *collision = GridCollision();
        if (!grids || !collision) return 0;
        const MmlVec3 delta{to->x - from->x, to->y - from->y, to->z - from->z};
        if (!Finite(delta) || (delta.x == 0 && delta.y == 0 && delta.z == 0)) return 0;
        MmlVec3 hit{}, direction{};
        if (!GridRay(collision, grids + Rail().stride * carriage, from, delta, hit, direction)) return 0;
        *point = hit;
        *normal = direction;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

void *RailwayPassenger(void *human, int *carriage) {
    if (!RailwayBound()) return nullptr;
    __try {
        if (!IsHuman(human)) return nullptr;
        void *railway = RailField<void *>(human, Rail().current);
        if (!IsRailway(railway)) return nullptr;
        if (carriage) *carriage = RailField<int>(human, Rail().carriage);
        return railway;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

int RailwaySetPassenger(void *human, void *railway, int carriage) {
    if (!RailwayBound()) return 0;
    __try {
        if (!IsHuman(human)) return 0;
        auto &current = RailField<void *>(human, Rail().current);
        auto &pending = RailField<void *>(human, Rail().pending);
        if (railway) {
            if (!HasCarriage(railway, carriage)) return 0;
            if (current == railway) return RailField<int>(human, Rail().carriage) == carriage;
            if (current || (pending && pending != railway) ||
                !CarriageFrame(railway, carriage) || !RailField<uint8_t *>(railway, Rail().grids)) return 0;
            RailField<int>(human, Rail().carriage) = carriage;
            pending = railway;
        } else if (!IsRailway(current)) {
            return 0;
        }
        PlatformTransition(human, railway != nullptr);
        if (current != railway) return 0;
        // The native transition updates the model before relinking it. Invalidate the
        // descendant poses computed under that intermediate parent before SDK readers use them.
        if (void *model = RailFrame(human)) RefreshRider(model);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

} // namespace host

#ifdef MML_ENGINE_PORT
int __cdecl mml_engine_bind_transport(const MmlEngineTransport *api) {
    return !host::MainThread() && host::EngineTransportBind(api);
}
void __cdecl mml_engine_occupant(unsigned kind, void *carrier, void *subject, void *clone) {
    host::EngineOccupant(kind, carrier, subject, clone);
}
void __cdecl mml_engine_shot_begin(MmlEngineShot *s, unsigned kind, void *carrier, int type,
    const void *direction, const void *origin, float damage, void *attacker) {
    host::EngineShotBegin(s, kind, carrier, type, direction, origin, damage, attacker);
}
void __cdecl mml_engine_shot_end(MmlEngineShot *shot) { host::EngineShotEnd(shot); }
#endif
