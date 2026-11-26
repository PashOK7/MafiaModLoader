#include "host.h"
#include "mml/game/game.h"
#include <cmath>
#include <cstring>

namespace host {
namespace {

constexpr int kTrafficActive = 0, kTrafficCar = 12, kTrafficDriver = 28, kTrafficPassenger = 32;
constexpr int kRailRoster = 0x254, kRailDriver = 0x2B0;
constexpr int kRailState = 0, kRailModel = 4, kRailCarriage = 0x18, kRailSavedState = 0x44;
constexpr int kRailDying = 17, kRailPassengerDead = 18, kRailDriverDead = 20, kRailSuspended = 22;
constexpr int kRailGrid = 0xFC, kRailGridStride = 16, kRailSpeed = 0xD4;
constexpr int kRailTargetSpeed = 0xD0, kRailPhase = 0xDC;
constexpr int kHumanPendingVehicle = 0x9C, kHumanCarriage = 0x584;
bool g_killHooks, g_cloneHook, g_shotHooks;
using HitFn = int(__fastcall *)(void *, void *, int, MmlVec3 *, MmlVec3 *, MmlVec3 *, float, void *, int, void *);
HitFn oCarHit, oRailHit;
thread_local MmlTransportShot *g_shot;
uint32_t g_shotSequence;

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

bool IsRailway(void *railway) {
    return railway && game::at<int>(railway, game::kActorType) == MML_ACTOR_RAILWAY;
}

bool IsHuman(void *human) {
    if (!human) return false;
    const int kind = game::at<int>(human, game::kActorType);
    return kind == MML_ACTOR_PLAYER || kind == MML_ACTOR_HUMAN;
}

bool HasCarriage(void *railway, int carriage) {
    return carriage >= 0 && IsRailway(railway) && carriage <= game::at<int>(railway, game::kRailwayVagonCount);
}

void *CarriageFrame(void *railway, int carriage) {
    if (!carriage) return game::at<void *>(railway, game::kActorFrame);
    const auto *frames = game::at<void **>(railway, game::kRailwayVagons);
    return frames ? frames[carriage - 1] : nullptr;
}

bool Finite(const MmlVec3 &v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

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

bool TrafficHasCar(void *car) {
    return game::g_exe && car && FindInRoster(game::Exe().trafficElements, [car](void *record) { return TrafficRecord(record, car); });
}

int RailwayMotionState(void *railway, MmlRailwayMotionState *state) {
    if (!game::g_exe || !railway || !state) return 0;
    __try {
        if (state->size < sizeof *state || !IsRailway(railway)) return 0;
        *state = {sizeof *state, game::at<float>(railway, kRailSpeed), game::at<float>(railway, kRailTargetSpeed),
                  game::at<int>(railway, kRailPhase)};
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int RailwayCarriageAt(void *railway, const MmlVec3 *world) {
    if (!game::g_exe || !world) return -1;
    __try {
        if (!IsRailway(railway) || !Finite(*world)) return -1;
        using FindFn = int(__thiscall *)(void *, const MmlVec3 *);
        const int carriage = reinterpret_cast<FindFn>(game::Exe().tramCarOf)(railway, world);
        return HasCarriage(railway, carriage) ? carriage : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void *RailwayCarriageFrame(void *railway, int carriage, float *speed) {
    if (!game::g_exe) return nullptr;
    __try {
        if (!HasCarriage(railway, carriage)) return nullptr;
        void *frame = CarriageFrame(railway, carriage);
        if (frame && speed) *speed = game::at<float>(railway, kRailSpeed);
        return frame;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

int RailwayCabinRay(void *railway, int carriage, const MmlVec3 *from, const MmlVec3 *to,
                   MmlVec3 *point, MmlVec3 *normal) {
    if (!game::g_exe || !from || !to || !point || !normal) return 0;
    __try {
        if (!HasCarriage(railway, carriage) || !Finite(*from) || !Finite(*to)) return 0;
        auto *grids = game::at<uint8_t *>(railway, kRailGrid);
        void *collision = game::Collision();
        if (!grids || !collision) return 0;
        const MmlVec3 delta{to->x - from->x, to->y - from->y, to->z - from->z};
        if (!Finite(delta) || (delta.x == 0 && delta.y == 0 && delta.z == 0)) return 0;
        using Ray = void *(__thiscall *)(void *, void *, const MmlVec3 *, const MmlVec3 *, MmlVec3 *, MmlVec3 *, int);
        auto ray = reinterpret_cast<Ray>(game::Exe().testLineInVehicle);
        MmlVec3 hit{}, direction{};
        if (!ray(collision, grids + kRailGridStride * carriage, from, &delta, &hit, &direction, 2)) return 0;
        *point = hit;
        *normal = direction;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

void *RailwayPassenger(void *human, int *carriage) {
    if (!game::g_exe) return nullptr;
    __try {
        if (!IsHuman(human)) return nullptr;
        void *railway = game::at<void *>(human, game::kHumanVehicle);
        if (!IsRailway(railway)) return nullptr;
        if (carriage) *carriage = game::at<int>(human, kHumanCarriage);
        return railway;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

int RailwaySetPassenger(void *human, void *railway, int carriage) {
    if (!game::g_exe) return 0;
    __try {
        if (!IsHuman(human)) return 0;
        auto &current = game::at<void *>(human, game::kHumanVehicle);
        auto &pending = game::at<void *>(human, kHumanPendingVehicle);
        if (railway) {
            if (!HasCarriage(railway, carriage)) return 0;
            if (current == railway) return game::at<int>(human, kHumanCarriage) == carriage;
            if (current || (pending && pending != railway) ||
                !CarriageFrame(railway, carriage) || !game::at<uint8_t *>(railway, kRailGrid)) return 0;
            game::at<int>(human, kHumanCarriage) = carriage;
            pending = railway;
        } else if (!IsRailway(current)) {
            return 0;
        }
        using Platform = void(__thiscall *)(void *, bool);
        reinterpret_cast<Platform>(game::Exe().humanPlatform)(human, railway != nullptr);
        if (current != railway) return 0;
        // The native transition updates the model before relinking it. Invalidate the
        // descendant poses computed under that intermediate parent before SDK readers use them.
        if (void *model = game::at<void *>(human, game::kActorFrame)) FrameRefresh(model, true);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

} // namespace host
