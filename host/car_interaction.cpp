#include "host.h"
#include "mml/game/game.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace host {
namespace {

constexpr int kEntryTarget = 0x9C;  // C_human's pending car transition
constexpr int kUsingRecordKind = 0x28, kUsingRecordCommand = 0x2C, kUsingRecordActor = 0x1C;
constexpr int kUseCar = 1, kEnterAndSlide = 2015;
constexpr int kWreck = 0x65, kFrameLink = 0x2C / sizeof(void *);

using FinishFn = void(__fastcall *)(void *, void *, bool);
using SlideFn = char(__fastcall *)(void *, void *);
FinishFn oFinish;
SlideFn oSlide;
bool g_installed;

struct Filter {
    MmlMod *owner;
    MmlCarInteractionFn fn;
    void *user;
    uint64_t revision;
};
using Filters = std::vector<Filter>;
std::shared_ptr<const Filters> g_filters;
uint64_t g_revision;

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
void *CurrentCar(void *human) { return game::at<void *>(human, game::kHumanVehicle); }
int CurrentSeat(void *human) { return game::at<int>(human, game::kHumanSeat); }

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
        const auto *slot = Seat(car, seat);
        using PullFn = char(__thiscall *)(void *, void *, int);
        return IsPlayer(human) && slot && slot->owner && !CurrentCar(human) &&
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

uint32_t RoadCarFlags(void *car) {
    if (!game::g_exe) return 0;
    __try {
        if (!IsCar(car)) return 0;
        uint32_t flags = MML_ROAD_CAR;
        if (game::at<uint8_t>(car, kWreck)) flags |= MML_ROAD_WRECK;
        if (TrafficHasCar(car)) flags |= MML_ROAD_TRAFFIC;
        return flags;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int RoadSeats(void *car, MmlRoadSeat *out, int capacity) {
    if (!game::g_exe || capacity < 0 || (!out && capacity)) return 0;
    __try {
        if (!IsCar(car)) return 0;
        int count = 0;
        const auto *slots = game::CarSeats(car, &count);
        for (int i = 0; i < std::min(capacity, count); ++i) {
            const auto &slot = slots[i];
            out[i] = {{slot.origin.x, slot.origin.y, slot.origin.z}, slot.usable, slot.door, slot.owner};
        }
        return count;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

void *RoadSeatOf(void *human, int *seat) {
    if (!game::g_exe) return nullptr;
    __try {
        if (!IsHuman(human)) return nullptr;
        void *car = CurrentCar(human);
        if (!IsCar(car)) return nullptr;
        void *parent = game::at<void *>(car, game::kActorFrame);
        if (!parent) return nullptr;
        void *frame = game::at<void *>(human, game::kActorFrame);
        for (int depth = 0; frame && depth < 24; ++depth, frame = FrameParent(frame)) {
            if (frame != parent) continue;
            if (seat) *seat = CurrentSeat(human);
            return car;
        }
        return nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

int ActorSyncFramePosition(void *actor, const MmlVec3 *world) {
    if (!game::g_exe || !actor || !world) return 0;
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

int RoadSeatAttach(void *human, void *car, int seat) {
    if (!game::g_exe) return 0;
    using Link = int(__stdcall *)(void *, void *, uint32_t);
    Link link = nullptr;
    void *frame = nullptr, *previousParent = nullptr;
    auto attach = [&] {
        if (!IsDeadHuman(human) || CurrentCar(human) || PendingCar(human) || RoadCarFlags(car) != MML_ROAD_CAR)
            return false;
        const auto *slot = Seat(car, seat);
        if (!slot || slot->owner) return false;
        void *parent = game::at<void *>(car, game::kActorFrame);
        if (!parent) return false;
        frame = game::at<void *>(human, game::kActorFrame);
        if (!frame) return false;
        previousParent = FrameParent(frame);
        link = reinterpret_cast<Link>((*static_cast<void ***>(frame))[kFrameLink]);
        const float *matrix = game::WorldMatrix(frame);
        const MmlVec3 origin{matrix[12], matrix[13], matrix[14]};
        if (!game::SetCarSeatOwner(car, human, seat, game::at<float>(human, game::kHumanWeight))) return false;
        link(frame, parent, 1);
        if (FrameParent(frame) != parent || !FrameRefresh(frame, true) || !ActorSyncFramePosition(human, &origin)) return false;
        game::at<void *>(human, game::kHumanVehicle) = car;
        game::at<void *>(human, game::kHumanLastVehicle) = car;
        game::at<int>(human, game::kHumanSeat) = seat;
        return true;
    };
    if (NativeCall(attach)) return 1;
    if (link) {
        auto rollback = [&] {
            if (FrameParent(frame) != previousParent) {
                link(frame, previousParent, 1);
                FrameRefresh(frame, true);
            }
            const auto *slot = Seat(car, seat);
            return !slot || slot->owner != human || game::SetCarSeatOwner(car, nullptr, seat, 0.f);
        };
        NativeCall(rollback);
    }
    return 0;
}

int RoadSeatMove(void *human, void *car, int source, int destination) {
    if (!game::g_exe) return 0;
    auto move = [&] {
        int current = -1;
        if (!IsDeadHuman(human) || RoadSeatOf(human, &current) != car || current != source) return false;
        const auto *from = Seat(car, source), *to = Seat(car, destination);
        if (!from || from->owner != human || !to) return false;
        if (source == destination) return true;
        if (to->owner || !game::SetCarSeatOwner(car, nullptr, source, 0.f)) return false;
        const float mass = game::at<float>(human, game::kHumanWeight);
        if (!game::SetCarSeatOwner(car, human, destination, mass)) {
            game::SetCarSeatOwner(car, human, source, mass);
            return false;
        }
        game::at<int>(human, game::kHumanSeat) = destination;
        return true;
    };
    return NativeCall(move);
}

int RoadSeatDetach(void *human, void *car) {
    if (!game::g_exe || !car) return 0;
    auto detach = [&] {
        if (!IsDeadHuman(human) || RoadSeatOf(human, nullptr) != car) return false;
        game::ForceExitCar(human);
        if (CurrentCar(human)) return false;
        if (void *frame = game::at<void *>(human, game::kActorFrame)) FrameRefresh(frame, true);
        return true;
    };
    return NativeCall(detach);
}

} // namespace host
