#include "host.h"
#include <cstring>
#ifdef MML_ENGINE_PORT
#include "../ports/scene.h"
#include "../ports/services.h"
#include "mml/engine_use.h"
#else
#include "mml/game/game.h"
#endif
#include <algorithm>
#include <cmath>
#include <intrin.h>
#include <vector>

namespace host {
namespace {

// S_using_object as constructed by C_drop_in_weapon and the save reader.
struct Pickup {
    MmlVec3 position;
    float reachSquared;
    void *matrix;
    uint32_t flags;
    void *frame, *actor, *owner;
    uintptr_t reserved;   // scripted flag and alignment up to S_GameItem
    uint32_t item, loaded, reserve;
    Pickup *self;
};
static_assert(sizeof(Pickup) == (sizeof(void *) == 8 ? 0x58 : 0x38));
static_assert(offsetof(Pickup, item) == (sizeof(void *) == 8 ? 0x40 : 0x28));
static_assert(offsetof(Pickup, self) == (sizeof(void *) == 8 ? 0x50 : 0x34));

struct Drop {
    uint32_t id, phase;
    Pickup *pickup;
    MmlMod *owner = nullptr;
    MmlMod *holder = nullptr;
    uint32_t releaseSequence = 0;
    MmlVec3 releaseVelocity{};
    int impactGroup = -1;
};
std::vector<Drop> g_drops;
uint32_t g_lastId;
uint32_t g_settling;
bool g_available;

#ifdef MML_ENGINE_PORT
MmlEngineDrops api{};
template<class T> T DropRead(void *obj, size_t field) {
    T value;
    std::memcpy(&value, static_cast<unsigned char *>(obj) + field, sizeof value);
    return value;
}
#else
using RegisterFn = int(__thiscall *)(void *, Pickup *);
using UnregisterFn = void(__thiscall *)(void *, Pickup *);
using StateFn = void(__thiscall *)(void *);
using BoundsFn = void(__stdcall *)(void *);
using SetStateFn = void(__thiscall *)(void *, int);
using SceneMovedFn = int(__fastcall *)(void *, void *, void *);
RegisterFn oAdd;
UnregisterFn oDelete;
StateFn oState;

const game::ExeBuild &E() { return game::Exe(); }
#endif
bool OnThread() { return g_available && GetCurrentThreadId() == MainThread(); }

auto ById(uint32_t id) {
    return std::find_if(g_drops.begin(), g_drops.end(), [id](const Drop &drop) { return drop.id == id; });
}

// Saved pickups have no flying actor. Recover the group assigned by DropOutItems
// from its original inventory ID.
int SavedImpactGroup(uint16_t item) {
    switch (item) {
    case 2: case 3: case 20: case 25: case 29: case 31: return 11;
    case 4: case 28: return 10;
    case 5: case 10: case 11: case 12: case 13: case 14: return 12;
    case 6: case 7: case 8: case 9: return 9;
    case 15: return 0;
    case 17: return 3;
    case 18: return 8;
    default: return -1;
    }
}

void Registered(Pickup *pickup, uint32_t phase) {
    if (!pickup || !static_cast<uint16_t>(pickup->item) || !pickup->frame || pickup->self != pickup) return;
    if (phase == MML_DROP_PICKUP && g_settling) {
        const auto it = ById(g_settling);
        if (it != g_drops.end()) {
            it->pickup = pickup;
            it->phase = MML_DROP_PICKUP;
            return;
        }
    }
    const auto it = std::find_if(g_drops.begin(), g_drops.end(),
                                 [pickup](const Drop &drop) { return drop.pickup == pickup; });
    if (it != g_drops.end()) return;
    if (++g_lastId == 0) ++g_lastId;
    auto &drop = g_drops.emplace_back(Drop{g_lastId, phase, pickup});
    if (pickup->actor) {
#ifdef MML_ENGINE_PORT
        drop.impactGroup = DropRead<int>(pickup->actor, api.impact_group);
#else
        drop.impactGroup = game::at<int>(pickup->actor, game::PublicPhysics().impactGroup);
#endif
    } else {
        drop.impactGroup = SavedImpactGroup(static_cast<uint16_t>(pickup->item));
    }
}

void Unregistered(Pickup *pickup) {
    const auto it = std::find_if(g_drops.begin(), g_drops.end(),
                                 [pickup](const Drop &drop) { return drop.pickup == pickup; });
    if (it != g_drops.end()) {
        if (it->id == g_settling) it->pickup = nullptr;
        else g_drops.erase(it);
    }
}

uint32_t BeginSettle(void *actor) {
    // The native callback unregisters the embedded record first and registers a new one
    // for the same frame and item. Retain the identity while no record is registered.
    const auto it = std::find_if(g_drops.begin(), g_drops.end(), [actor](const Drop &drop) {
        return drop.pickup && drop.pickup->actor == actor;
    });
    const uint32_t id = it == g_drops.end() ? 0 : it->id;
    const uint32_t previous = g_settling;
    g_settling = id;
    return previous;
}
void EndSettle(uint32_t previous) {
    const auto id = g_settling;
    g_settling = previous;
    const auto settled = ById(id);
    if (settled != g_drops.end() && !settled->pickup) g_drops.erase(settled);
}

#ifndef MML_ENGINE_PORT
int __fastcall Add(void *registry, void *, Pickup *pickup) {
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const int result = oAdd(registry, pickup);
    if (!OnThread()) return result;
    if (caller != E().droppedSettleReturn && caller != E().droppedAddReturn && caller != E().droppedLoadReturn)
        return result;
    Registered(pickup, pickup->actor ? MML_DROP_FLYING :
        caller == E().droppedLoadReturn ? MML_DROP_RESTORED : MML_DROP_PICKUP);
    return result;
}

void __fastcall Delete(void *registry, void *, Pickup *pickup) {
    if (OnThread()) Unregistered(pickup);
    oDelete(registry, pickup);
}

void __fastcall StateChanged(void *actor, void *) {
    if (!OnThread() || game::at<int>(actor, game::kActorActState) != game::kActStateAsleep) {
        oState(actor);
        return;
    }
    const auto previous = BeginSettle(actor);
    oState(actor);
    EndSettle(previous);
}
#endif

bool Snapshot(const Drop &drop, MmlDroppedItem *out) {
    if (!drop.pickup) return false;
    const Pickup &pickup = *drop.pickup;
    MmlDroppedItem value{};
    value.size = sizeof value;
    value.id = drop.id;
    value.phase = drop.phase;
    value.controlled = drop.owner != nullptr;
    value.held = drop.holder != nullptr;
    value.release_sequence = drop.releaseSequence;
    value.release_velocity = drop.releaseVelocity;
    value.item = static_cast<uint16_t>(pickup.item);
    value.loaded = pickup.loaded;
    value.reserve = pickup.reserve;
    value.frame = pickup.frame;
#ifdef MML_ENGINE_PORT
    float rows[16];
    const float *world = engine::matrix(pickup.frame, rows) ? rows : nullptr;
#else
    const float *world = game::WorldMatrix(pickup.frame);
#endif
    if (!world) return false;
    value.position = {world[12], world[13], world[14]};
    const Q orientation = QuatOf(M3::FromWorld(world));
    value.rotation[0] = orientation.w;
    value.rotation[1] = orientation.x;
    value.rotation[2] = orientation.y;
    value.rotation[3] = orientation.z;
#ifdef MML_ENGINE_PORT
    const auto *bounds = engine::world.frames->local_box(pickup.frame);
    if (!bounds) return false;
    value.bounds_min = {bounds[0], bounds[1], bounds[2]};
    value.bounds_max = {bounds[3], bounds[4], bounds[5]};
    if (pickup.actor) {
        value.linear = DropRead<MmlVec3>(pickup.actor, api.velocity);
        value.angular = DropRead<MmlVec3>(pickup.actor, api.velocity + sizeof(MmlVec3));
    }
#else
    if ((game::at<uint32_t>(pickup.frame, game::kFrameFlags) & 0x40) == 0)
        reinterpret_cast<BoundsFn>(E().frameBounds)(pickup.frame);
    value.bounds_min = game::at<MmlVec3>(pickup.frame, 0xB0);
    value.bounds_max = game::at<MmlVec3>(pickup.frame, 0xBC);
    if (pickup.actor) {
        value.linear = game::at<MmlVec3>(pickup.actor, E().droppedVelocity);
        value.angular = game::at<MmlVec3>(pickup.actor, E().droppedVelocity + sizeof(MmlVec3));
    }
#endif
    *out = value;
    return true;
}

void ReleaseHold(Drop &drop, const MmlVec3 &velocity) {
    drop.holder = nullptr;
    drop.releaseVelocity = velocity;
    if (++drop.releaseSequence == 0) ++drop.releaseSequence;
}

void Settle(Pickup *pickup) {
#ifdef MML_ENGINE_PORT
    if (pickup->actor) api.settle(pickup->actor);
#else
    if (pickup->actor) reinterpret_cast<SetStateFn>(E().actorSetState)(pickup->actor, game::kActStateAsleep);
#endif
}

} // namespace

#ifdef MML_ENGINE_PORT
bool EngineDropsBind(const MmlEngineDrops *bindings) {
    if (!bindings || bindings->size < sizeof api || bindings->record_size != sizeof(Pickup) ||
        !bindings->settle || !bindings->collect || !bindings->velocity || !bindings->impact_group) return false;
    api = *bindings;
    g_available = true;
    return true;
}
bool EngineDropsReady() {
    const auto &w = engine::world;
    return g_available && w.frames && w.frames->size >= sizeof(*w.frames) && w.frames->local_box &&
           w.vehicle && w.alive && w.parent && w.resources && w.resources->sector && w.player && w.frame;
}
unsigned EngineDropEvent(unsigned action, void *object, unsigned previous) {
    if (!OnThread()) return 0;
    auto *p = static_cast<Pickup *>(object);
    switch (action) {
    case MML_ENGINE_DROP_FLIGHT: Registered(p, MML_DROP_FLYING); break;
    case MML_ENGINE_DROP_SETTLED: Registered(p, MML_DROP_PICKUP); break;
    case MML_ENGINE_DROP_RESTORED: Registered(p, MML_DROP_RESTORED); break;
    case MML_ENGINE_DROP_ERASE: Unregistered(p); break;
    case MML_ENGINE_DROP_CLEAR: DroppedItemsReset(); break;
    case MML_ENGINE_DROP_BEGIN: return BeginSettle(object);
    case MML_ENGINE_DROP_END: EndSettle(previous); break;
    }
    return 0;
}
#else
void DroppedItemsInit() {
    if (!game::g_exe || !E().droppedState) return;
    std::string error;
    g_available =
        HookAdd(nullptr, E().uoAdd, reinterpret_cast<void *>(&Add), reinterpret_cast<void **>(&oAdd), &error) &&
        HookAdd(nullptr, E().uoDel, reinterpret_cast<void *>(&Delete), reinterpret_cast<void **>(&oDelete), &error) &&
        HookAdd(nullptr, E().droppedState, reinterpret_cast<void *>(&StateChanged), reinterpret_cast<void **>(&oState), &error);
    if (!g_available) HWARN("dropped items: %s", error.c_str());
}
#endif

void DroppedItemsReset() { g_drops.clear(); g_settling = 0; }
bool DroppedItemImpactGroup(MmlMod *mod, void *frame, int *group) {
    const auto it = std::find_if(g_drops.begin(), g_drops.end(), [mod, frame](const Drop &drop) {
        return drop.owner == mod && !drop.holder && drop.pickup && drop.pickup->frame == frame;
    });
    if (it == g_drops.end()) return false;
    *group = it->impactGroup;
    return true;
}

void DroppedItemsModGone(MmlMod *mod) {
    for (Drop &drop : g_drops) {
        if (drop.owner == mod) drop.owner = nullptr;
        if (drop.holder == mod) ReleaseHold(drop, {});
    }
}

int DroppedItems(MmlDroppedItem *out, int capacity) {
    if (!OnThread() || capacity < 0 || (!out && capacity != 0)) return -1;
    if (!out) return static_cast<int>(g_drops.size());
    int count = 0;
    for (const Drop &drop : g_drops) {
        if (count == capacity) break;
        if (Snapshot(drop, out + count)) ++count;
    }
    return count;
}

int DroppedItemState(uint32_t id, MmlDroppedItem *out) {
    if (!OnThread() || !out || out->size < sizeof *out) return 0;
    const auto it = ById(id);
    return it != g_drops.end() && Snapshot(*it, out);
}

int DroppedItemControl(MmlMod *mod, uint32_t id, bool enabled) {
    if (!OnThread() || !mod) return 0;
    const auto it = ById(id);
    if (it == g_drops.end() || !it->pickup || (it->owner && it->owner != mod)) return 0;
    if (!enabled) {
        if (it->owner != mod) return 0;
        it->owner = nullptr;
        return 1;
    }
    if (MissionState() != MML_MISSION_RUNNING) return 0;
    it->owner = mod;
    Settle(it->pickup);
    return 1;
}

int DroppedItemPose(MmlMod *mod, uint32_t id, const MmlVec3 *position, const float rotation[4]) {
    if (!OnThread() || !mod || !position || !rotation || MissionState() != MML_MISSION_RUNNING) return 0;
    const auto it = ById(id);
    if (it == g_drops.end() || !it->pickup || it->pickup->actor ||
        (it->holder ? it->holder != mod : it->owner != mod)) return 0;
    const float length = std::hypot(std::hypot(rotation[0], rotation[1]), std::hypot(rotation[2], rotation[3]));
    if (!std::isfinite(length) || length < 1e-6f) return 0;
    const Q desired{rotation[0] / length, rotation[1] / length, rotation[2] / length, rotation[3] / length};
    Pickup &pickup = *it->pickup;
    void *frame = pickup.frame;
    MmlVec3 local{};
#ifdef MML_ENGINE_PORT
    if (!engine::localPoint(frame, position, &local)) return 0;
    Q localRotation = desired;
    void *parent = nullptr;
    if (!engine::parentOf(frame, &parent)) return 0;
    if (parent) {
        float rows[16], parentRows[16];
        QuatMatrix(desired, rows);
        if (!engine::matrix(parent, parentRows)) return 0;
        localRotation = QuatOf(M3::FromWorld(rows) * M3::FromWorld(parentRows).T());
    }
    const V3 pos{local.x, local.y, local.z};
    if (!engine::placeFrame(frame, &pos, &localRotation, nullptr)) return 0;
    engine::world.resources->sector(frame);
#else
    if (!FrameWorldToParent(frame, position, &local)) return 0;
    Q localRotation = desired;
    if (void *parent = FrameParent(frame)) {
        float rows[16];
        QuatMatrix(desired, rows);
        localRotation = QuatOf(M3::FromWorld(rows) * M3::FromWorld(game::WorldMatrix(parent)).T());
    }
    const float quaternion[] = {localRotation.w, localRotation.x, localRotation.y, localRotation.z};
    if (!FrameLocalWrite(frame, &local, quaternion) || !FrameRefresh(frame, false)) return 0;
    if (void *scene = game::at<void *>(game::Mission(), game::kMissionScene))
        reinterpret_cast<SceneMovedFn>(E().sceneMoved)(scene, nullptr, frame);
#endif
    // World position in the action registry. The original dropped-item update uses this
    // offset so the native pickup prompt can find the item above floor level.
    pickup.position = {position->x, position->y + 0.4f, position->z};
    return 1;
}

int DroppedItemGrab(MmlMod *mod, uint32_t id, bool held, const MmlVec3 *velocity) {
    if (!OnThread() || !mod) return 0;
    const auto it = ById(id);
    if (it == g_drops.end() || !it->pickup || (it->holder && it->holder != mod)) return 0;
    if (held) {
        if (MissionState() != MML_MISSION_RUNNING) return 0;
        it->holder = mod;
        Settle(it->pickup);
        return 1;
    }
    if (it->holder != mod) return 0;
    MmlVec3 release = velocity ? *velocity : MmlVec3{};
    const float speed = std::hypot(release.x, release.y, release.z);
    if (!std::isfinite(speed)) return 0;
    if (speed > 12.f) release = {release.x * 12.f / speed, release.y * 12.f / speed, release.z * 12.f / speed};
    ReleaseHold(*it, release);
    return 1;
}

int DroppedItemPickup(MmlMod *mod, uint32_t id) {
    if (!OnThread() || MissionState() != MML_MISSION_RUNNING) return 0;
    const auto it = ById(id);
    if (it == g_drops.end() || !it->pickup || it->pickup->actor || (it->holder && it->holder != mod)) return 0;
#ifdef MML_ENGINE_PORT
    void *player = engine::player();
    if (!player || !engine::world.alive(player) || engine::world.vehicle(player)) return 0;
    float pose[16];
    if (!engine::matrix(engine::world.frame(player), pose)) return 0;
#else
    void *player = game::Player();
    void *world = game::Game();
    if (!player || !world || !game::at<uint8_t>(player, game::kActorAlive) ||
        game::at<void *>(player, game::kHumanVehicle)) return 0;
    void *playerFrame = game::at<void *>(player, game::kActorFrame);
    if (!playerFrame) return 0;
    const float *pose = game::WorldMatrix(playerFrame);
#endif
    Pickup *pickup = it->pickup;
    const V3 distance{pickup->position.x - pose[12], pickup->position.y - pose[13], pickup->position.z - pose[14]};
    if (!(Dot(distance, distance) <= 4.f)) return 0;
#ifdef MML_ENGINE_PORT
    return api.collect(player, pickup);
#else
    // The fourth word in the world record points back to the pickup. Inventory slots must
    // not retain a pointer to a record the registry is about to free.
    uint32_t inventoryItem[] = {pickup->item, pickup->loaded, pickup->reserve, 0};
    using InsertFn = uint8_t(__thiscall *)(void *, uint32_t *, int);
    auto *inventory = static_cast<uint8_t *>(player) + game::kHumanInventory;
    if (!reinterpret_cast<InsertFn>(E().droppedInventoryInsert)(inventory, inventoryItem, 0)) return 0;
    auto *registry = static_cast<uint8_t *>(world) + 0x29EC;
    reinterpret_cast<UnregisterFn>(E().uoDel)(registry, pickup);
    reinterpret_cast<StateFn>(E().droppedWeaponChanged)(player);
    return 1;
#endif
}

} // namespace host

#ifdef MML_ENGINE_PORT
int __cdecl mml_engine_bind_drops(const MmlEngineDrops *p) {
    return !host::MainThread() && host::EngineDropsBind(p);
}
unsigned __cdecl mml_engine_drop(unsigned action, void *object, unsigned previous) {
    return host::EngineDropEvent(action, object, previous);
}
#endif
