#include "host.h"
#ifdef MML_ENGINE_PORT
#include "mml/engine_road.h"
#include "../ports/scene.h"
#include "../ports/services.h"
#else
#include "mml/game/game.h"
#endif
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace host {
namespace {

#ifdef MML_ENGINE_PORT
MmlEngineRoad road{};
MmlEngineEntry entry{};
bool cancelling;
constexpr int kFrameLink = 11;
struct SlotPrefix {
    MmlVec3 origin;
    unsigned char usable, door, padding[2];
    void *owner;
};
static_assert(offsetof(SlotPrefix, owner) == 16);
template<class T> T &roadField(void *p, unsigned offset) {
    return *reinterpret_cast<T *>(static_cast<char *>(p) + offset);
}
bool RoadReady() { return road.size && engine::ready(); }
bool IsPlayer(void *human) { return human && human == engine::player(); }
bool IsCar(void *car) { return engine::known(car, false) && engine::world.type(car) == MML_ACTOR_CAR; }
bool IsHuman(void *actor) {
    if (!engine::known(actor, true)) return false;
    const auto type = engine::world.type(actor);
    return type == MML_ACTOR_PLAYER || type == MML_ACTOR_HUMAN;
}
bool IsDeadHuman(void *actor) { return IsHuman(actor) && !engine::world.alive(actor); }
bool IsWreck(void *car) { return road.wreck(car) != 0; }
bool ActiveTraffic(void *car) {
    void *const *data = nullptr;
    const auto count = engine::world.objects(MML_ENGINE_TRAFFIC, &data);
    if (!data || count > 65536) return count != 0;
    for (unsigned i = 0; i < count; ++i)
        if (data[i] && engine::world.traffic_car(data[i]) == car) return true;
    return false;
}
struct Seats {
    const char *data;
    const SlotPrefix &operator[](int i) const {
        return *reinterpret_cast<const SlotPrefix *>(data + i * road.stride);
    }
};
Seats Slots(void *car, int *count) {
    const void *first = nullptr;
    const unsigned n = road.slots(car, &first);
    *count = first && n <= MML_ROAD_MAX_SEATS ? int(n) : 0;
    return {static_cast<const char *>(first)};
}
const SlotPrefix *Seat(void *car, int index) {
    if (index < 0 || !IsCar(car)) return nullptr;
    int count = 0;
    const auto seats = Slots(car, &count);
    return index < count && seats[index].usable ? &seats[index] : nullptr;
}
void *PendingCar(void *h) { return roadField<void *>(h, road.pending); }
void *&CurrentCar(void *h) { return roadField<void *>(h, road.current); }
void *&LastCar(void *h) { return roadField<void *>(h, road.last); }
int &CurrentSeat(void *h) { return roadField<int>(h, road.seat); }
float Mass(void *h) { return roadField<float>(h, road.mass); }
void *Model(void *a) { return engine::world.frame(a); }
void *Parent(void *f) { void *p = nullptr; return engine::parentOf(f, &p) ? p : nullptr; }
bool Refresh(void *f) { return engine::refreshFrame(f, true); }
const float *Matrix(void *f) { return engine::world.matrix(f); }
bool SetOwner(void *car, void *human, int seat, float mass) { return road.owner(car, human, seat, mass) != 0; }
void ForceExit(void *h) { road.exit_car(h); }
#else
constexpr int kEntryTarget = 0x9C;  // C_human's pending car transition
constexpr int kUsingRecordKind = 0x28, kUsingRecordCommand = 0x2C, kUsingRecordActor = 0x1C;
constexpr int kUseCar = 1, kEnterAndSlide = 2015;
constexpr int kWreck = 0x65, kFrameLink = 0x2C / sizeof(void *);

using FinishFn = void(__fastcall *)(void *, void *, bool);
using SlideFn = char(__fastcall *)(void *, void *);
FinishFn oFinish;
SlideFn oSlide;
bool g_installed;
#endif

struct Filter {
    MmlMod *owner;
    MmlCarInteractionFn fn;
    void *user;
    uint64_t revision;
};
using Filters = std::vector<Filter>;
std::shared_ptr<const Filters> g_filters;
uint64_t g_revision;

#ifndef MML_ENGINE_PORT
const game::ExeBuild &E() { return game::Exe(); }
bool IsCar(void *car) { return car && game::at<int>(car, game::kActorType) == MML_ACTOR_CAR; }
bool IsHuman(void *actor) {
    if (!actor) return false;
    const auto type = game::at<int>(actor, game::kActorType);
    return type == MML_ACTOR_PLAYER || type == MML_ACTOR_HUMAN;
}
bool IsDeadHuman(void *actor) { return IsHuman(actor) && !game::at<uint8_t>(actor, game::kActorAlive); }

const game::CarSeatSlot *Seat(void *car, int index) {
    if (index < 0 || !IsCar(car)) return nullptr;
    int count;
    const auto *seats = game::CarSeats(car, &count);
    return index < count && seats[index].usable ? &seats[index] : nullptr;
}

bool IsPlayer(void *human) { return human && human == game::Player(); }
void *PendingCar(void *human) { return game::at<void *>(human, kEntryTarget); }
void *&CurrentCar(void *human) { return game::at<void *>(human, game::kHumanVehicle); }
int &CurrentSeat(void *human) { return game::at<int>(human, game::kHumanSeat); }
bool RoadReady() { return game::g_exe != nullptr; }
bool IsWreck(void *car) { return game::at<uint8_t>(car, kWreck) != 0; }
bool ActiveTraffic(void *car) { return TrafficHasCar(car); }
auto Slots(void *car, int *count) { return game::CarSeats(car, count); }
void *&LastCar(void *h) { return game::at<void *>(h, game::kHumanLastVehicle); }
float Mass(void *h) { return game::at<float>(h, game::kHumanWeight); }
void *Model(void *a) { return game::at<void *>(a, game::kActorFrame); }
void *Parent(void *f) { return FrameParent(f); }
bool Refresh(void *f) { return FrameRefresh(f, true) != 0; }
const float *Matrix(void *f) { return game::WorldMatrix(f); }
bool SetOwner(void *car, void *human, int seat, float mass) { return game::SetCarSeatOwner(car, human, seat, mass); }
void ForceExit(void *h) { game::ForceExitCar(h); }
#endif

bool CanPull(void *human, void *car, int seat) {
    if (!IsPlayer(human) || CurrentCar(human) || PendingCar(human)) return false;
    const auto *slot = Seat(car, seat);
    if (!slot) return false;
    if (slot->owner) return IsHuman(slot->owner);
    return seat == 0 && TrafficDriverAvailable(car);
}

template <class F> bool NativeCall(F &fn) {
    __try { return fn(); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

struct Callback {
    const Filter &filter;
    const MmlCarInteraction &event;
    int veto = 0;
};
void Invoke(void *data) {
    auto &call = *static_cast<Callback *>(data);
    call.veto = call.filter.fn(&call.event, call.filter.user);
}
bool DispatchCar(const MmlCarInteraction &event) {
    const auto snapshot = g_filters;
    if (!snapshot) return false;
    for (const Filter &filter : *snapshot) {
        // Registration can change during a callback. Skip superseded callbacks without allocating per query.
        if (snapshot != g_filters && (!g_filters || std::none_of(g_filters->begin(), g_filters->end(),
            [&](const Filter &current) { return current.revision == filter.revision; }))) continue;
        Callback call{filter, event};
        if (ModCall(filter.owner, Invoke, &call, "its car interaction filter") && call.veto &&
            event.phase != MML_CAR_EXIT_FINISH) return true;
    }
    return false;
}

#ifndef MML_ENGINE_PORT
void Resolved(MmlMidContext *context, void *) {
    if (!g_filters || !context->eax) return;
    auto *human = reinterpret_cast<void *>(context->ebp);
    auto *car = reinterpret_cast<void *>(context->eax);
    const int seat = static_cast<int>(context->edi);
    if (!IsPlayer(human) || !IsCar(car)) return;
    const int alternate = game::at<int>(reinterpret_cast<void *>(context->esp), 0x118);
    const uint32_t flags = PendingCar(human) ? MML_CAR_ENTRY_BUSY : 0;
    if (DispatchCar({sizeof(MmlCarInteraction), MML_CAR_ENTRY_RESOLVED, flags, human, car, seat, -1, alternate}))
        context->eip = E().carEntryAbort;
}

void AppendChoice(MmlMidContext *context, void *) {
    if (!g_filters || !context->ecx) return;
    auto *record = reinterpret_cast<void *>(context->ecx);
    if (game::at<uint16_t>(record, kUsingRecordKind) != kUseCar ||
        game::at<int>(record, kUsingRecordCommand) != kEnterAndSlide) return;
    auto *car = game::at<void *>(record, kUsingRecordActor);
    auto *human = game::Player();
    if (!human || !Seat(car, 0)) return;
    using SeatOfFn = int(__thiscall *)(void *, void *);
    if (reinterpret_cast<SeatOfFn>(E().carChoiceSeat)(car, record) != 1) return;
    if (DispatchCar({sizeof(MmlCarInteraction), MML_CAR_DRIVE_FROM_PASSENGER, 0, human, car, 0, 1, 0}))
        context->eip = E().carChoiceSkip;
}

char __fastcall Slide(void *human, void *edx) {
    if (g_filters && IsPlayer(human)) {
        void *car = CurrentCar(human);
        const int from = CurrentSeat(human);
        const auto *destination = from >= 0 ? Seat(car, from ^ 1) : nullptr;
        if (destination && !destination->owner &&
            DispatchCar({sizeof(MmlCarInteraction), MML_CAR_SEAT_CHANGE, 0, human, car, from ^ 1, from, 0}))
            return 0;
    }
    return oSlide(human, edx);
}

void __fastcall Finish(void *human, void *edx, bool enter) {
    if (g_filters && IsPlayer(human)) {
        const uint32_t phase = enter ? MML_CAR_ENTRY_FINISH : MML_CAR_EXIT_FINISH;
        void *car = PendingCar(human);
        const int seat = CurrentSeat(human);
        if (DispatchCar({sizeof(MmlCarInteraction), phase, 0, human, car, seat, -1, 0}) &&
            !CarEntryReserved(human, car, seat)) return;
    }
    oFinish(human, edx, enter);
}

bool EnsureHooks(std::string *error) {
    if (g_installed) return true;
    if (!game::g_exe) { *error = "game build unavailable"; return false; }
    const auto &e = E();
    constexpr uint8_t resolved[] = {0x8B, 0xF0, 0x85, 0xF6};
    constexpr uint8_t append[] = {0x83, 0xC1, 0x28, 0x51, 0x8B, 0x4D, 0x08};
    const auto matches = [](uintptr_t at, const auto &bytes) {
        uint8_t actual[sizeof bytes];
        return at && MemRead(at, actual, sizeof actual) && std::equal(std::begin(actual), std::end(actual), std::begin(bytes));
    };
    if (!matches(e.carEntryResolved, resolved) || !matches(e.carChoiceAppend, append)) {
        *error = "native car interaction sites differ";
        return false;
    }
    if (!HookMid(nullptr, e.carEntryResolved, Resolved, nullptr, error)) return false;
    if (!HookMid(nullptr, e.carChoiceAppend, AppendChoice, nullptr, error)) {
        HookRemove(nullptr, e.carEntryResolved);
        return false;
    }
    if (!HookAdd(nullptr, e.carFinishEntry, reinterpret_cast<void *>(&Finish), reinterpret_cast<void **>(&oFinish), error)) {
        HookRemove(nullptr, e.carChoiceAppend);
        HookRemove(nullptr, e.carEntryResolved);
        return false;
    }
    if (!HookAdd(nullptr, e.carSlideSeat, reinterpret_cast<void *>(&Slide), reinterpret_cast<void **>(&oSlide), error)) {
        HookRemove(nullptr, e.carFinishEntry);
        HookRemove(nullptr, e.carChoiceAppend);
        HookRemove(nullptr, e.carEntryResolved);
        return false;
    }
    g_installed = true;
    return true;
}

#else

bool EnsureHooks(std::string *error) {
    if (EngineEntryReady()) return true;
    *error = "native car interaction sites unavailable";
    return false;
}
#endif

} // namespace

int CarInteractionHook(MmlMod *mod, MmlCarInteractionFn fn, void *user) {
    if (!fn) { CarInteractionModGone(mod); return 1; }
    std::string error;
    if (!EnsureHooks(&error)) {
        Log(MML_LOG_WARN, ModIdOf(mod), "car_interaction_hook: %s", error.c_str());
        return 0;
    }
    auto filters = g_filters ? std::make_shared<Filters>(*g_filters) : std::make_shared<Filters>();
    auto old = std::find_if(filters->begin(), filters->end(), [mod](const Filter &f) { return f.owner == mod; });
    const Filter next{mod, fn, user, ++g_revision};
    if (old == filters->end()) filters->push_back(next);
    else *old = next;
    g_filters = std::move(filters);
    return 1;
}

void CarInteractionModGone(MmlMod *mod) {
    if (!g_filters || std::none_of(g_filters->begin(), g_filters->end(), [mod](const Filter &f) { return f.owner == mod; })) return;
    auto filters = std::make_shared<Filters>(*g_filters);
    std::erase_if(*filters, [mod](const Filter &f) { return f.owner == mod; });
    if (filters->empty()) g_filters.reset();
    else g_filters = std::move(filters);
}

#ifndef MML_ENGINE_PORT
int CarEntryCan(void *human, void *car, int seat) {
    auto check = [&] {
        using CanFn = bool(__thiscall *)(void *, void *, int, bool);
        return IsPlayer(human) && Seat(car, seat) &&
               reinterpret_cast<CanFn>(E().carCanEnter)(human, car, seat, true);
    };
    return game::g_exe && NativeCall(check);
}

int CarEntryResume(void *human, void *car, int seat, int alternate) {
    auto resume = [&] {
        if (!IsPlayer(human) || !Seat(car, seat) || PendingCar(human) || CurrentCar(human)) return false;
        using UseFn = void(__thiscall *)(void *, void *, int, int, int);
        reinterpret_cast<UseFn>(E().carUseActor)(human, car, kUseCar, seat, alternate);
        return true;
    };
    return game::g_exe && NativeCall(resume);
}

int CarPullOccupant(void *human, void *car, int seat) {
    auto pull = [&] {
        using PullFn = char(__thiscall *)(void *, void *, int);
        return CanPull(human, car, seat) &&
               reinterpret_cast<PullFn>(E().carPullOccupant)(human, car, seat) != 0;
    };
    return game::g_exe && NativeCall(pull);
}

int CarEntryReserved(void *human, void *car, int seat) {
    auto reserved = [&] {
        if (!IsPlayer(human) || !car || PendingCar(human) != car || CurrentCar(human) || CurrentSeat(human) != seat)
            return false;
        const auto *slot = Seat(car, seat);
        return slot && slot->owner == human;
    };
    return game::g_exe && NativeCall(reserved);
}

int CarEntryCancel(void *human, void *car, int seat) {
    if (!oFinish || !CarEntryReserved(human, car, seat)) return 0;
    auto cancel = [&] {
        game::SetCarSeatOwner(car, nullptr, seat, 0.f);
        using LockFn = void(__thiscall *)(void *, bool);
        reinterpret_cast<LockFn>(E().carLockForEntry)(&game::at<uint8_t>(car, E().vehicle), false);
        oFinish(human, nullptr, false);
        using StopFn = void(__thiscall *)(void *);
        reinterpret_cast<StopFn>(E().humanStopAnim)(human);
        game::at<int>(human, game::kHumanSeat) = -1;
        return true;
    };
    return NativeCall(cancel);
}
#else
bool EngineEntryBind(const MmlEngineEntry *api) {
    if (!api || api->size < sizeof *api || !api->can || !api->use || !api->pull ||
        !api->cancel || !api->choice) return false;
    entry = *api;
    return true;
}
bool EngineEntryReady() { return entry.size && EngineRoadReady(); }

int EngineCarInteraction(unsigned stage, void *human, void *car, int seat, int alternate) {
    if (!g_filters || !RoadReady() || !entry.size) return 0;
    if (stage == MML_ENGINE_CAR_CHOICE) {
        auto *player = engine::player();
        if (!player || !human || !Seat(car, 0) || entry.choice(car, human) != 1) return 0;
        return DispatchCar({sizeof(MmlCarInteraction), MML_CAR_DRIVE_FROM_PASSENGER, 0, player, car, 0, 1, 0});
    }
    if (!IsPlayer(human)) return 0;
    if (stage == MML_ENGINE_CAR_RESOLVED) {
        if (!IsCar(car)) return 0;
        const uint32_t flags = PendingCar(human) ? MML_CAR_ENTRY_BUSY : 0;
        return DispatchCar({sizeof(MmlCarInteraction), MML_CAR_ENTRY_RESOLVED, flags, human, car, seat, -1, alternate});
    }
    if (stage == MML_ENGINE_CAR_SLIDE) {
        car = CurrentCar(human);
        const int from = CurrentSeat(human);
        const auto *destination = from >= 0 ? Seat(car, from ^ 1) : nullptr;
        return destination && !destination->owner &&
            DispatchCar({sizeof(MmlCarInteraction), MML_CAR_SEAT_CHANGE, 0, human, car, from ^ 1, from, 0});
    }
    if (cancelling || (stage != MML_ENGINE_CAR_ENTER && stage != MML_ENGINE_CAR_LEAVE)) return 0;
    const uint32_t phase = stage == MML_ENGINE_CAR_ENTER ? MML_CAR_ENTRY_FINISH : MML_CAR_EXIT_FINISH;
    car = PendingCar(human);
    seat = CurrentSeat(human);
    const bool veto = DispatchCar({sizeof(MmlCarInteraction), phase, 0, human, car, seat, -1, 0});
    // A callback can have synchronously cancelled this exact reservation.
    // Never consume the now-null pending car, even if it then faults.
    return stage == MML_ENGINE_CAR_ENTER &&
        (PendingCar(human) != car || (veto && !CarEntryReserved(human, car, seat)));
}

int CarEntryCan(void *human, void *car, int seat) {
    auto check = [&] { return IsPlayer(human) && Seat(car, seat) && entry.can(human, car, seat); };
    return RoadReady() && NativeCall(check);
}
int CarEntryResume(void *human, void *car, int seat, int alternate) {
    auto resume = [&] {
        if (!IsPlayer(human) || !Seat(car, seat) || PendingCar(human) || CurrentCar(human)) return false;
        entry.use(human, car, seat, alternate);
        return true;
    };
    return RoadReady() && NativeCall(resume);
}
int CarPullOccupant(void *human, void *car, int seat) {
    auto pull = [&] {
        return CanPull(human, car, seat) && entry.pull(human, car, seat);
    };
    return RoadReady() && NativeCall(pull);
}
int CarEntryReserved(void *human, void *car, int seat) {
    auto reserved = [&] {
        if (!IsPlayer(human) || !car || PendingCar(human) != car || CurrentCar(human) || CurrentSeat(human) != seat)
            return false;
        const auto *slot = Seat(car, seat);
        return slot && slot->owner == human;
    };
    return RoadReady() && NativeCall(reserved);
}
int CarEntryCancel(void *human, void *car, int seat) {
    if (cancelling || !CarEntryReserved(human, car, seat)) return 0;
    auto cancel = [&] {
        if (!SetOwner(car, nullptr, seat, 0.f)) return false;
        entry.cancel(human, car);
        CurrentSeat(human) = -1;
        return !PendingCar(human) && !CurrentCar(human);
    };
    cancelling = true;
    const bool result = NativeCall(cancel);
    cancelling = false;
    return result;
}
bool EngineRoadBind(const MmlEngineRoad *api) {
    if (!api || api->size < sizeof *api || api->stride < sizeof(SlotPrefix) || api->stride > 4096 ||
        !api->current || !api->pending || !api->last || !api->seat || !api->mass ||
        !api->slots || !api->wreck || !api->owner || !api->exit_car) return false;
    road = *api;
    return true;
}
bool EngineRoadReady() {
    const auto &w = engine::world;
    return road.size && w.frames && w.parent && w.objects && w.traffic_car && EnginePedestriansReady();
}
#endif

uint32_t RoadCarFlags(void *car) {
    if (!RoadReady()) return 0;
    __try {
        if (!IsCar(car)) return 0;
        uint32_t flags = MML_ROAD_CAR;
        if (IsWreck(car)) flags |= MML_ROAD_WRECK;
        if (ActiveTraffic(car)) flags |= MML_ROAD_TRAFFIC;
        return flags;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int RoadSeats(void *car, MmlRoadSeat *out, int capacity) {
    if (!RoadReady() || capacity < 0 || (!out && capacity)) return 0;
    __try {
        if (!IsCar(car)) return 0;
        int count = 0;
        const auto slots = Slots(car, &count);
        for (int i = 0; i < std::min(capacity, count); ++i) {
            const auto &slot = slots[i];
            out[i] = {{slot.origin.x, slot.origin.y, slot.origin.z}, slot.usable, slot.door, slot.owner};
        }
        return count;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

void *RoadSeatOf(void *human, int *seat) {
    if (!RoadReady()) return nullptr;
    __try {
        if (!IsHuman(human)) return nullptr;
        void *car = CurrentCar(human);
        if (!IsCar(car)) return nullptr;
        void *parent = Model(car);
        if (!parent) return nullptr;
        void *frame = Model(human);
        for (int depth = 0; frame && depth < 24; ++depth, frame = Parent(frame)) {
            if (frame != parent) continue;
            if (seat) *seat = CurrentSeat(human);
            return car;
        }
        return nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

#ifndef MML_ENGINE_PORT
int ActorSyncFramePosition(void *actor, const MmlVec3 *world) {
    if (!RoadReady() || !actor || !world) return 0;
    __try {
        if (!std::isfinite(world->x) || !std::isfinite(world->y) || !std::isfinite(world->z)) return 0;
        void *frame = game::at<void *>(actor, game::kActorFrame);
        if (!frame) return 0;
        const V3 local = game::ToParentPoint(frame, {world->x, world->y, world->z});
        if (!std::isfinite(local.x) || !std::isfinite(local.y) || !std::isfinite(local.z)) return 0;
        game::at<V3>(actor, game::kActorPos) = local;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
#endif

int RoadSeatAttach(void *human, void *car, int seat) {
    if (!RoadReady()) return 0;
    using Link = int(__stdcall *)(void *, void *, uint32_t);
    Link link = nullptr;
    void *frame = nullptr, *previousParent = nullptr;
    auto attach = [&] {
        if (!IsDeadHuman(human) || CurrentCar(human) || PendingCar(human) || RoadCarFlags(car) != MML_ROAD_CAR)
            return false;
        const auto *slot = Seat(car, seat);
        if (!slot || slot->owner) return false;
        void *parent = Model(car);
        if (!parent) return false;
        frame = Model(human);
        if (!frame) return false;
        previousParent = Parent(frame);
        link = reinterpret_cast<Link>((*static_cast<void ***>(frame))[kFrameLink]);
        const float *matrix = Matrix(frame);
        const MmlVec3 origin{matrix[12], matrix[13], matrix[14]};
        if (!SetOwner(car, human, seat, Mass(human))) return false;
        link(frame, parent, 1);
        if (Parent(frame) != parent || !Refresh(frame) || !ActorSyncFramePosition(human, &origin)) return false;
        CurrentCar(human) = car;
        LastCar(human) = car;
        CurrentSeat(human) = seat;
        return true;
    };
    if (NativeCall(attach)) return 1;
    if (link) {
        auto rollback = [&] {
            if (Parent(frame) != previousParent) {
                link(frame, previousParent, 1);
                Refresh(frame);
            }
            const auto *slot = Seat(car, seat);
            return !slot || slot->owner != human || SetOwner(car, nullptr, seat, 0.f);
        };
        NativeCall(rollback);
    }
    return 0;
}

int RoadSeatMove(void *human, void *car, int source, int destination) {
    if (!RoadReady()) return 0;
    auto move = [&] {
        int current = -1;
        if (!IsDeadHuman(human) || RoadSeatOf(human, &current) != car || current != source) return false;
        const auto *from = Seat(car, source), *to = Seat(car, destination);
        if (!from || from->owner != human || !to) return false;
        if (source == destination) return true;
        if (to->owner || !SetOwner(car, nullptr, source, 0.f)) return false;
        const float mass = Mass(human);
        if (!SetOwner(car, human, destination, mass)) {
            SetOwner(car, human, source, mass);
            return false;
        }
        CurrentSeat(human) = destination;
        return true;
    };
    return NativeCall(move);
}

int RoadSeatDetach(void *human, void *car) {
    if (!RoadReady() || !car) return 0;
    auto detach = [&] {
        if (!IsDeadHuman(human) || RoadSeatOf(human, nullptr) != car) return false;
        ForceExit(human);
        if (CurrentCar(human)) return false;
        if (void *frame = Model(human)) Refresh(frame);
        return true;
    };
    return NativeCall(detach);
}

} // namespace host

#ifdef MML_ENGINE_PORT
int __cdecl mml_engine_bind_entry(const MmlEngineEntry *api) {
    return !host::MainThread() && host::EngineEntryBind(api);
}
int __cdecl mml_engine_car(unsigned stage, void *human, void *car, int seat, int alternate) {
    return host::EngineCarInteraction(stage, human, car, seat, alternate);
}
int __cdecl mml_engine_bind_road(const MmlEngineRoad *api) {
    return !host::MainThread() && host::EngineRoadBind(api);
}
#endif
