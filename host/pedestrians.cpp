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
#include "mml/game/game_build.h"
#include "mml/game/game.h"

using json = nlohmann::json;

namespace host {
namespace {

constexpr int kMgrArray = 0x7C, kMgrCount = 0x84, kElementSize = 0x200;
constexpr int kPedActive = 0x0C, kPedPos = 0x10, kPedModel = 0x40, kPedHealth = 0x15C;
constexpr int kPedClipStart = 0x34, kPedAnimation = 0x160;

template <class F> bool Guarded(F &f) {
    __try { f(); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

struct MotionOwner { MmlMod *mod; MmlPedMotionProvider api; uint64_t revision; };
using MotionOwners = std::vector<MotionOwner>;
std::shared_ptr<const MotionOwners> g_motion;
uint64_t g_revision;
uint32_t g_impactId;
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

struct StepScope { void *element, *model; V3 accepted; bool getUp; };
thread_local const StepScope *g_step;
struct PositionSwap { void *element, *model; MmlVec3 before, temporary; bool committed = false; };
struct CarScope { std::vector<PositionSwap> &swaps; CarScope *parent; };
thread_local CarScope *g_carScope;

// Both native car queries walk this exact roster. The manager also has inactive slots
// which are useful for enumeration, but do not take part in collision.
struct NativeRoster { void **begin, **end; };
NativeRoster CollisionRoster() {
    const auto &roster = *reinterpret_cast<const NativeRoster *>(game::Exe().pedElements);
    return roster.begin && roster.end >= roster.begin && roster.end - roster.begin <= 1024 ? roster : NativeRoster{};
}

MmlVec3 Api(V3 p) { return {p.x, p.y, p.z}; }
bool MotionSample(void *element, MmlPedMotion *out) {
    void *model = game::at<void *>(element, kPedModel);
    if (!model) return false;
    const auto *world = game::WorldMatrix(model);
    *out = {sizeof *out, element, model, game::at<MmlVec3>(element, kPedPos), {world[12], world[13], world[14]},
            game::at<int>(element, kPedAnimation)};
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

void __fastcall PedTick(void *element, void *edx, int dt) {
    if (MissionState() == MML_MISSION_LOADING) {
        oTick(element, edx, dt);
        return;
    }
    void *model = game::at<void *>(element, kPedModel);
    const bool getUp = AnimsPedestrianGetUpSweep(element, model, game::at<int>(element, kPedAnimation));
    if (!g_motion && !getUp) {
        oTick(element, edx, dt);
        return;
    }
    const auto *parent = g_step;
    const StepScope step{element, model, game::at<V3>(element, kPedPos), getUp};
    g_step = &step;
    __try { oTick(element, edx, dt); }
    __finally { g_step = parent; }
}
void *__stdcall PedStep(const V3 *start, const V3 *delta, float radius, V3 *at, V3 *normal, int moving, int stat) {
    const auto *step = g_step;
    const auto &exe = game::Exe();
    const auto site = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (step && (site == exe.pedStepReturn1 || site == exe.pedStepReturn2)) {
        const auto owners = g_motion;
        const V3 offset = step->accepted - game::at<V3>(step->element, kPedClipStart);
        MmlPedMotion ped{};
        if (std::isfinite(Dot(offset, offset)) && MotionSample(step->element, &ped) && ped.model == step->model &&
            (step->getUp || (owners && Correction(*owners, MML_PED_STEP_SWEEP, ped)))) {
            // The clip origin includes travel the walker has already accepted.
            // Keep the native endpoint and test only the current movement.
            const V3 previous = *start + offset, remaining = *delta - offset;
            if (Dot(remaining, remaining) < 1e-10f) return nullptr;
            return oStep(&previous, &remaining, radius, at, normal, moving, stat);
        }
    }
    return oStep(start, delta, radius, at, normal, moving, stat);
}

bool SamePosition(const MmlVec3 &a, const MmlVec3 &b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
void RestorePositions(const std::vector<PositionSwap> &swaps) {
    for (auto it = swaps.rbegin(); it != swaps.rend(); ++it) {
        const auto &swap = *it;
        if (swap.committed) continue;
        auto restore = [&] {
            auto &position = game::at<MmlVec3>(swap.element, kPedPos);
            if (game::at<void *>(swap.element, kPedModel) == swap.model && SamePosition(position, swap.temporary))
                position = swap.before;
        };
        Guarded(restore);
    }
}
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
    auto prepare = [&] {
        const auto roster = CollisionRoster();
        for (auto p = roster.begin; p != roster.end; ++p) {
            MmlPedMotion ped{};
            if (!*p || !game::at<uint8_t>(*p, kPedActive) || !MotionSample(*p, &ped)) continue;
            const auto &a = ped.model_position;
            const auto &b = ped.position;
            const V3 offset{a.x - b.x, a.y - b.y, a.z - b.z};
            const float distance2 = Dot(offset, offset);
            if (!std::isfinite(distance2) || distance2 < 0.05f * 0.05f ||
                !Correction(*owners, MML_PED_CAR_SWEEP, ped)) continue;
            swaps.push_back({ped.element, ped.model, b, a});
            game::at<MmlVec3>(ped.element, kPedPos) = a;
        }
    };
    if (!Guarded(prepare)) {
        RestorePositions(swaps);
        return NativeCarSweep(self, edx, a);
    }
    return swaps.empty() ? NativeCarSweep(self, edx, a) : ScopedCarSweep(self, edx, a, swaps);
}
char __fastcall PedCarHit(void *self, void *edx, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5, void *model) {
    const auto owners = g_motion;
    MmlPedCarImpact impact{sizeof(MmlPedCarImpact)};
    if (owners && model && MissionState() != MML_MISSION_LOADING) {
        auto prepare = [&] {
            const auto roster = CollisionRoster();
            for (auto p = roster.begin; p != roster.end; ++p) {
                if (!*p || game::at<void *>(*p, kPedModel) != model || !MotionSample(*p, &impact.ped)) continue;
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
                if (correct) game::at<MmlVec3>(impact.ped.element, kPedPos) = impact.ped.model_position;
                break;
            }
        };
        Guarded(prepare);
    }
    const char result = oCarHit(self, edx, a1, a2, a3, a4, a5, model);
    if (impact.id) {
        impact.after = 1;
        auto update = [&] {
            if (game::at<void *>(impact.ped.element, kPedModel) == model) MotionSample(impact.ped.element, &impact.ped);
        };
        Guarded(update);
        NotifyImpact(*owners, impact);
    }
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

void Collect(std::vector<void *> *out) {
    out->clear();
    if (!game::g_exe || !game::Exe().pedElements || !game::Exe().pedManagerVtable || !game::Mission()) return;
    auto f = [&] {
        std::vector<void *> actors;
        game::ListActors(&actors);
        for (void *a : actors) {
            if (game::at<uintptr_t>(a, 0) != game::Exe().pedManagerVtable) continue;
            uint8_t *arr = game::at<uint8_t *>(a, kMgrArray);
            int n = game::at<int>(a, kMgrCount);
            for (int i = 0; arr && i < n && i < 256; i++) out->push_back(arr + i * kElementSize);
        }
        void **b = *reinterpret_cast<void ***>(game::Exe().pedElements);
        void **e = *reinterpret_cast<void ***>(game::Exe().pedElements + 4);
        if (b && e >= b && e - b <= 1024)
            for (void **p = b; p < e; p++)
                if (*p && std::find(out->begin(), out->end(), *p) == out->end()) out->push_back(*p);
    };
    if (!Guarded(f)) out->clear();
}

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

std::vector<void *> PedestrianElements() {
    std::vector<void *> v;
    Collect(&v);
    return v;
}

bool PedestrianKnown(void *element) {
    if (!element) return false;
    std::vector<void *> v;
    Collect(&v);
    return std::find(v.begin(), v.end(), element) != v.end();
}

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
        char b[2][16];
        snprintf(b[0], sizeof b[0], "0x%08X", static_cast<unsigned>(reinterpret_cast<uintptr_t>(d.element)));
        snprintf(b[1], sizeof b[1], "0x%08X", static_cast<unsigned>(reinterpret_cast<uintptr_t>(d.model)));
        list.push_back({{"element", b[0]}, {"model", b[1]}, {"pos", {d.pos.x, d.pos.y, d.pos.z}}, {"health", d.health},
                        {"alive", d.alive != 0}, {"spawned", d.spawned != 0}});
    }
    *reply = json({{"count", list.size()}, {"pedestrians", list}}).dump(-1, ' ', false, json::error_handler_t::replace);
    *ok = true;
    return true;
}

} // namespace host
