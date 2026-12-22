// The traffic's pedestrians (mml.h pedestrians_list; docs/MODDING.md "Traffic pedestrians").
//
// The traffic's walkers are not actors. The pedestrian manager (an actor: game_build.h pedManagerVtable) keeps its
// elements in an array of 0x200-byte records (manager +0x7C, their count +0x84), and the game's own list of every
// element ([begin, end) at pedElements: what the pedestrians' hits and the cars' sweeps go through) holds those and the
// ones outside the array (a driver who parked and got out walks on as an element of his own). An element: +0x0C
// spawned, +0x10 its place (the world's), +0x40 its model frame, +0x15C its health (below 0: dead; some seconds later
// the manager gives the element to a new pedestrian, its health above zero again). The same layouts in both builds
// (mafia-ragdoll's core.cpp; the fields read in both builds' pedHit and pedBulletHit).
//
// Bridge methods (game thread): pedestrians.list {all}.
#include "host.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>
#include "json.hpp"
#ifdef MML_ENGINE_PORT
#include "mml/engine_pedestrians.h"
#include "../ports/scene.h"
#include "../ports/services.h"
#include "../ports/recovery.h"
#include <deque>
#else
#include "mml/game/game_build.h"
#include "mml/game/game.h"
#endif

using json = nlohmann::json;

namespace host {
namespace {

#ifdef MML_ENGINE_PORT
MmlEnginePedestrians binding{};
template<class T> T &pedField(void *address, unsigned offset) {
    return *reinterpret_cast<T *>(static_cast<unsigned char *>(address) + offset);
}

// With a target this also checks a slot without building the full list.
bool Walkers(std::vector<void *> *out, void *target = nullptr) {
    if (!EnginePedestriansReady() || !engine::ready()) return false;
    bool found = false;
    const bool success = engine::attempt([&] {
        void *const *actors = nullptr;
        const unsigned n = engine::world.actors(&actors);
        if (!actors || n > 1000000) return;
        for (unsigned i = 0; i < n; ++i) {
            void *a = actors[i];
            if (!a || engine::world.type(a) != 0x12) continue;  // ACTOR_TRAFFIC_GENERATOR
            auto *first = pedField<unsigned char *>(a, binding.array);
            unsigned count = pedField<unsigned>(a, binding.count);
            if (!first || count > 4096) continue;
            if (target) {
                auto offset = reinterpret_cast<uintptr_t>(target) - reinterpret_cast<uintptr_t>(first);
                if (offset % binding.stride == 0 && offset / binding.stride < count) { found = true; return; }
            } else {
                for (unsigned j = 0; j < count; ++j) out->push_back(first + j * binding.stride);
            }
        }
        void *const *p = nullptr;
        const unsigned count = binding.roster(&p);
        if (!p || count > 4096) return;
        if (target) found = std::find(p, p + count, target) != p + count;
        else for (unsigned j = 0; j < count; ++j)
            if (p[j] && std::find(out->begin(), out->end(), p[j]) == out->end()) out->push_back(p[j]);
    });
    if (!success && out) out->clear();
    return success && (!target || found);
}
#else
constexpr int kMgrArray = 0x7C, kMgrCount = 0x84, kElementSize = 0x200;
constexpr int kPedActive = 0x0C, kPedPos = 0x10, kPedModel = 0x40, kPedHealth = 0x15C;
constexpr int kPedClipStart = 0x34, kPedAnimation = 0x160;
#endif

template <class F> bool Guarded(F &f) {
    __try { f(); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

struct MotionOwner { MmlMod *mod; MmlPedMotionProvider api; uint64_t revision; };
using MotionOwners = std::vector<MotionOwner>;
std::shared_ptr<const MotionOwners> g_motion;
uint64_t g_revision;
uint32_t g_impactId;
#ifndef MML_ENGINE_PORT
bool g_motionHooked;

using TickFn = void(__fastcall *)(void *, void *, int);
using StepFn = void *(__stdcall *)(const V3 *, const V3 *, float, V3 *, V3 *, int, int);
using CarSweepFn = char(__fastcall *)(void *, void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                    uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
using CarHitFn = char(__fastcall *)(void *, void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, void *);
TickFn oTick;
StepFn oStep;
CarSweepFn oCarSweep;
CarHitFn oCarHit;
#endif

struct StepScope { void *element, *model; V3 accepted; bool getUp; };
thread_local const StepScope *g_step;
struct PositionSwap { void *element, *model; MmlVec3 before, temporary; bool committed = false; };
struct CarScope { std::vector<PositionSwap> &swaps; CarScope *parent; };
thread_local CarScope *g_carScope;

// Both native car queries walk this exact roster. The manager also has inactive slots
// which are useful for enumeration, but do not take part in collision.
struct NativeRoster { void *const *begin, *const *end; };
#ifdef MML_ENGINE_PORT
NativeRoster CollisionRoster() {
    void *const *first = nullptr;
    auto n = binding.roster(&first);
    return first && n <= 4096 ? NativeRoster{first, first + n} : NativeRoster{};
}
void *WalkerModel(void *e) { return pedField<void *>(e, binding.model); }
MmlVec3 &WalkerPosition(void *e) { return pedField<MmlVec3>(e, binding.pos); }
int WalkerAnimation(void *e) { return pedField<int>(e, binding.animation); }
bool WalkerActive(void *e) { return pedField<uint8_t>(e, binding.active) != 0; }
V3 WalkerOrigin(void *e) { return pedField<V3>(e, engine::recovery.origin); }
const float *WalkerMatrix(void *m) { return engine::world.matrix(m); }
#else
NativeRoster CollisionRoster() {
    const auto &roster = *reinterpret_cast<const NativeRoster *>(game::Exe().pedElements);
    return roster.begin && roster.end >= roster.begin && roster.end - roster.begin <= 1024 ? roster : NativeRoster{};
}
void *WalkerModel(void *e) { return game::at<void *>(e, kPedModel); }
MmlVec3 &WalkerPosition(void *e) { return game::at<MmlVec3>(e, kPedPos); }
int WalkerAnimation(void *e) { return game::at<int>(e, kPedAnimation); }
bool WalkerActive(void *e) { return game::at<uint8_t>(e, kPedActive) != 0; }
V3 WalkerOrigin(void *e) { return game::at<V3>(e, kPedClipStart); }
const float *WalkerMatrix(void *m) { return game::WorldMatrix(m); }
#endif
V3 WalkerPoint(void *e) {
    auto &p = WalkerPosition(e);
    return {p.x, p.y, p.z};
}

bool MotionSample(void *element, MmlPedMotion *out) {
    void *model = WalkerModel(element);
    if (!model) return false;
    const auto *world = WalkerMatrix(model);
    *out = {sizeof *out, element, model, WalkerPosition(element), {world[12], world[13], world[14]},
            WalkerAnimation(element)};
    return true;
}

bool Live(const MotionOwners &snapshot, const MotionOwner &owner) {
    return &snapshot == g_motion.get() || (g_motion && std::any_of(g_motion->begin(), g_motion->end(),
        [&](const MotionOwner &current) { return current.revision == owner.revision; }));
}
struct FilterCall { const MotionOwner &owner; const MmlPedMotion &ped; int phase, accepted = 0; };
void Filter(void *data) {
    auto &call = *static_cast<FilterCall *>(data);
    call.accepted = call.owner.api.filter(call.phase, &call.ped, call.owner.api.user);
}
bool Correction(const MotionOwners &owners, int phase, const MmlPedMotion &ped) {
    for (const auto &owner : owners) {
        if (!owner.api.filter || !Live(owners, owner)) continue;
        FilterCall call{owner, ped, phase};
        if (ModCall(owner.mod, Filter, &call, "its pedestrian motion filter") && call.accepted) return true;
    }
    return false;
}
struct ImpactCall { const MotionOwner &owner; const MmlPedCarImpact &impact; };
void ObserveImpact(void *data) {
    auto &call = *static_cast<ImpactCall *>(data);
    call.owner.api.impact(&call.impact, call.owner.api.user);
}
void NotifyImpact(const MotionOwners &owners, const MmlPedCarImpact &impact) {
    for (const auto &owner : owners) {
        if (!owner.api.impact || !Live(owners, owner)) continue;
        ImpactCall call{owner, impact};
        ModCall(owner.mod, ObserveImpact, &call, "its pedestrian car impact observer");
    }
}

bool ResidualStep(const StepScope &step, V3 &start, V3 &delta) {
    const auto owners = g_motion;
    const V3 offset = step.accepted - WalkerOrigin(step.element);
    MmlPedMotion ped{};
    if (!std::isfinite(Dot(offset, offset)) || !MotionSample(step.element, &ped) || ped.model != step.model ||
        (!step.getUp && (!owners || !Correction(*owners, MML_PED_STEP_SWEEP, ped)))) return false;
    // Keep the native endpoint, excluding travel the walker has already accepted.
    start = start + offset;
    delta = delta - offset;
    return true;
}

#ifndef MML_ENGINE_PORT
void __fastcall PedTick(void *element, void *edx, int dt) {
    if (MissionState() == MML_MISSION_LOADING) {
        oTick(element, edx, dt);
        return;
    }
    void *model = WalkerModel(element);
    const bool getUp = AnimsPedestrianGetUpSweep(element, model, WalkerAnimation(element));
    if (!g_motion && !getUp) {
        oTick(element, edx, dt);
        return;
    }
    const auto *parent = g_step;
    const StepScope step{element, model, WalkerPoint(element), getUp};
    g_step = &step;
    __try { oTick(element, edx, dt); }
    __finally { g_step = parent; }
}
void *__stdcall PedStep(const V3 *start, const V3 *delta, float radius, V3 *at, V3 *normal, int moving, int stat) {
    const auto *step = g_step;
    const auto &exe = game::Exe();
    const auto site = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (step && (site == exe.pedStepReturn1 || site == exe.pedStepReturn2)) {
        V3 previous = *start, remaining = *delta;
        if (ResidualStep(*step, previous, remaining)) {
            if (Dot(remaining, remaining) < 1e-10f) return nullptr;
            return oStep(&previous, &remaining, radius, at, normal, moving, stat);
        }
    }
    return oStep(start, delta, radius, at, normal, moving, stat);
}
#endif

bool SamePosition(const MmlVec3 &a, const MmlVec3 &b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
void RestorePositions(const std::vector<PositionSwap> &swaps) {
    for (auto it = swaps.rbegin(); it != swaps.rend(); ++it) {
        const auto &swap = *it;
        if (swap.committed) continue;
        auto restore = [&] {
            auto &position = WalkerPosition(swap.element);
            if (WalkerModel(swap.element) == swap.model && SamePosition(position, swap.temporary))
                position = swap.before;
        };
        Guarded(restore);
    }
}
bool PrepareSwaps(const std::shared_ptr<const MotionOwners> &owners, std::vector<PositionSwap> &swaps) {
    auto prepare = [&] {
        const auto roster = CollisionRoster();
        for (auto p = roster.begin; p != roster.end; ++p) {
            MmlPedMotion ped{};
            if (!*p || !WalkerActive(*p) || !MotionSample(*p, &ped)) continue;
            const auto &a = ped.model_position;
            const auto &b = ped.position;
            const V3 offset{a.x - b.x, a.y - b.y, a.z - b.z};
            const float distance2 = Dot(offset, offset);
            if (!std::isfinite(distance2) || distance2 < 0.05f * 0.05f ||
                !Correction(*owners, MML_PED_CAR_SWEEP, ped)) continue;
            swaps.push_back({ped.element, ped.model, b, a});
            WalkerPosition(ped.element) = a;
        }
    };
    return Guarded(prepare);
}
void PrepareImpact(const std::shared_ptr<const MotionOwners> &owners, void *model, MmlPedCarImpact &impact) {
    if (owners && model && MissionState() != MML_MISSION_LOADING) {
        auto prepare = [&] {
            const auto roster = CollisionRoster();
            for (auto p = roster.begin; p != roster.end; ++p) {
                if (!*p || WalkerModel(*p) != model || !MotionSample(*p, &impact.ped)) continue;
                impact.id = ++g_impactId;
                const bool correct = Correction(*owners, MML_PED_CAR_HIT, impact.ped);
                if (correct) {
                    for (auto *scope = g_carScope; scope; scope = scope->parent) for (auto &swap : scope->swaps) {
                        if (swap.element != *p || swap.model != model) continue;
                        impact.ped.position = swap.before;
                        impact.applied_to_sweep = swap.committed = true;
                    }
                }
                NotifyImpact(*owners, impact);
                if (correct) WalkerPosition(impact.ped.element) = impact.ped.model_position;
                break;
            }
        };
        Guarded(prepare);
    }
}
void CompleteImpact(const std::shared_ptr<const MotionOwners> &owners, void *model, MmlPedCarImpact &impact) {
    if (impact.id) {
        impact.after = 1;
        auto update = [&] {
            if (WalkerModel(impact.ped.element) == model) MotionSample(impact.ped.element, &impact.ped);
        };
        Guarded(update);
        NotifyImpact(*owners, impact);
    }
}

#ifdef MML_ENGINE_PORT
// Slots have stable addresses even when the game calls Collision recursively.
// Reuse each slot's scratch space, so active traffic incurs no per-tick allocation.
struct WalkerCall {
    unsigned op;
    StepScope step;
    const StepScope *previous;
    std::vector<PositionSwap> swaps;
    CarScope car{swaps, nullptr};
    std::shared_ptr<const MotionOwners> observers;
    MmlPedCarImpact impact;
    void *model;
};
std::deque<WalkerCall> calls;
size_t depth;

void *BeginWalker(unsigned op, void *target) {
    if (!EngineRecoveryReady() || MissionState() == MML_MISSION_LOADING) return nullptr;
    StepScope step{};
    if (op == MML_WALKER_TICK) {
        if (!target) return nullptr;
        auto *model = WalkerModel(target);
        const bool gettingUp = AnimsPedestrianGetUpSweep(target, model, WalkerAnimation(target));
        if (!g_motion && !gettingUp && !g_step) return nullptr;
        step = {target, model, WalkerPoint(target), gettingUp};
    } else if (!g_motion || (op != MML_WALKER_SWEEP && (op != MML_WALKER_CONTACT || !target)))
        return nullptr;
    if (calls.size() == depth) calls.emplace_back();
    auto &call = calls[depth++];
    call.op = op;
    if (op == MML_WALKER_TICK) {
        call.previous = g_step;
        call.step = step;
        g_step = &call.step;
    } else if (op == MML_WALKER_SWEEP) {
        call.swaps.clear();
        const auto owners = g_motion;
        if (!PrepareSwaps(owners, call.swaps)) {
            RestorePositions(call.swaps);
            call.swaps.clear();
        }
        call.car.parent = g_carScope;
        g_carScope = &call.car;
    } else {
        call.observers = g_motion;
        call.impact = {sizeof(MmlPedCarImpact)};
        call.model = target;
        PrepareImpact(call.observers, target, call.impact);
    }
    return &call;
}

void EndWalker(void *token) {
    if (!depth || token != &calls[depth - 1]) return;
    auto &call = calls[depth - 1];
    if (call.op == MML_WALKER_TICK) g_step = call.previous;
    else if (call.op == MML_WALKER_SWEEP) {
        g_carScope = call.car.parent;
        RestorePositions(call.swaps);
        call.swaps.clear();
    } else {
        CompleteImpact(call.observers, call.model, call.impact);
        call.observers.reset();
    }
    --depth;
}

bool EnsureMotionHooks(std::string *error) {
    if (EngineRecoveryReady()) return true;
    *error = "native pedestrian sites unavailable";
    return false;
}
#else
char NativeCarSweep(void *self, void *edx, const uint32_t *a) {
    return oCarSweep(self, edx, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9]);
}
char ScopedCarSweep(void *self, void *edx, const uint32_t *a, std::vector<PositionSwap> &swaps) {
    CarScope scope{swaps, g_carScope};
    g_carScope = &scope;
    __try { return NativeCarSweep(self, edx, a); }
    __finally { g_carScope = scope.parent; RestorePositions(swaps); }
}
char __fastcall PedCarSweep(void *self, void *edx, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5,
                            uint32_t a6, uint32_t a7, uint32_t a8, uint32_t a9, uint32_t a10) {
    const uint32_t a[] = {a1, a2, a3, a4, a5, a6, a7, a8, a9, a10};
    const auto owners = g_motion;
    if (!owners || MissionState() == MML_MISSION_LOADING) return NativeCarSweep(self, edx, a);
    std::vector<PositionSwap> swaps;
    if (!PrepareSwaps(owners, swaps)) {
        RestorePositions(swaps);
        return NativeCarSweep(self, edx, a);
    }
    return swaps.empty() ? NativeCarSweep(self, edx, a) : ScopedCarSweep(self, edx, a, swaps);
}
char __fastcall PedCarHit(void *self, void *edx, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5, void *model) {
    const auto owners = g_motion;
    MmlPedCarImpact impact{sizeof(MmlPedCarImpact)};
    PrepareImpact(owners, model, impact);
    const char result = oCarHit(self, edx, a1, a2, a3, a4, a5, model);
    CompleteImpact(owners, model, impact);
    return result;
}

bool EnsureMotionHooks(std::string *error) {
    if (g_motionHooked) return true;
    if (!game::g_exe) { *error = "game build unavailable"; return false; }
    const auto &exe = game::Exe();
    const uintptr_t tick = exe.pedStepReturn1 ? exe.pedStepReturn1 - 0x949 : 0;
    struct NativeHook { uintptr_t at; void *detour; void **original; };
    const NativeHook plan[] = {
        {tick, reinterpret_cast<void *>(PedTick), reinterpret_cast<void **>(&oTick)},
        {exe.sphereSweep, reinterpret_cast<void *>(PedStep), reinterpret_cast<void **>(&oStep)},
        {exe.pedCarSweep, reinterpret_cast<void *>(PedCarSweep), reinterpret_cast<void **>(&oCarSweep)},
        {exe.pedCarHit, reinterpret_cast<void *>(PedCarHit), reinterpret_cast<void **>(&oCarHit)}
    };
    if (!exe.pedElements || !exe.pedStepReturn2 || std::any_of(std::begin(plan), std::end(plan),
        [](const NativeHook &hook) { return !hook.at; })) {
        *error = "native pedestrian sites unavailable";
        return false;
    }
    size_t installed = 0;
    for (const auto &hook : plan) {
        if (!HookAdd(nullptr, hook.at, hook.detour, hook.original, error)) {
            while (installed) {
                const auto &previous = plan[--installed];
                HookRemoveLink(nullptr, previous.at, previous.detour);
            }
            return false;
        }
        ++installed;
    }
    return g_motionHooked = true;
}

bool Walkers(std::vector<void *> *out, void *target = nullptr) {
    if (out) out->clear();
    bool found = false;
    if (!game::g_exe || !game::Exe().pedElements || !game::Exe().pedManagerVtable || !game::Mission()) return false;
    auto f = [&] {
        thread_local std::vector<void *> actors;
        actors.clear();
        game::ListActors(&actors);
        for (void *a : actors) {
            if (game::at<uintptr_t>(a, 0) != game::Exe().pedManagerVtable) continue;
            uint8_t *arr = game::at<uint8_t *>(a, kMgrArray);
            int n = game::at<int>(a, kMgrCount);
            if (!arr || n <= 0) continue;
            n = std::min(n, 256);
            if (target) {
                const auto offset = reinterpret_cast<uintptr_t>(target) - reinterpret_cast<uintptr_t>(arr);
                if (offset % kElementSize == 0 && offset / kElementSize < static_cast<unsigned>(n)) { found = true; return; }
            } else for (int i = 0; i < n; i++) out->push_back(arr + i * kElementSize);
        }
        void **b = *reinterpret_cast<void ***>(game::Exe().pedElements);
        void **e = *reinterpret_cast<void ***>(game::Exe().pedElements + 4);
        if (!b || e < b || e - b > 1024) return;
        if (target) found = std::find(b, e, target) != e;
        else for (void **p = b; p < e; p++)
            if (*p && std::find(out->begin(), out->end(), *p) == out->end()) out->push_back(*p);
    };
    const bool success = Guarded(f);
    if (!success && out) out->clear();
    return success && (!target || found);
}
#endif
void Collect(std::vector<void *> *out) { out->clear(); Walkers(out); }
} // namespace


bool PedMotionEnsure(std::string *error) { return EnsureMotionHooks(error); }

int PedMotionProvider(MmlMod *mod, const MmlPedMotionProvider *provider, std::string *error) {
    if (!provider) { PedMotionModGone(mod); return 1; }
    if (provider->size < sizeof *provider || (!provider->filter && !provider->impact)) {
        *error = "expected a filter, an impact observer, or both";
        return 0;
    }
    if (!EnsureMotionHooks(error)) return 0;
    auto next = g_motion ? std::make_shared<MotionOwners>(*g_motion) : std::make_shared<MotionOwners>();
    const auto existing = std::find_if(next->begin(), next->end(), [mod](const MotionOwner &owner) { return owner.mod == mod; });
    const MotionOwner entry{mod, *provider, ++g_revision};
    if (existing == next->end()) next->push_back(entry);
    else *existing = entry;
    g_motion = std::move(next);
    return 1;
}

void PedMotionModGone(MmlMod *mod) {
    if (!g_motion || std::none_of(g_motion->begin(), g_motion->end(),
        [mod](const MotionOwner &owner) { return owner.mod == mod; })) return;
    auto next = std::make_shared<MotionOwners>(*g_motion);
    std::erase_if(*next, [mod](const MotionOwner &owner) { return owner.mod == mod; });
    if (next->empty()) g_motion.reset();
    else g_motion = std::move(next);
}


bool PedestrianKnown(void *e) { return e && Walkers(nullptr, e); }

std::vector<void *> PedestrianElements() {
    std::vector<void *> v;
    Collect(&v);
    return v;
}

#ifdef MML_ENGINE_PORT
bool EnginePedestriansReady() { return binding.roster && engine::combatReady() && EngineWorldReady(); }
bool EnginePedestriansBind(const MmlEnginePedestrians *p) {
    if (!p || p->size < sizeof binding || !p->roster || !p->hit || p->stride < 64 || p->stride > 0x10000 ||
        p->array > 0x10000 || p->count > 0x10000 || p->actor_pos > 0x10000 ||
        p->active >= p->stride || p->pos > p->stride - sizeof(MmlVec3) || p->model > p->stride - sizeof(void *) ||
        p->energy > p->stride - sizeof(float) || p->animation > p->stride - sizeof(int) ||
        p->collision_frame > p->stride - sizeof(void *)) return false;
    binding = *p;
    return true;
}
bool PedestrianRead(void *e, MmlPedestrian *out) {
    return e && out && engine::attempt([&] {
        *out = {sizeof *out};
        out->element = e;
        out->model = pedField<void *>(e, binding.model);
        out->pos = pedField<MmlVec3>(e, binding.pos);
        out->health = pedField<float>(e, binding.energy);
        out->alive = out->health > 0;
        out->spawned = pedField<unsigned char>(e, binding.active) != 0;
    });
}
float PedestrianHealth(void *e) { return pedField<float>(e, binding.energy); }
void *EnginePedModel(void *e) { return pedField<void *>(e, binding.collision_frame); }
void *PedestrianOfFrame(void *model) {
    if (model) for (void *e : PedestrianElements()) {
        MmlPedestrian p{};
        if (PedestrianRead(e, &p) && p.model == model) return e;
    }
    return nullptr;
}
int PedestrianState(void *e, MmlPedestrianState *state) {
    if (!state || state->size < sizeof *state || !PedestrianKnown(e) || !PedestrianRead(e, &state->ped)) return 0;
    state->size = sizeof *state;
    return engine::attempt([&] { state->animation = pedField<int>(e, binding.animation); });
}
int PedestrianSyncFramePosition(void *e, const MmlVec3 *point) {
    MmlPedestrian p{};
    MmlVec3 local;
    return PedestrianKnown(e) && PedestrianRead(e, &p) && p.spawned && p.model &&
        engine::localPoint(p.model, point, &local) &&
        engine::attempt([&] { pedField<MmlVec3>(e, binding.pos) = local; });
}
int ActorSyncFramePosition(void *a, const MmlVec3 *point) {
    bool updated = false;
    return EnginePedestriansReady() && engine::ready() && engine::attempt([&] {
        MmlVec3 local;
        if (!engine::known(a, false) || !engine::localPoint(engine::world.frame(a), point, &local)) return;
        pedField<MmlVec3>(a, binding.actor_pos) = local;
        updated = true;
    }) && updated;
}
bool EnginePedHit(void *e, const MmlHumanHit *hit) {
    MmlPedestrian p{};
    if (!PedestrianKnown(e) || !PedestrianRead(e, &p) || !p.spawned || !p.model) return false;
    MmlEngineHit h{e, hit->attacker, hit->type, hit->part, {hit->dir.x, hit->dir.y, hit->dir.z},
                   {p.pos.x, p.pos.y, p.pos.z}, hit->damage};
    return engine::attempt([&] { binding.hit(&h); });
}
#else
void *PedestrianOfFrame(void *model) {
    if (!model) return nullptr;
    std::vector<void *> v;
    Collect(&v);
    for (void *e : v) {
        void *m = nullptr;
        auto f = [&] { m = game::at<void *>(e, kPedModel); };
        if (Guarded(f) && m == model) return e;
    }
    return nullptr;
}

bool PedestrianRead(void *element, MmlPedestrian *out) {
    auto f = [&] {
        out->size = sizeof *out;
        out->element = element;
        out->model = game::at<void *>(element, kPedModel);
        const V3 &p = game::at<V3>(element, kPedPos);
        out->pos = {p.x, p.y, p.z};
        out->health = game::at<float>(element, kPedHealth);
        out->alive = out->health > 0;
        out->spawned = game::at<uint8_t>(element, kPedActive) != 0;
    };
    return Guarded(f);
}

int PedestrianState(void *element, MmlPedestrianState *state) {
    if (!game::g_exe || !element || !state) return 0;
    __try {
        if (state->size < sizeof *state || !PedestrianRead(element, &state->ped)) return 0;
        state->size = sizeof *state;
        state->animation = game::at<int>(element, kPedAnimation);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int PedestrianSyncFramePosition(void *element, const MmlVec3 *world) {
    if (!game::g_exe || !element || !world) return 0;
    __try {
        void *model = game::at<void *>(element, kPedModel);
        if (!model || !game::at<uint8_t>(element, kPedActive)) return 0;
        const V3 local = game::ToParentPoint(model, {world->x, world->y, world->z});
        if (!std::isfinite(local.x) || !std::isfinite(local.y) || !std::isfinite(local.z)) return 0;
        game::at<V3>(element, kPedPos) = local;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

float PedestrianHealth(void *element) {
    float h = 0;
    auto f = [&] { h = game::at<float>(element, kPedHealth); };
    Guarded(f);
    return h;
}
#endif

bool PedestriansMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (method != "pedestrians.list") return false;
    *ok = false;
    json p = json::parse(paramsJson.empty() ? "null" : paramsJson, nullptr, false);
    if (!p.is_object()) p = json::object();
    bool all = p.value("all", false);
    json list = json::array();
    for (void *e : PedestrianElements()) {
        MmlPedestrian d{};
        if (!PedestrianRead(e, &d) || (!all && (!d.spawned || !d.model))) continue;
        char b[2][2 * sizeof(void *) + 3];
        auto pointer = [](auto &buf, void *p) {
            snprintf(buf, sizeof buf, "0x%0*llX", static_cast<int>(2 * sizeof(void *)),
                     static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p)));
        };
        pointer(b[0], d.element);
        pointer(b[1], d.model);
        list.push_back({{"element", b[0]}, {"model", b[1]}, {"pos", {d.pos.x, d.pos.y, d.pos.z}}, {"health", d.health},
                        {"alive", d.alive != 0}, {"spawned", d.spawned != 0}});
    }
    *reply = json({{"count", list.size()}, {"pedestrians", list}}).dump(-1, ' ', false, json::error_handler_t::replace);
    *ok = true;
    return true;
}

} // namespace host
#ifdef MML_ENGINE_PORT
void *__cdecl mml_engine_walker_begin(unsigned op, void *target) {
    return host::MainThread() == GetCurrentThreadId() ? host::BeginWalker(op, target) : nullptr;
}
void __cdecl mml_engine_walker_end(void *token) {
    if (token && host::MainThread() == GetCurrentThreadId()) host::EndWalker(token);
}
int __cdecl mml_engine_walker_step(float *start, float *delta) {
    if (!start || !delta || host::MainThread() != GetCurrentThreadId() || !host::g_step) return 1;
    auto p = host::engine::vector3(start), d = host::engine::vector3(delta);
    if (!host::ResidualStep(*host::g_step, p, d)) return 1;
    if (Dot(d, d) < 1e-10f) return 0;
    memcpy(start, &p, sizeof p);
    memcpy(delta, &d, sizeof d);
    return 1;
}
#endif
#ifdef MML_ENGINE_PORT
int __cdecl mml_engine_bind_pedestrians(const MmlEnginePedestrians *p) {
    return !host::MainThread() && host::EnginePedestriansBind(p);
}
#endif
