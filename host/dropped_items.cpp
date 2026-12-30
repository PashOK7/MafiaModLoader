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
#include <cctype>
#include <climits>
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

bool ValidateSpawnArgs(int item, int tableCount, const MmlVec3 *position,
                       const float rotation[4], float outQuat[4]) {
    if (!position || !outQuat || item <= 1 || tableCount <= 2 || item >= tableCount) return false;
    if (!std::isfinite(position->x) || !std::isfinite(position->y) || !std::isfinite(position->z)) return false;
    if (!rotation) {
        outQuat[0] = 1.0f; outQuat[1] = 0.0f; outQuat[2] = 0.0f; outQuat[3] = 0.0f;
        return true;
    }
    for (int i = 0; i < 4; ++i) {
        if (!std::isfinite(rotation[i])) return false;
    }
    const double n2 = static_cast<double>(rotation[0]) * rotation[0] +
                      static_cast<double>(rotation[1]) * rotation[1] +
                      static_cast<double>(rotation[2]) * rotation[2] +
                      static_cast<double>(rotation[3]) * rotation[3];
    if (!std::isfinite(n2) || n2 <= 1e-12) {
        outQuat[0] = 1.0f; outQuat[1] = 0.0f; outQuat[2] = 0.0f; outQuat[3] = 0.0f;
        return true;
    }
    const double inv = 1.0 / std::sqrt(n2);
    for (int i = 0; i < 4; ++i) {
        const float c = static_cast<float>(static_cast<double>(rotation[i]) * inv);
        if (!std::isfinite(c)) return false;
        outQuat[i] = c;
    }
    return true;
}

bool NormalizeItemModelName(const char *raw, size_t rawCap, char *out, size_t outCap) {
    if (!raw || !out || rawCap == 0 || outCap < 6) return false;
    size_t len = 0;
    while (len < rawCap && raw[len] != '\0') ++len;
    while (len > 0 && (raw[len - 1] == ' ' || raw[len - 1] == '\t' ||
                       raw[len - 1] == '\r' || raw[len - 1] == '\n')) --len;
    if (len == 0) return false;
    for (size_t i = 0; i < len; ++i) {
        const unsigned char ch = static_cast<unsigned char>(raw[i]);
        if (ch < 0x20u || ch == 0x7Fu) return false;
    }
    bool hasExt = false;
    if (len >= 4) {
        const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(raw[len - 4])));
        const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(raw[len - 3])));
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(raw[len - 2])));
        const char d = static_cast<char>(std::tolower(static_cast<unsigned char>(raw[len - 1])));
        hasExt = (a == '.' && b == '4' && c == 'd' && d == 's');
    }
    const size_t total = len + (hasExt ? 0u : 4u);
    if (total + 1u > outCap) return false;
    std::memcpy(out, raw, len);
    if (!hasExt) std::memcpy(out + len, ".4ds", 4);
    out[total] = '\0';
    return true;
}

uint32_t ResolveSpawnAmmo(int requested, int32_t defVal) {
    if (requested >= 0) return static_cast<uint32_t>(requested);
    return defVal > 0 ? static_cast<uint32_t>(defVal) : 0u;
}

void InitSpawnedPickup(Pickup &pickup, void *frame, const MmlVec3 &pos,
                       uint32_t item, uint32_t loaded, uint32_t reserve) {
    std::memset(&pickup, 0, sizeof(pickup));
    pickup.position = {pos.x, pos.y + 0.4f, pos.z};
    pickup.reachSquared = 0.5f;
    pickup.flags = 3u;
    pickup.frame = frame;
    pickup.item = item;
    pickup.loaded = loaded;
    pickup.reserve = reserve;
    pickup.self = &pickup;
}

bool DroppedItemSpawnReady() {
#ifdef MML_ENGINE_PORT
    const auto &w = engine::world;
    return EngineDropsReady() && EngineUseAddReady() && w.scene &&
           w.frames && w.frames->access && w.frames->update &&
           w.inventory && w.inventory->size >= offsetof(MmlEngineInventory, publish) &&
           w.inventory->table && w.inventory->allocate &&
           w.resources && w.resources->size >= offsetof(MmlEngineResources, create_show) &&
           w.resources->create && w.resources->model && w.resources->sector &&
           w.factory && w.factory->size >= offsetof(MmlEngineActors, orient) &&
           w.factory->release && w.factory->unlink;
#else
    return g_available && game::g_exe && E().items && E().gameNew &&
           E().i3dDriver && E().drvCreateFrame && E().modelCache && E().modelOpen &&
           E().frameSetPos && E().sceneMoved && E().frameBounds && oAdd;
#endif
}

#ifndef MML_ENGINE_PORT
template <class F> bool GuardedDropped(const F &f) {
    __try { f(); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#endif

uint32_t DroppedItemSpawn(MmlMod *mod, int item, int loaded, int reserve,
                          const MmlVec3 *position, const float rotation[4]) {
    (void)mod;
    if (!position || !OnThread() || MissionState() != MML_MISSION_RUNNING || g_settling != 0 ||
        !DroppedItemSpawnReady()) return 0u;
    float normQuat[4]{};
    char rawModel[40]{};
    char modelBuf[64]{};
    int32_t defLoaded = 0, defReserve = 0;
#ifdef MML_ENGINE_PORT
    void *scene = nullptr;
    if (!EngineUseHasRegistry() || !engine::attempt([&] { scene = engine::world.scene(); }) || !scene) return 0u;
    const void *tablePtr = nullptr;
    unsigned countUnsigned = 0u;
    if (!engine::attempt([&] { countUnsigned = engine::world.inventory->table(&tablePtr); })) return 0u;
    const int count = countUnsigned > static_cast<unsigned>(INT_MAX) ? INT_MAX : static_cast<int>(countUnsigned);
    if (!tablePtr || !ValidateSpawnArgs(item, count, position, rotation, normQuat)) return 0u;
    const uintptr_t recAddr = reinterpret_cast<uintptr_t>(tablePtr) + static_cast<size_t>(item) * 188u;
    if (!MemRead(recAddr + 0x24u, rawModel, sizeof(rawModel)) ||
        !MemRead(recAddr + 0x60u, &defLoaded, sizeof(defLoaded)) ||
        !MemRead(recAddr + 0x64u, &defReserve, sizeof(defReserve))) return 0u;
    if (!NormalizeItemModelName(rawModel, sizeof(rawModel), modelBuf, sizeof(modelBuf))) return 0u;
    const uint32_t finalLoaded = ResolveSpawnAmmo(loaded, defLoaded);
    const uint32_t finalReserve = ResolveSpawnAmmo(reserve, defReserve);
    void *frame = nullptr;
    int opened = -1;
    bool placed = false;
    auto releaseFrame = [&] {
        if (!frame) return;
        if (placed) engine::attempt([&] { engine::world.factory->unlink(frame); });
        engine::attempt([&] { engine::world.factory->release(frame); });
        frame = nullptr;
    };
    if (!engine::attempt([&] {
        frame = engine::world.resources->create(9);
        if (frame) opened = engine::world.resources->model(frame, modelBuf);
    }) || !frame || opened != 0) {
        releaseFrame();
        return 0u;
    }
    const V3 vpos{position->x, position->y, position->z};
    const Q desired{normQuat[0], normQuat[1], normQuat[2], normQuat[3]};
    const V3 scale{1.0f, 1.0f, 1.0f};
    if (!engine::attempt([&] {
        placed = engine::placeFrame(frame, &vpos, &desired, &scale);
        if (placed) engine::world.resources->sector(frame);
    }) || !placed) {
        releaseFrame();
        return 0u;
    }
    Pickup *pickup = nullptr;
    if (!engine::attempt([&] {
        pickup = static_cast<Pickup *>(engine::world.inventory->allocate(static_cast<unsigned>(sizeof(Pickup))));
    }) || !pickup) {
        releaseFrame();
        return 0u;
    }
    InitSpawnedPickup(*pickup, frame, *position, static_cast<uint32_t>(item), finalLoaded, finalReserve);
    if (!EngineUseAdd(pickup)) {
        releaseFrame();
        return 0u;
    }
#else
    void *world = game::Game();
    void *mission = game::Mission();
    void *scene = nullptr;
    void *driver = nullptr;
    if (!world || !mission ||
        !GuardedDropped([&] {
            scene = game::at<void *>(mission, game::kMissionScene);
            driver = *reinterpret_cast<void **>(E().i3dDriver);
        }) || !scene || !driver) return 0u;
    uint8_t *tablePtr = nullptr;
    int count = 0;
    if (!MemRead(E().items, &tablePtr, sizeof(tablePtr)) ||
        !MemRead(E().items + sizeof(void *), &count, sizeof(count))) return 0u;
    if (!tablePtr || !ValidateSpawnArgs(item, count, position, rotation, normQuat)) return 0u;
    const uintptr_t recAddr = reinterpret_cast<uintptr_t>(tablePtr) + static_cast<size_t>(item) * 188u;
    if (!MemRead(recAddr + 0x24u, rawModel, sizeof(rawModel)) ||
        !MemRead(recAddr + 0x60u, &defLoaded, sizeof(defLoaded)) ||
        !MemRead(recAddr + 0x64u, &defReserve, sizeof(defReserve))) return 0u;
    if (!NormalizeItemModelName(rawModel, sizeof(rawModel), modelBuf, sizeof(modelBuf))) return 0u;
    const uint32_t finalLoaded = ResolveSpawnAmmo(loaded, defLoaded);
    const uint32_t finalReserve = ResolveSpawnAmmo(reserve, defReserve);
    using CreateFrameFn = void *(__stdcall *)(void *, int);
    using OpenFn = int(__fastcall *)(uintptr_t, void *, void *, const char *, int, int, int, int);
    using ReleaseFn = int(__stdcall *)(void *);
    using LinkToFn = int(__stdcall *)(void *, void *, uint32_t);
    using UpdateFn = int(__stdcall *)(void *);
    using SetPosFn = void(__fastcall *)(void *, void *, const V3 *);
    using NewFn = void *(__cdecl *)(size_t);
    constexpr int kVtRelease = 0x00, kVtUpdate = 0x18, kVtLinkTo = 0x2C;
    auto vt = [](void *obj, int off) -> void * { return (*reinterpret_cast<void ***>(obj))[off / 4]; };
    void *frame = nullptr;
    int opened = -1;
    bool linkedToScene = false;
    auto releaseFrame = [&] {
        if (!frame) return;
        GuardedDropped([&] { reinterpret_cast<LinkToFn>(vt(frame, kVtLinkTo))(frame, nullptr, 0); });
        if (linkedToScene && scene) {
            GuardedDropped([&] {
                if (game::at<void *>(frame, 0x10C) == scene)
                    reinterpret_cast<int(__stdcall *)(void *, void *)>(vt(scene, 0x60))(scene, frame);
            });
        }
        GuardedDropped([&] { reinterpret_cast<ReleaseFn>(vt(frame, kVtRelease))(frame); });
        frame = nullptr;
        linkedToScene = false;
    };
    if (!GuardedDropped([&] {
        frame = reinterpret_cast<CreateFrameFn>(vt(driver, E().drvCreateFrame))(driver, 9);
        if (frame) opened = reinterpret_cast<OpenFn>(E().modelOpen)(E().modelCache, nullptr, frame, modelBuf, 0, 0, 0, 0);
    }) || !frame || opened != 0) {
        releaseFrame();
        return 0u;
    }
    const V3 vpos{position->x, position->y, position->z};
    const Q desired{normQuat[0], normQuat[1], normQuat[2], normQuat[3]};
    if (!GuardedDropped([&] {
        game::SetLocalRotation(frame, desired);
        float *s = &game::at<float>(frame, game::kFrameScale);
        s[0] = 1.0f; s[1] = 1.0f; s[2] = 1.0f;
        uint32_t &fl = game::at<uint32_t>(frame, game::kFrameFlags);
        fl = (fl & 0xBFFFFEC3u) | 0x40000008u;
        reinterpret_cast<SetPosFn>(E().frameSetPos)(frame, nullptr, &vpos);
        reinterpret_cast<UpdateFn>(vt(frame, kVtUpdate))(frame);
        linkedToScene = true;
        reinterpret_cast<SceneMovedFn>(E().sceneMoved)(scene, nullptr, frame);
    })) {
        releaseFrame();
        return 0u;
    }
    Pickup *pickup = nullptr;
    if (!GuardedDropped([&] {
        pickup = static_cast<Pickup *>(reinterpret_cast<NewFn>(E().gameNew)(sizeof(Pickup)));
    }) || !pickup) {
        releaseFrame();
        return 0u;
    }
    InitSpawnedPickup(*pickup, frame, *position, static_cast<uint32_t>(item), finalLoaded, finalReserve);
    auto *registry = static_cast<uint8_t *>(world) + 0x29EC;
    if (!GuardedDropped([&] { oAdd(registry, pickup); })) {
        releaseFrame();
        return 0u;
    }
#endif
    Registered(pickup, MML_DROP_PICKUP);
    const auto it = std::find_if(g_drops.begin(), g_drops.end(),
                                 [pickup](const Drop &drop) { return drop.pickup == pickup; });
    return it != g_drops.end() ? it->id : 0u;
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
