// Props: models placed in the world without being actors (mml.h prop_create, prop_place, prop_attach, prop_show,
// prop_remove, actor_frame, frame_world; docs/MODDING.md "Props").
//
// A prop is an LS3D model frame made as world.cpp makes an actor's (the I3D driver's CreateFrame, the model file
// opened into it by the game's model cache) with no actor on it: placed in the world (linked into the sector at its
// place, as a spawned actor's frame is) or attached to any frame (a person's bone, a car's model or one of its
// parts, another prop: the frame's LinkTo), its local position, rotation and scale written as the game's own frame
// setters write them (SetPos; SetRot's quaternion +0x9C and flags; SetScale +0x90) and the frame updated. Shown and
// hidden by the frame's SetOn (vtable +0x24), removed by LinkTo(null) and Release. The host keeps every prop: a mod's
// go with its unload, every prop with the mission; a prop attached to an actor that is destroyed is put into the
// world where it was (the actor's destructor's hook, before the game's).
//
// A prop's own animation is played as the scripts' MODEL_PLAYANIM plays one (the animation cache's set given to the
// model's SetAnimation, the model put on the mission's list of animated models, which its tick steps), stopped as
// MODEL_STOPANIM stops it. A prop in the world is made a physical object as CREATE_PHYSICALOBJECT makes one (a
// C_public_physics on its frame: a box from its bounds in the collision's dynamic objects, falling, pushed, struck):
// the actor holds a reference of its own to the frame (the frame's count +4 raised, its byte +0x6C set: its
// destructor releases it), so the prop and the actor may go in either order. Taken out (gameRemoveTemp), the actor
// is deleted at the game's next tick; physics asked for again before that is made at the frame after its
// destructor (a prop moved while physical: taken out, moved, made again).
//
// Bridge methods (game thread): props.list, prop.create, prop.place, prop.attach, prop.show, prop.remove, prop.anim,
// prop.physics, prop.push.
#include "host.h"
#include <algorithm>
#include <cmath>
#include <cfloat>
#include <cstring>
#include <unordered_map>
#include <vector>
#include "json.hpp"
#ifdef MML_ENGINE_PORT
#include "../ports/scene.h"
#include "../ports/services.h"
#ifdef _WIN64
#include "../ports/hf1_prop_dynamics.h"
#endif
#else
#include "mml/game/game_build.h"
#include "mml/game/game.h"
#include "prop_walk.h"
#endif

using json = nlohmann::json;

namespace host {
namespace {

enum { kFrameModel = 9 };
enum { kVtRelease = 0x00, kVtUpdate = 0x18, kVtSetOn = 0x24, kVtSetName = 0x28, kVtLinkTo = 0x2C };
constexpr int kFrameScaleOff = 0x90, kFrameRotOff = 0x9C;

using CreateFrameFn = void *(__stdcall *)(void *driver, int type);
using OpenFn = int(__fastcall *)(uintptr_t cache, void *edx, void *frame, const char *file, int, int, int, int);
using ReleaseFn = int(__stdcall *)(void *frame);
using SetNameFn = int(__stdcall *)(void *frame, const char *name);
using UpdateFn = int(__stdcall *)(void *frame);
using SetOnFn = void(__stdcall *)(void *frame, bool on);
using LinkToFn = int(__stdcall *)(void *frame, void *parent, uint32_t flags);
using SetPosFn = void(__fastcall *)(void *frame, void *edx, const V3 *pos);
using SceneMovedFn = int(__fastcall *)(void *scene, void *edx, void *frame);

enum { kVtSetAnimation = 0x60, kVtStopAnimation = 0x68 };
constexpr int kFrameRefs = 0x04, kModelAnims = 0x150;   // (the frame's reference count; the model's animation channels)
constexpr int kChanSet = 0x08, kChanOn = 0x0C, kChanMode = 0x10, kChanTime = 0x14, kChanWeight = 0x20;
constexpr int kModeLoop = 2, kModeOnce = 1;
// C_actor's placement, which its GameDone gives the frame back when the actor goes (both builds, read in
// InternalPlacementReset and GameDone): the frame relinked to +0x58 (its parent at GameInit), its local position
// +0x3C and rotation +0x48 (w, x, y, z) written back.
constexpr int kActorOwnsFrame = 0x6C, kActorPlacePos = 0x3C, kActorPlaceRot = 0x48, kActorPlaceParent = 0x58;
constexpr int kActorPlaceVisible = 0x5C;
constexpr int kFrameLocal = 0x50;
enum { kVtActorRelease = 0x44, kVtActorInit = 0x48 };

struct Prop {
    void *frame; MmlMod *mod; std::string model; void *parent; bool on;
    std::string anim; bool animListed = false; bool loop = false;   // (animListed: on the mission's list)
    void *phys = nullptr;      // its physical object (an actor), while it lives
    void *physGone = nullptr;  // one taken out, not destroyed yet
    bool want = false; MmlPropPhysics wantP{};   // physics to make once physGone is destroyed
    MmlPropPhysics physP{};
    bool external = false;
    ULONGLONG lastContact = 0;
    int cartridge = -1;
    unsigned played = 0;
};
std::vector<Prop> g_props;
unsigned g_made;
struct PhysicsProvider { MmlMod *owner; MmlPropPhysicsFn fn; void *user; uint32_t flags; };
PhysicsProvider g_provider{};
bool g_inProvider;
#ifdef MML_ENGINE_PORT
bool Known() { return EnginePropsReady(); }
bool AnimKnown() { return Known(); }
bool PhysKnown() { return EnginePropBodiesReady(); }
#else
std::unordered_map<void *, void *> g_nativeProps;  // native physical actor to its adopted frame
std::unordered_map<void *, std::vector<std::pair<void *, int>>> g_physicsShadowModes;
std::unordered_map<void *, ULONGLONG> g_magazines;
enum class CartridgeEjection { AwaitingHandoff, Native, Transferred };
std::unordered_map<void *, CartridgeEjection> g_cartridgeEjections;
ULONGLONG g_nativeScanAt;
constexpr int kPublicPhysicsKind = 0x20, kCrashObjectKind = 0x1A, kBoxKind = 0x23;
constexpr int kDynamicPrimitive = 0xB8, kDynamicNode = 0xC4;

template <class F> DWORD Guarded(F &f);

constexpr int kFrameVisual = 1, kVtSetShadowMode = 0x54, kVtGetShadowMode = 0x58;
using SetShadowModeFn = void(__stdcall *)(void *, int);
using GetShadowModeFn = int(__stdcall *)(void *);

void SetVisualShadowMode(void *visual, int mode) {
    auto **vtable = *reinterpret_cast<void ***>(visual);
    reinterpret_cast<SetShadowModeFn>(vtable[kVtSetShadowMode / 4])(visual, mode);
}

void RestorePhysicsShadowModes(void *root) {
    const auto saved = g_physicsShadowModes.extract(root);
    if (saved.empty()) return;
    for (const auto &[visual, mode] : saved.mapped()) {
        auto restore = [&] { SetVisualShadowMode(visual, mode); };
        Guarded(restore);
        FrameRelease(visual);
    }
}

int SuppressPhysicsShadowReceivers(void *root) {
    if (g_physicsShadowModes.contains(root)) return 1;
    auto &saved = g_physicsShadowModes[root];
    auto suppress = [&] {
        std::vector<void *> frames{root};
        game::EnumFramesDeep(root, &frames);
        for (void *frame : frames) {
            if (game::at<int>(frame, game::kFrameType) != kFrameVisual) continue;
            auto **vtable = *reinterpret_cast<void ***>(frame);
            const int mode = reinterpret_cast<GetShadowModeFn>(vtable[kVtGetShadowMode / 4])(frame);
            if (mode == 0) continue;
            saved.emplace_back(frame, mode);
            ++game::at<unsigned>(frame, kFrameRefs);
            SetVisualShadowMode(frame, 0);
        }
    };
    if (Guarded(suppress)) {
        RestorePhysicsShadowModes(root);
        return 0;
    }
    if (saved.empty()) g_physicsShadowModes.erase(root);
    return 1;
}
#endif

int CallProvider(MmlPropPhysicsRequest request) {
    if (!g_provider.fn || g_inProvider) return 0;
    if (!(g_provider.flags & MML_PROP_PHYSICS_WALK))
        request.size = offsetof(MmlPropPhysicsRequest, walk);
    struct Args { PhysicsProvider provider; const MmlPropPhysicsRequest &request; int result; };
    Args args{g_provider, request, 0};
    g_inProvider = true;
    const bool ok = ModCall(args.provider.owner, [](void *user) {
        auto &a = *static_cast<Args *>(user);
        a.result = a.provider.fn(&a.request, a.provider.user);
    }, &args, "prop physics provider");
    g_inProvider = false;
    return ok ? args.result : 0;
}

void ReleaseExternal(Prop &p) {
    if (!p.external) return;
    p.external = false;
#ifndef MML_ENGINE_PORT
    RestorePhysicsShadowModes(p.frame);
#elif defined(_WIN64)
    dynamics::restoreShadows(p.frame);
#endif
    CallProvider({sizeof(MmlPropPhysicsRequest), MML_PROP_PHYSICS_REMOVE, p.frame});
}

#ifndef MML_ENGINE_PORT
const game::ExeBuild &E() { return game::Exe(); }
bool Known() { return game::g_exe && E().modelCache && E().modelOpen && E().i3dDriver && E().frameSetPos && E().sceneMoved; }
bool AnimKnown() { return game::g_exe && E().animCache && E().animOpen && E().missionAddAnim && E().missionDelAnim; }
bool PhysKnown() {
    return game::g_exe && E().physCtor && E().physInitBox && E().physImpulse && E().physSize && E().gameNew && E().gameAddTemp && E().gameRemoveTemp;
}

// Only C_human's on-foot step asks for these contacts. The regular game
// sweep still tests the map. Its three-sphere slide receives whichever
// result is closer, with the same centre, normal and distance contract.
using WalkFn = void *(__fastcall *)(void *, void *, const V3 *, const V3 *, V3 *);
using WalkSphereFn = void *(__fastcall *)(void *, void *, const V3 *, const V3 *, float, V3 *, V3 *, uint32_t, uint32_t);
WalkFn g_originalWalk;
WalkSphereFn g_originalWalkSphere;
WalkScope *g_walkScope;

void *__fastcall WalkSphere(void *self, void *reg, const V3 *from, const V3 *delta, float radius,
                             V3 *centre, V3 *normal, uint32_t moving, uint32_t stat) {
    void *native = g_originalWalkSphere(self, reg, from, delta, radius, centre, normal, moving, stat);
    if (GetCurrentThreadId() != MainThread() || !g_walkScope) return native;
    const auto &exe = E();
    const auto site = reinterpret_cast<uintptr_t>(_ReturnAddress()) - exe.humanSlide;
    unsigned sphere;
    switch (site) {
        case 0xC7: sphere = 0; break;
        case 0x127: sphere = 1; break;
        case 0x195: sphere = 2; break;
        default: return native;
    }
    auto &distanceSq = *reinterpret_cast<float *>(exe.humanSlideDistanceSq);
    return g_walkScope->sweep(sphere, native, distanceSq, from, delta, radius, centre, normal, CallProvider);
}

void *__fastcall WalkPlayer(void *human, void *reg, const V3 *from, const V3 *delta, V3 *out) {
    if (GetCurrentThreadId() != MainThread() || g_walkScope || !(g_provider.flags & MML_PROP_PHYSICS_WALK) ||
        human != game::Player() || MissionState() != MML_MISSION_RUNNING)
        return g_originalWalk(human, reg, from, delta, out);

    WalkScope scope{human, *delta};
    void *result;
    g_walkScope = &scope;
    __try { result = g_originalWalk(human, reg, from, delta, out); }
    __finally { g_walkScope = nullptr; }
    scope.notify(CallProvider);
    return result;
}

bool InstallWalkPhysics() {
    if (!game::g_exe) return false;
    const auto &e = E();
    std::string err;
    return (g_originalWalkSphere || HookAdd(nullptr, e.humanSlideSphere, reinterpret_cast<void *>(WalkSphere),
             reinterpret_cast<void **>(&g_originalWalkSphere), &err)) &&
           (g_originalWalk || HookAdd(nullptr, e.humanSweep, reinterpret_cast<void *>(WalkPlayer),
             reinterpret_cast<void **>(&g_originalWalk), &err));
}

using NativeStep = int(__fastcall *)(void *, void *, unsigned);
using NativeImpulse = int(__fastcall *)(void *, void *, const V3 *, const V3 *);
using NativeRefresh = void(__fastcall *)(void *, void *);
using NativeGrid = void(__fastcall *)(void *, void *, void *);
NativeStep g_nativeTick, g_nativeUpdate;
NativeImpulse g_nativeImpulse;
NativeRefresh g_crashInit;

void __fastcall NativeCrashInit(void *actor, void *reg) {
    g_crashInit(actor, reg);
    // The creation routine finishes the set of linked fragments in this tick.
    // Recheck the old visual subtree in that frame, before the next solver step
    // sees the moving fragments alongside their pre-fracture scenery.
    MeshesTopologyChanged();
    g_nativeScanAt = 0;
}

int __fastcall NativeTick(void *actor, void *reg, unsigned ms) {
    return g_nativeProps.contains(actor) ? 0 : g_nativeTick(actor, reg, ms);
}
int __fastcall NativeUpdate(void *actor, void *reg, unsigned ms) {
    return g_nativeProps.contains(actor) ? 0 : g_nativeUpdate(actor, reg, ms);
}
int __fastcall NativePush(void *actor, void *reg, const V3 *impulse, const V3 *point) {
    const auto found = g_nativeProps.find(actor);
    if (found == g_nativeProps.end()) return g_nativeImpulse(actor, reg, impulse, point);
    if (!impulse || !point) return 0;
    MmlPropPhysicsRequest request{sizeof request, MML_PROP_PHYSICS_IMPULSE, found->second};
    request.impulse = {impulse->x, impulse->y, impulse->z};
    request.point = {point->x, point->y, point->z};
    request.native_actor = actor;
    return CallProvider(request);
}

bool InstallNativePhysics() {
    if (!game::g_exe) return false;
    const auto &layout = game::PublicPhysics();
    std::string err;
    return (g_nativeTick || HookAdd(nullptr, layout.tick, reinterpret_cast<void *>(NativeTick),
             reinterpret_cast<void **>(&g_nativeTick), &err)) &&
           (g_nativeUpdate || HookAdd(nullptr, layout.update, reinterpret_cast<void *>(NativeUpdate),
             reinterpret_cast<void **>(&g_nativeUpdate), &err)) &&
           (g_nativeImpulse || HookAdd(nullptr, E().physImpulse, reinterpret_cast<void *>(NativePush),
             reinterpret_cast<void **>(&g_nativeImpulse), &err)) &&
           (g_crashInit || HookAdd(nullptr, layout.crashInit, reinterpret_cast<void *>(NativeCrashInit),
             reinterpret_cast<void **>(&g_crashInit), &err));
}

void ReleaseNativePhysics(void *actor, void *frame, bool restore) {
    RestorePhysicsShadowModes(frame);
    if (restore) {
        const auto &layout = game::PublicPhysics();
        auto refresh = [&] {
            reinterpret_cast<NativeRefresh>(layout.refresh)(actor, nullptr);
            reinterpret_cast<NativeGrid>(layout.insert)(game::Collision(), nullptr,
                static_cast<uint8_t *>(actor) + kDynamicPrimitive);
            game::at<unsigned>(actor, 0x9C) = 0;  // wake the native box after a handoff
        };
        Guarded(refresh);
    }
    MmlPropPhysicsRequest request{sizeof request, MML_PROP_PHYSICS_REMOVE, frame};
    request.native_actor = actor;
    CallProvider(request);
}

void ClearNativePhysics(bool restore) {
    auto adopted = std::move(g_nativeProps);
    g_nativeProps.clear();
    for (const auto &[actor, frame] : adopted) ReleaseNativePhysics(actor, frame, restore);
    g_nativeScanAt = 0;
}

void NativePropsFrame() {
    if (!(g_provider.flags & MML_PROP_PHYSICS_NATIVE) || !g_provider.fn) return;
    const auto now = GetTickCount64();
    if (now < g_nativeScanAt) return;
    g_nativeScanAt = now + 250;
    std::vector<void *> actors;
    auto list = [&] { game::ListActors(&actors); };
    if (Guarded(list)) return;
    for (const auto &[actor, _] : g_magazines)
        if (std::find(actors.begin(), actors.end(), actor) == actors.end()) actors.push_back(actor);
    const auto &layout = game::PublicPhysics();
    for (void *actor : actors) {
        if (!g_provider.fn || g_nativeProps.contains(actor)) continue;
        MmlPropPhysicsRequest request{sizeof request, MML_PROP_PHYSICS_CREATE};
        auto read = [&] {
            const int kind = game::at<int>(actor, game::kActorType);
            const auto vtable = game::at<uintptr_t>(actor, 0);
            const bool supported = (kind == kPublicPhysicsKind && vtable == layout.vtable) ||
                                   (kind == kCrashObjectKind && vtable == layout.crashVtable) ||
                                   (kind == kBoxKind && vtable == layout.boxVtable);
            if (!supported || !game::at<void *>(actor, kDynamicNode)) return;
            request.frame = game::at<void *>(actor, game::kActorFrame);
            request.initial.mass = game::at<float>(actor, layout.mass);
            if (!std::isfinite(request.initial.mass) || request.initial.mass <= 0.f) {
                request.frame = nullptr;
                return;
            }
            request.native_actor = actor;
            const auto v = game::at<V3>(actor, layout.linear);
            request.initial.velocity[0] = v.x;
            request.initial.velocity[1] = v.y;
            request.initial.velocity[2] = v.z;
            const auto spin = game::at<V3>(actor, layout.angular);
            request.angular_velocity = {spin.x, spin.y, spin.z};
            if (g_magazines.contains(actor)) {
                request.initial.mass = .25f;
                request.flags = MML_PROP_PHYSICS_DEBRIS;
            }
        };
        if (Guarded(read) || !request.frame || CallProvider(request) != 1) continue;
        auto erase = [&] {
            reinterpret_cast<NativeGrid>(layout.erase)(game::Collision(), nullptr,
                static_cast<uint8_t *>(actor) + kDynamicPrimitive);
        };
        if (Guarded(erase)) {
            ReleaseNativePhysics(actor, request.frame, false);
            continue;
        }
        g_nativeProps.emplace(actor, request.frame);
    }
}

void *NativePropActor(void *frame) {
    for (const auto &[actor, adoptedFrame] : g_nativeProps)
        if (adoptedFrame == frame) return actor;
    return nullptr;
}

#endif
using AnimOpenFn = int(__fastcall *)(uintptr_t cache, void *edx, const char *file, void **set, int, int);
using SetAnimationFn = int(__stdcall *)(void *model, void *set, int channel, float weight, int mode);
using StopAnimationFn = int(__stdcall *)(void *model, int channel);
using SetLengthFn = int(__stdcall *)(void *set);
using SetReleaseFn = int(__stdcall *)(void *set);
using AddAnimFn = int(__fastcall *)(void *mission, void *edx, void *model, int cleared);
using DelAnimFn = void(__fastcall *)(void *mission, void *edx, void *model);
using GameNewFn = void *(__cdecl *)(size_t);
using ThisFn = void *(__fastcall *)(void *self, void *edx);
using ThisPtrFn = int(__fastcall *)(void *self, void *edx, void *arg);
using ImpulseFn = int(__fastcall *)(void *self, void *edx, const V3 *impulse, const V3 *at);
void *Vt(void *obj, int off) { return (*reinterpret_cast<void ***>(obj))[off / 4]; }

template <class F> DWORD Guarded(F &f) {
    __try { f(); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); }
}

Prop *Find(void *frame) {
    for (Prop &p : g_props) if (p.frame == frame) return &p;
    return nullptr;
}

// ---- the math: LS3D's row vectors (world = local x parent's world), a rotation's rows its axes
void Mul(const float *a, const float *b, float *o) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) o[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
}
bool InverseAffine(const float *m, float *o) {
    M3 r = M3::Raw(m), inv = r.Inverse();
    float det = Dot(r.r[0], Cross(r.r[1], r.r[2]));
    if (std::fabs(det) < 1e-12f) return false;
    V3 t{m[12], m[13], m[14]}, ti = -inv.Apply(t);
    for (int i = 0; i < 3; i++) { o[i * 4] = inv.r[i].x; o[i * 4 + 1] = inv.r[i].y; o[i * 4 + 2] = inv.r[i].z; o[i * 4 + 3] = 0; }
    o[12] = ti.x; o[13] = ti.y; o[14] = ti.z; o[15] = 1;
    return true;
}
// A 4x4 into position, rotation and scale (per axis).
void Decompose(const float *m, V3 *pos, Q *rot, V3 *scale) {
    V3 r[3] = {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}};
    float s[3];
    for (int i = 0; i < 3; i++) { s[i] = Len(r[i]); if (s[i] < 1e-9f) s[i] = 1; r[i] = r[i] * (1.0f / s[i]); }
    *pos = {m[12], m[13], m[14]};
    *scale = {s[0], s[1], s[2]};
    *rot = QuatOf(M3{{r[0], r[1], r[2]}});
}

// The frame's local transform written as the game's setters write it, then the frame updated.
#ifdef MML_ENGINE_PORT
bool WriteLocal(void *f, const V3 *pos, const Q *rot, const V3 *scale) {
    return engine::placeFrame(f, pos, rot, scale);
}
void *MissionScene() { return engine::ready() ? engine::world.scene() : nullptr; }
void IntoWorld(void *f) { engine::world.resources->sector(f); }
void *ParentInChain(void *f) { return engine::world.parent(f); }
const char *FrameLabel(void *f) { return engine::world.name(f); }
void *FindFrame(void *model, const char *name) { return engine::world.frames->find(model, name); }
#else
bool WriteLocal(void *f, const V3 *pos, const Q *rot, const V3 *scale) {
    if (rot) {
        float n = std::sqrt(rot->w * rot->w + rot->x * rot->x + rot->y * rot->y + rot->z * rot->z);
        if (n > 1e-9f) game::SetLocalRotation(f, Q{rot->w / n, rot->x / n, rot->y / n, rot->z / n});   // (SetRot's flags)
    }
    if (scale) {
        float *s = &game::at<float>(f, kFrameScaleOff);
        s[0] = scale->x; s[1] = scale->y; s[2] = scale->z;
        uint32_t &fl = game::at<uint32_t>(f, game::kFrameFlags);
        fl = (fl & 0xBFFFFEC3u) | 0x40000008u;   // (SetScale's, with the rotation valid: it was written)
    }
    if (pos) reinterpret_cast<SetPosFn>(E().frameSetPos)(f, nullptr, pos);
    reinterpret_cast<UpdateFn>(Vt(f, kVtUpdate))(f);
    return true;
}

void *MissionScene() {
    void *m = game::Mission();
    return m ? game::at<void *>(m, game::kMissionScene) : nullptr;
}
// Into the world: linked into the sector at its place (as a spawned actor's frame is).
void IntoWorld(void *f) { reinterpret_cast<SceneMovedFn>(E().sceneMoved)(MissionScene(), nullptr, f); }

void *ParentInChain(void *f) { return game::at<void *>(f, game::kFrameParent); }
const char *FrameLabel(void *f) { return game::at<const char *>(f, game::kFrameName); }
void *FindFrame(void *model, const char *name) { return game::FindChild(model, name); }
#endif

bool InChain(void *frame, void *of) {
    for (int i = 0; frame && i < 64; i++, frame = ParentInChain(frame)) if (frame == of) return true;
    return false;
}

std::string HexOf(const void *p) {
    char b[2 * sizeof(void *) + 3];
    snprintf(b, sizeof b, "0x%0*llX", static_cast<int>(2 * sizeof(void *)), static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p)));
    return b;
}

} // namespace

#ifdef MML_ENGINE_PORT
bool EnginePropsReady() {
    const auto &w = engine::world;
    const auto *r = w.resources;
    return w.scene && w.parent && w.frames && w.frames->size >= sizeof(*w.frames) &&
        w.frames->access && w.frames->update && w.frames->find && r && r->size >= offsetof(MmlEngineResources, create_show) &&
        r->create && r->model && r->animation && r->animate && r->sector;
}
bool EnginePropBodiesReady() {
    const auto *api = engine::world.prop_bodies;
    const auto *factory = engine::world.factory;
    return EnginePropsReady() && engine::combatReady() && factory && factory->size >= sizeof(*factory) &&
           factory->remove && api && api->size >= sizeof(*api) && api->create && api->push &&
           api->save_pose && api->no_shadow;
}
#endif

void *PropCreate(MmlMod *mod, const char *model, void *parent, const float *pos, const float *rot, float scale, std::string *err) {
    if (g_inProvider) { *err = "cannot change the prop collection from a physics callback"; return nullptr; }
    if (!Known()) { *err = "making props is not known for this build"; return nullptr; }
    if (!MissionScene()) { *err = "no mission loaded"; return nullptr; }
    if (!model || !*model) { *err = "model: a file of the game's models (\"2tommy.i3d\", \"crate.i3d\"...)"; return nullptr; }
    std::string file = model;
    if (file.find('.') == std::string::npos) file += ".i3d";
#ifndef MML_ENGINE_PORT
    void *driver = *reinterpret_cast<void **>(E().i3dDriver);
    if (!driver) { *err = "no I3D driver"; return nullptr; }
#endif
    void *frame = nullptr;
    int opened = -1;
    auto open = [&] {
#ifdef MML_ENGINE_PORT
        const auto *r = engine::world.resources;
        frame = r->create(kFrameModel);
        if (frame) opened = r->model(frame, file.c_str());
#else
        frame = reinterpret_cast<CreateFrameFn>(Vt(driver, E().drvCreateFrame))(driver, kFrameModel);
        if (frame) opened = reinterpret_cast<OpenFn>(E().modelOpen)(E().modelCache, nullptr, frame, file.c_str(), 0, 0, 0, 0);
#endif
    };
    auto release = [&] { if (frame) reinterpret_cast<ReleaseFn>(Vt(frame, kVtRelease))(frame); };
    if (Guarded(open)) { Guarded(release); *err = "opening the model faulted"; return nullptr; }
    if (!frame) { *err = "the driver made no frame"; return nullptr; }
    if (opened != 0) {
        Guarded(release);
        *err = "no model \"" + file + "\" (the game's models\\ folder and archives, or a mod's files\\models\\)";
        return nullptr;
    }
    std::string base = file.substr(0, file.rfind('.'));
    size_t slash = base.find_last_of("\\/");
    if (slash != std::string::npos) base = base.substr(slash + 1);
    std::string name = base + "_prop" + std::to_string(++g_made);
    V3 p = pos ? V3{pos[0], pos[1], pos[2]} : V3{0, 0, 0};
    Q q = rot ? Q{rot[0], rot[1], rot[2], rot[3]} : Q{1, 0, 0, 0};
    V3 s{scale > 0 ? scale : 1, scale > 0 ? scale : 1, scale > 0 ? scale : 1};
    bool placed = false;
    auto place = [&] {
        reinterpret_cast<SetNameFn>(Vt(frame, kVtSetName))(frame, name.c_str());
        if (parent) reinterpret_cast<LinkToFn>(Vt(frame, kVtLinkTo))(frame, parent, 0);
        placed = WriteLocal(frame, &p, &q, &s);
        if (placed && !parent) IntoWorld(frame);
    };
    if (Guarded(place) || !placed) {
        auto unlink = [&] { reinterpret_cast<LinkToFn>(Vt(frame, kVtLinkTo))(frame, nullptr, 0); };
        Guarded(unlink);
        Guarded(release);
        *err = "could not place model (check the transform and parent frame)";
        return nullptr;
    }
    g_props.push_back({frame, mod, file, parent, true});
    return frame;
}

bool PropPhysics(void *prop, const MmlPropPhysics *p, std::string *err);
namespace {
void SavePlacement(void *actor, void *frame, bool unlink);
}

bool PropPlace(void *prop, const float *pos, const float *rot, float scale, std::string *err) {
    if (g_inProvider) { *err = "cannot change the prop collection from a physics callback"; return false; }
    Prop *pr = Find(prop);
    if (!pr) { *err = "not a prop (props.list)"; return false; }
    V3 p = pos ? V3{pos[0], pos[1], pos[2]} : V3{};
    Q q = rot ? Q{rot[0], rot[1], rot[2], rot[3]} : Q{};
    V3 s{scale, scale, scale};
    // (a physical prop keeps its place in its actor: taken out, moved, made again, at rest)
    bool physical = pr->phys || pr->want || pr->external;
    MmlPropPhysics again = pr->want ? pr->wantP : pr->physP;
    for (float &v : again.velocity) v = 0;
    if (physical) PropPhysics(prop, nullptr, err);
    bool placed = false;
    auto f = [&] {
        placed = WriteLocal(prop, pos ? &p : nullptr, rot ? &q : nullptr, scale > 0 ? &s : nullptr);
        if (placed && !pr->parent && pos) IntoWorld(prop);   // (it may have moved into another room)
    };
    if (Guarded(f) || !placed) { *err = "placing it faulted"; return false; }
    if (pr->physGone) SavePlacement(pr->physGone, prop, false);   // (where the actor going leaves it: here)
    if (physical && !PropPhysics(prop, &again, err)) return false;
    return true;
}

bool PropAttach(void *prop, void *parent, bool keepWorld, std::string *err) {
    if (g_inProvider) { *err = "cannot change the prop collection from a physics callback"; return false; }
    Prop *pr = Find(prop);
    if (!pr) { *err = "not a prop (props.list)"; return false; }
    bool cycle = false;
    auto check = [&] { cycle = parent && InChain(parent, prop); };
    if (Guarded(check) || cycle) { *err = "the parent is invalid, the prop or below it"; return false; }
    if (parent && (pr->phys || pr->want || pr->external)) PropPhysics(prop, nullptr, err);
    auto f = [&] {
        float w[16], pw[16], pinv[16], local[16];
        if (!FrameWorld(prop, w)) { *err = "cannot read model matrix"; return; }
        if (parent) {
            if (!FrameWorld(parent, pw)) { *err = "cannot read parent matrix"; return; }
            if (!InverseAffine(pw, pinv)) { *err = "the parent's matrix cannot be inverted"; return; }
            Mul(w, pinv, local);
        } else {
            memcpy(local, w, sizeof local);
        }
        reinterpret_cast<LinkToFn>(Vt(prop, kVtLinkTo))(prop, parent, 0);
        if (keepWorld) {
            V3 p, s;
            Q q;
            Decompose(local, &p, &q, &s);
            WriteLocal(prop, &p, &q, &s);
        } else {
            reinterpret_cast<UpdateFn>(Vt(prop, kVtUpdate))(prop);
        }
        if (!parent) IntoWorld(prop);
        pr->parent = parent;
        if (pr->physGone) SavePlacement(pr->physGone, prop, false);
    };
    if (Guarded(f)) { *err = "attaching it faulted (the parent is not a frame?)"; return false; }
    return err->empty();
}

bool PropShow(void *prop, bool on, std::string *err) {
    Prop *pr = Find(prop);
    if (!pr) { *err = "not a prop (props.list)"; return false; }
    auto f = [&] { reinterpret_cast<SetOnFn>(Vt(prop, kVtSetOn))(prop, on); };
    if (Guarded(f)) { *err = "SetOn faulted"; return false; }
    pr->on = on;
    return true;
}

// ---- its animation (the scripts' MODEL_PLAYANIM, MODEL_STOPANIM)
int PropAnimPlay(void *prop, const char *anim, uint32_t flags, float weight, std::string *err) {
    Prop *pr = Find(prop);
    if (!pr) { *err = "not a prop (props.list)"; return -1; }
    if (!AnimKnown()) { *err = "a model's animations are not known for this build"; return -1; }
#ifdef MML_ENGINE_PORT
    if (!MissionScene()) { *err = "no mission loaded"; return -1; }
#else
    void *mission = game::Mission();
    if (!mission) { *err = "no mission loaded"; return -1; }
#endif
    if (!anim || !*anim) { *err = "anim: a file of anims\\ (\"walk1.i3d\"...)"; return -1; }
    std::string file = anim;
    if (file.find('.') == std::string::npos) file += ".i3d";
    void *set = nullptr;
    int length = 0;
    auto f = [&] {
#ifdef MML_ENGINE_PORT
        set = engine::world.resources->animation(file.c_str());
#else
        reinterpret_cast<AnimOpenFn>(E().animOpen)(E().animCache, nullptr, file.c_str(), &set, 0, 0);
#endif
        if (!set) return;
        length = reinterpret_cast<SetLengthFn>(Vt(set, 0x08))(set);
        reinterpret_cast<SetAnimationFn>(Vt(prop, kVtSetAnimation))(prop, set, 0, weight > 0 ? weight : 1.0f,
                                                                    (flags & MML_PROP_ANIM_LOOP) ? kModeLoop : kModeOnce);
#ifdef MML_ENGINE_PORT
        if (!pr->animListed) engine::world.resources->animate(prop, 1);
#else
        if (!pr->animListed) reinterpret_cast<AddAnimFn>(E().missionAddAnim)(mission, nullptr, prop, 1);
#endif
        pr->animListed = true;
    };
    const auto fault = Guarded(f);
    if (set) {
        auto release = [&] { reinterpret_cast<SetReleaseFn>(Vt(set, 0))(set); };
        Guarded(release);
    }
    if (fault) { *err = "playing it faulted"; return -1; }
    if (!set) { *err = "no animation \"" + file + "\" (anims\\ in the archives, or a mod's files\\anims\\)"; return 0; }
    pr->anim = file;
    pr->loop = (flags & MML_PROP_ANIM_LOOP) != 0;
    return length > 0 ? length : 1;
}

namespace {
void AnimUnlist(Prop &p) {
    if (!p.animListed) return;
    p.animListed = false;
#ifndef MML_ENGINE_PORT
    void *mission = game::Mission();
#endif
    auto f = [&] {
        reinterpret_cast<StopAnimationFn>(Vt(p.frame, kVtStopAnimation))(p.frame, 0);
#ifdef MML_ENGINE_PORT
        engine::world.resources->animate(p.frame, 0);
#else
        if (mission) reinterpret_cast<DelAnimFn>(E().missionDelAnim)(mission, nullptr, p.frame);
#endif
    };
    Guarded(f);
}
} // namespace

bool PropAnimStop(void *prop, std::string *err) {
    Prop *pr = Find(prop);
    if (!pr) { *err = "not a prop (props.list)"; return false; }
    AnimUnlist(*pr);
    pr->anim.clear();
    return true;
}

int PropAnimState(void *prop, MmlPropAnim *out) {
    Prop *pr = Find(prop);
    if (!pr) return 0;
    MmlPropAnim a{};
    snprintf(a.anim, sizeof a.anim, "%s", pr->anim.c_str());
    a.loop = pr->loop ? 1 : 0;
    auto f = [&] {
#ifdef MML_ENGINE_PORT
        if (pr->anim.empty()) return;
        // GetAnimationSet, AnimIsOn, GetAnimTime, GetAnimBlend for channel zero.
        void *set = reinterpret_cast<void *(__stdcall *)(void *, int)>(Vt(prop, 25 * 4))(prop, 0);
        if (!set) return;
        a.playing = reinterpret_cast<bool(__stdcall *)(void *, int)>(Vt(prop, 34 * 4))(prop, 0);
        a.time_ms = reinterpret_cast<int(__stdcall *)(void *, int)>(Vt(prop, 31 * 4))(prop, 0);
        a.weight = reinterpret_cast<float(__stdcall *)(void *, int)>(Vt(prop, 29 * 4))(prop, 0);
#else
        uint8_t *ch = game::at<uint8_t *>(prop, kModelAnims);
        if (!ch || pr->anim.empty()) return;
        void *set = *reinterpret_cast<void **>(ch + kChanSet);
        if (!set) return;
        a.playing = ch[kChanOn] ? 1 : 0;
        a.time_ms = *reinterpret_cast<int *>(ch + kChanTime);
        a.weight = *reinterpret_cast<float *>(ch + kChanWeight);
#endif
        a.length_ms = reinterpret_cast<SetLengthFn>(Vt(set, 0x08))(set);
    };
    Guarded(f);
    if (out) *out = a;
    return 1;
}

// ---- its physics (the scripts' CREATE_PHYSICALOBJECT, DESTROY_PHYSICALOBJECT)
namespace {
void *MakePhysics(void *frame, const MmlPropPhysics &p, std::string *err) {
    void *phys = nullptr;
#ifdef MML_ENGINE_PORT
    auto create = [&] {
        phys = engine::world.prop_bodies->create(frame, std::max(1.0f, p.mass), p.velocity);
    };
    if (Guarded(create)) { *err = "making the physical object faulted"; return nullptr; }
    if (!phys) *err = "the game refused the physical object";
    return phys;
#else
    bool inited = false;
    auto f = [&] {
        void *mem = reinterpret_cast<GameNewFn>(E().gameNew)(static_cast<size_t>(E().physSize));
        if (!mem) return;
        phys = reinterpret_cast<ThisFn>(E().physCtor)(mem, nullptr);
        inited = (reinterpret_cast<ThisPtrFn>(Vt(phys, kVtActorInit))(phys, nullptr, frame) & 0xFF) != 0;
        if (!inited) {
            reinterpret_cast<ThisFn>(Vt(phys, kVtActorRelease))(phys, nullptr);
            return;
        }
        float block[5] = {p.mass > 1 ? p.mass : 1.0f, p.velocity[0], p.velocity[1], p.velocity[2], 0.45f};
        reinterpret_cast<ThisPtrFn>(E().physInitBox)(phys, nullptr, block);
        game::at<int>(frame, kFrameRefs)++;            // (the actor's own reference, released by its destructor)
        game::at<uint8_t>(phys, kActorOwnsFrame) = 1;
        reinterpret_cast<ThisPtrFn>(E().gameAddTemp)(game::Game(), nullptr, phys);
    };
    if (Guarded(f)) { *err = "making the physical object faulted"; return nullptr; }
    if (!phys) { *err = "the game made no physical object"; return nullptr; }
    if (!inited) { *err = "the physical object refused the frame (another actor's?)"; return nullptr; }
    return phys;
#endif
}
// What the actor's GameDone gives the frame when it goes: where the frame is now (in its parent now), or, for a prop
// being removed, no parent at all.
void SavePlacement(void *actor, void *frame, bool unlink) {
    auto f = [&] {
#ifdef MML_ENGINE_PORT
        (void)frame;
        engine::world.prop_bodies->save_pose(actor, unlink);
#else
        V3 pos, scale;
        Q rot;
        Decompose(reinterpret_cast<const float *>(reinterpret_cast<uint8_t *>(frame) + kFrameLocal), &pos, &rot, &scale);
        game::at<V3>(actor, kActorPlacePos) = pos;
        game::at<Q>(actor, kActorPlaceRot) = rot;
        game::at<void *>(actor, kActorPlaceParent) = unlink ? nullptr : game::at<void *>(frame, game::kFrameParent);
#endif
    };
    Guarded(f);
}
void TakePhysicsOut(Prop &p) {
    ReleaseExternal(p);
    if (!p.phys) return;
    void *phys = p.phys;
    SavePlacement(phys, p.frame, false);   // (it stays where it lies)
#ifdef MML_ENGINE_PORT
    auto f = [&] { engine::world.factory->remove(phys); };
#else
    auto f = [&] { reinterpret_cast<ThisPtrFn>(E().gameRemoveTemp)(game::Game(), nullptr, phys); };
#endif
    Guarded(f);
    p.physGone = phys;   // (deleted at the game's next tick: PropsActorGone)
    p.phys = nullptr;
}
} // namespace

bool PropPhysics(void *prop, const MmlPropPhysics *p, std::string *err) {
    Prop *pr = Find(prop);
    if (!pr) { *err = "not a prop (props.list)"; return false; }
    if (g_inProvider) { *err = "prop physics cannot be recreated from its provider callback"; return false; }
    if (!p) {
        pr->want = false;
        TakePhysicsOut(*pr);
        return true;
    }
    if (pr->parent) { *err = "the prop is attached to a frame: only a prop in the world can be physical"; return false; }
    if (!std::isfinite(p->mass) || !std::isfinite(p->velocity[0]) || !std::isfinite(p->velocity[1]) ||
        !std::isfinite(p->velocity[2])) { *err = "invalid mass or velocity"; return false; }
#ifdef MML_ENGINE_PORT
    if (!MissionScene() || !engine::world.game()) { *err = "no mission loaded"; return false; }
#else
    if (!game::Mission() || !game::Game()) { *err = "no mission loaded"; return false; }
#endif
    TakePhysicsOut(*pr);
    if (pr->physGone) {   // (the one before is still there: made once it is destroyed)
        pr->want = true;
        pr->wantP = *p;
        return true;
    }
    if (g_provider.fn && CallProvider({sizeof(MmlPropPhysicsRequest), MML_PROP_PHYSICS_CREATE, prop, *p}) == 1) {
        pr->external = true;
        pr->physP = *p;
        return true;
    }
    if (g_provider.fn) { *err = "the prop physics provider refused this model"; return false; }
    if (!PhysKnown()) { *err = "physical objects are not known for this build"; return false; }
    void *phys = MakePhysics(prop, *p, err);
    if (!phys) return false;
    pr->phys = phys;
    pr->physP = *p;
    return true;
}

bool PropPush(void *prop, const float impulse[3], const float *at, std::string *err) {
    Prop *pr = Find(prop);
    if (!pr) { *err = "not a prop (props.list)"; return false; }
    if (!pr->phys && !pr->external) { *err = pr->want ? "its physics is made at the next frame" : "the prop is not physical (prop_physics)"; return false; }
    V3 i{impulse[0], impulse[1], impulse[2]}, a;
    if (at) {
        a = {at[0], at[1], at[2]};
    } else {
        float w[16];
        if (!FrameWorld(prop, w)) { *err = "no place"; return false; }
        a = {w[12], w[13], w[14]};
    }
    if (!std::isfinite(Dot(i, i)) || !std::isfinite(Dot(a, a))) { *err = "invalid impulse or point"; return false; }
    if (pr->external) {
        if (CallProvider({sizeof(MmlPropPhysicsRequest), MML_PROP_PHYSICS_IMPULSE, prop, {}, {i.x,i.y,i.z}, {a.x,a.y,a.z}}) == 1) return true;
        *err = "the prop physics provider refused the impulse";
        return false;
    }
#ifdef MML_ENGINE_PORT
    const float point[] = {a.x, a.y, a.z};
    auto f = [&] { engine::world.prop_bodies->push(pr->phys, impulse, point); };
#else
    auto f = [&] { reinterpret_cast<ImpulseFn>(E().physImpulse)(pr->phys, nullptr, &i, &a); };
#endif
    if (Guarded(f)) { *err = "the impulse faulted"; return false; }
    return true;
}

void *PropBody(void *prop) {
    Prop *pr = Find(prop);
    return pr ? pr->phys : nullptr;
}

int PropDisableShadowReceivers(MmlMod *mod, void *prop) {
#ifdef MML_ENGINE_PORT
    auto *pr = Find(prop);
#ifdef _WIN64
    if (g_provider.owner == mod && ((pr && pr->external) || dynamics::actorFor(prop)))
        return dynamics::suppressShadows(prop);
#endif
    if (!PhysKnown() || !pr || pr->mod != mod) return 0;
    auto apply = [&] { engine::world.prop_bodies->no_shadow(prop); };
#else
    if (!game::g_exe || !E().noShadowFrame) return 0;
    Prop *pr = Find(prop);
    if (g_provider.owner == mod && ((pr && pr->external) || NativePropActor(prop)))
        return SuppressPhysicsShadowReceivers(prop);
    if (!pr || pr->mod != mod) return 0;
    auto apply = [&] { game::DisableFrameShadowReceivers(prop); };
#endif
    return Guarded(apply) ? 0 : 1;
}

#if !defined(MML_ENGINE_PORT) || defined(_WIN64)
namespace {
bool DebrisProvider() { return g_provider.fn && (g_provider.flags & MML_PROP_PHYSICS_DEBRIS); }

#ifdef MML_ENGINE_PORT
void *NativePropActor(void *frame) { return dynamics::actorFor(frame); }
bool PlayPropImpact(bool cartridge, int group, const V3 &point, const V3 &normal) {
    return dynamics::impact(cartridge, group, point, normal);
}
#else
using CartridgeTickFn = void(__fastcall *)(void *, void *, unsigned);
using InvalidateFn = void(__fastcall *)(void *, void *, void *, int);
using ConstructImpactFn = char(__fastcall *)(void *, void *, void *, int);
using VoiceBusyFn = char(__stdcall *)(void *, int);
using LinkImpactFn = void(__stdcall *)(void *, void *, const V3 *);
CartridgeTickFn g_cartridgeTick;
void *g_rigidImpactVoices[8]{};
constexpr ULONGLONG kMagazineLifetimeMs = 45000;
constexpr size_t kMagazineLimit = 24;


bool PlayPropImpact(bool cartridge, int group, const V3 &point, const V3 &normal) {
    void *scene = MissionScene();
    if (!scene || group < 0 || group >= (cartridge ? 2 : 14)) return false;
    const auto &native = game::WeaponDebris();
    float camera[16];
    if (!FrameWorld(game::at<void *>(scene, 0x17C), camera)) return false;
    const V3 ear{camera[12], camera[13], camera[14]};
    if (Dot(ear - point, ear - point) >= *reinterpret_cast<const float *>(native.soundDistanceSquared)) return false;

    const V3 from = point + normal * .045f, to = point - normal * .045f;
    MmlHit hit{};
    const bool nativeSurface = WorldRay(&from.x, &to.x, MML_WORLD_ALL | MML_WORLD_NO_PEOPLE, nullptr, &hit) != 0;
    if (!nativeSurface && cartridge) return false;
    // An external body's surface is absent from the native grid. Use the
    // neutral hard-surface row until its material can be identified there.
    const unsigned material = nativeSurface ? hit.flags >> 24 : 1;
    const auto table = *reinterpret_cast<const uintptr_t *>(E().materials);
    if (!table || material >= *reinterpret_cast<const unsigned *>(E().materialCount)) return false;
    const int column = (cartridge ? 0x28 : 0x130) + 4 * group;
    const int sound = *reinterpret_cast<const int *>(table + material * game::kMaterialSize + column);
    if (sound < 0) return false;
    bool played = false;
    auto play = [&] {
        auto **voices = cartridge ? reinterpret_cast<void **>(native.impactVoices) : g_rigidImpactVoices;
        const int count = cartridge ? 3 : static_cast<int>(std::size(g_rigidImpactVoices));
        for (int i = 0; i < count; ++i) {
            void *&voice = voices[i];
            if (!voice && !cartridge) {
                constexpr int kFrameSound = 4;
                void *driver = *reinterpret_cast<void **>(E().i3dDriver);
                if (!driver) return;
                voice = reinterpret_cast<CreateFrameFn>(Vt(driver, E().drvCreateFrame))(driver, kFrameSound);
            }
            if (!voice || reinterpret_cast<VoiceBusyFn>(Vt(voice, 0x54))(voice, 0)) continue;
            if (reinterpret_cast<ConstructImpactFn>(native.constructSound)(
                    reinterpret_cast<void *>(native.soundTable), nullptr, voice, sound)) {
                reinterpret_cast<SetPosFn>(E().frameSetPos)(voice, nullptr, &point);
                float matrix[16];
                if (!FrameWorld(voice, matrix)) break;
                reinterpret_cast<LinkImpactFn>(Vt(scene, 0xBC))(scene, voice, &game::at<V3>(voice, 0x40));
                reinterpret_cast<UpdateFn>(Vt(voice, kVtUpdate))(voice);
                reinterpret_cast<SetOnFn>(Vt(voice, kVtSetOn))(voice, true);
                played = true;
            }
            break;
        }
    };
    return !Guarded(play) && played;
}

#endif

void *MakeCartridge(MmlMod *mod, int variant, V3 point, V3 velocity) {
    std::string err;
    void *frame = PropCreate(mod, variant ? "2nabojniceb.i3d" : "2nabojnice.i3d",
                             nullptr, &point.x, nullptr, 1.f, &err);
    if (!frame) return nullptr;
    MmlPropPhysicsRequest request{sizeof request, MML_PROP_PHYSICS_CREATE, frame};
    request.initial = {variant ? .012f : .008f, {velocity.x, velocity.y, velocity.z}};
    request.angular_velocity = {velocity.z * 7.f, 0.f, -velocity.x * 7.f};
    request.flags = MML_PROP_PHYSICS_DEBRIS | MML_PROP_PHYSICS_CONTACTS;
    if (CallProvider(request) != 1) {
        PropRemove(frame, &err);
        return nullptr;
    }

    auto *prop = Find(frame);
    prop->external = true;
    prop->physP = request.initial;
    prop->cartridge = variant;
    return frame;
}

#ifndef MML_ENGINE_PORT
bool TransferCartridge(void *engine, void *actor, void *nativeFrame) {
    const V3 point = game::at<V3>(actor, 0x24);
    V3 velocity = game::at<V3>(actor, 0x70) * game::at<float>(actor, 0x7C);
    velocity.y -= game::at<float>(actor, 0x80);
    const int variant = game::at<uint8_t>(actor, 0x138) != 0;
    void *frame = MakeCartridge(nullptr, variant, point, velocity);
    if (!frame) return false;
    if (!FrameSetOn(nativeFrame, false)) {
        std::string err;
        PropRemove(frame, &err);
        return false;
    }
    // GameDone restores the saved placement visibility when the engine retires the pool slot.
    game::at<uint8_t>(actor, kActorPlaceVisible) = 0;

    // Same removal calls as the native cartridge AI uses when it retires a pool entry.
    reinterpret_cast<InvalidateFn>(game::WeaponDebris().invalidateActor)(engine, nullptr, actor, 0);
    reinterpret_cast<ThisPtrFn>(E().gameRemoveTemp)(engine, nullptr, actor);
    return true;
}

void BeginCartridgeEjection(void *actor) {
    // NewCartidge selects this slot before AddTemporaryActor. The native
    // actor counter can repeat, and AddTemporaryActor can skip GameInit
    // when the slot already belongs to an active temporary actor.
    const auto previous = g_cartridgeEjections.find(actor);
    if (previous != g_cartridgeEjections.end() && previous->second == CartridgeEjection::Transferred)
        FrameSetOn(game::at<void *>(actor, game::kActorFrame), true);
    if (DebrisProvider())
        g_cartridgeEjections.insert_or_assign(actor, CartridgeEjection::AwaitingHandoff);
    else if (previous != g_cartridgeEjections.end())
        g_cartridgeEjections.erase(previous);
}

void BrassEjection(MmlMidContext *ctx, void *) {
    BeginCartridgeEjection(reinterpret_cast<void *>(ctx->eax));
}

void ShotgunEjection(MmlMidContext *ctx, void *) {
    BeginCartridgeEjection(reinterpret_cast<void *>(ctx->edx));
}

void __fastcall CartridgeTick(void *actor, void *reg, unsigned ms) {
    if (auto entry = g_cartridgeEjections.find(actor); entry != g_cartridgeEjections.end()) {
        if (entry->second == CartridgeEjection::Transferred) return;
        if (entry->second == CartridgeEjection::AwaitingHandoff) {
            entry->second = CartridgeEjection::Native;
            auto *engine = game::Game();
            if (engine && DebrisProvider() && TransferCartridge(engine, actor, game::at<void *>(actor, game::kActorFrame))) {
                if (auto current = g_cartridgeEjections.find(actor);
                    current != g_cartridgeEjections.end() && current->second == CartridgeEjection::Native)
                    current->second = CartridgeEjection::Transferred;
                return;
            }
        }
    }
    g_cartridgeTick(actor, reg, ms);
}

void MagazineAdded(MmlMidContext *ctx, void *) {
    if (DebrisProvider()) g_magazines.insert_or_assign(reinterpret_cast<void *>(ctx->edi), GetTickCount64());
}

bool InstallWeaponDebris() {
    if (g_cartridgeTick) return true;
    const auto &native = game::WeaponDebris();
    const uint8_t tick[]{0x8B,0x44,0x24,0x04,0x53,0x50,0x8B,0xD9,0xE8};
    const uint8_t magazine[]{0x85,0xED,0xC7,0x87,0xC0,0x00,0x00,0x00,0x00,0x00,0x08,0x00};
    auto verify = [](uintptr_t address, const uint8_t *expected, size_t size) {
        uint8_t bytes[16]{};
        return MemRead(address, bytes, size) && std::memcmp(bytes, expected, size) == 0;
    };
    auto verifyEjection = [](uintptr_t at, uint8_t pushRegister) {
        uint8_t bytes[6];
        if (!MemRead(at, bytes, sizeof bytes) || bytes[0] != pushRegister || bytes[1] != 0xE8) return false;
        int32_t displacement;
        std::memcpy(&displacement, bytes + 2, sizeof displacement);
        return at + sizeof bytes + displacement == E().gameAddTemp;
    };
    if (!verifyEjection(native.brassEjection, 0x50) || !verifyEjection(native.shotgunEjection, 0x52) ||
        !verify(native.cartridgeTick, tick, sizeof tick) || !verify(native.magazineAdded, magazine, sizeof magazine))
        return false;

    const std::pair<uintptr_t, MmlMidFn> sites[]{
        {native.brassEjection, BrassEjection},
        {native.shotgunEjection, ShotgunEjection},
        {native.magazineAdded, MagazineAdded},
    };
    std::string err;
    size_t installed = 0;
    for (const auto &[at, callback] : sites) {
        if (!HookMid(nullptr, at, callback, nullptr, &err)) break;
        ++installed;
    }
    if (installed == std::size(sites) && HookAdd(nullptr, native.cartridgeTick, reinterpret_cast<void *>(CartridgeTick),
                                                reinterpret_cast<void **>(&g_cartridgeTick), &err)) return true;
    while (installed) HookRemove(nullptr, sites[--installed].first);
    return false;
}

#endif

void MaintainDebris() {
    std::vector<void *> orphaned;
    for (const Prop &p : g_props)
        if (p.cartridge >= 0 && !p.external) orphaned.push_back(p.frame);
    std::string err;
    for (void *frame : orphaned) PropRemove(frame, &err);

#ifndef MML_ENGINE_PORT
    const auto now = GetTickCount64();
    for (auto it = g_magazines.begin(); it != g_magazines.end();) {
        if (it->second + kMagazineLifetimeMs > now && g_magazines.size() <= kMagazineLimit) {
            ++it;
            continue;
        }
        void *actor = it->first;
        it = g_magazines.erase(it);
        if (auto native = g_nativeProps.extract(actor); !native.empty()) {
            ReleaseNativePhysics(actor, native.mapped(), true);
            reinterpret_cast<ThisPtrFn>(E().gameRemoveTemp)(game::Game(), nullptr, actor);
        }
    }
#endif
}
}  // namespace

#ifdef MML_ENGINE_PORT
namespace dynamics {
unsigned flags() { return g_provider.fn && ModAlive(g_provider.owner) ? g_provider.flags : 0; }
int dispatch(MmlPropPhysicsRequest request) {
    if (request.op == MML_PROP_PHYSICS_WALK_SWEEP) {
        if (CallProvider(request) != 1 || !request.walk || !controlled(request.walk->frame)) return 0;
        return engine::finite(request.walk->point);
    }
    return CallProvider(request);
}
bool managed(void *frame) {
    // A script can make its own actor on a bridge-created prop. Only skip
    // bodies already simulated by one of the SDK's own backends.
    auto *p = Find(frame);
    return p && (p->phys || p->physGone || p->external || p->want);
}
bool controlled(void *frame) {
    if (!frame) return false;
    if (auto *p = Find(frame); p && p->external) return true;
    int group{};
    return actorFor(frame) || DroppedItemImpactGroup(g_provider.owner, frame, &group);
}
bool eject(int variant, const V3 &point, const V3 &velocity, void *nativeFrame) {
    if (!nativeFrame || !std::isfinite(Dot(point, point)) || !std::isfinite(Dot(velocity, velocity))) return false;
    void *frame = MakeCartridge(nullptr, variant, point, velocity);
    if (!frame) return false;
    if (FrameSetOn(nativeFrame, false)) return true;
    std::string err;
    PropRemove(frame, &err);
    return false;
}
} // namespace dynamics
#endif

int PropSpawnCasings(MmlMod *mod, const MmlVec3 *positions, int count) {
    if (GetCurrentThreadId() != MainThread() || g_inProvider || !DebrisProvider() ||
        !positions || count <= 0) return 0;
    for (int i = 0; i < count; ++i) {
        const auto &p = positions[i];
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return 0;
    }
    std::vector<void *> created;
    created.reserve(count);
    for (int i = 0; i < count; ++i) {
        const auto &p = positions[i];
        void *frame = MakeCartridge(mod, 0, {p.x, p.y, p.z}, {});
        if (!frame) {
            std::string err;
            for (void *made : created) PropRemove(made, &err);
            return 0;
        }
        created.push_back(frame);
    }
    return count;
}

int PropPhysicsContact(MmlMod *mod, void *frame, const MmlVec3 *point, const MmlVec3 *normal) {
    if (GetCurrentThreadId() != MainThread() || !g_provider.fn || g_provider.owner != mod || !frame ||
        !point || !normal) return 0;
    const V3 at{point->x,point->y,point->z}, surface{normal->x,normal->y,normal->z};
    if (!std::isfinite(Dot(at, at)) || !std::isfinite(Dot(surface, surface))) return 0;
    Prop *p = Find(frame);
    if (p && p->external && p->cartridge >= 0) {
        const auto now = GetTickCount64();
        if (p->lastContact + 85 > now) return 0;
        p->lastContact = now;
        if (!PlayPropImpact(true, p->cartridge, at, surface)) return 0;
        ++p->played;
        return 1;
    }

    constexpr int kDefaultRigidImpact = 0;
    int group = kDefaultRigidImpact;
    if (!p || !p->external) {
        if (void *actor = NativePropActor(frame)) {
#ifdef MML_ENGINE_PORT
            const int native = dynamics::soundGroup(actor);
#else
            const int native = game::at<int>(actor, game::PublicPhysics().impactGroup);
#endif
            if (native >= 0) group = native;
        } else if (!DroppedItemImpactGroup(mod, frame, &group)) {
            return 0;
        }
    }
    if (!PlayPropImpact(false, group, at, surface)) return 0;
    if (p) ++p->played;
    return 1;
}

#endif

void PropsFrame() {
#if !defined(MML_ENGINE_PORT) || defined(_WIN64)
    MaintainDebris();
#ifdef MML_ENGINE_PORT
    dynamics::stepFrame();
#else
    NativePropsFrame();
#endif
#endif
    for (Prop &p : g_props) {
        if (!p.want || p.physGone) continue;
        p.want = false;
        std::string err;
        const auto pending = p.wantP;
        if (!PropPhysics(p.frame, &pending, &err))
            Log(MML_LOG_WARN, "props", "%s: physics not made again: %s", p.model.c_str(), err.c_str());
    }
}

namespace {
void Unmake(Prop &p) {
    AnimUnlist(p);
    TakePhysicsOut(p);   // (the actor keeps its own reference until its destructor)
    if (p.physGone) SavePlacement(p.physGone, p.frame, true);   // (its GameDone must not link the frame back)
    void *frame = p.frame;
    auto f = [&] {
        reinterpret_cast<LinkToFn>(Vt(frame, kVtLinkTo))(frame, nullptr, 0);
        reinterpret_cast<ReleaseFn>(Vt(frame, kVtRelease))(frame);
    };
    Guarded(f);
}
} // namespace

bool PropRemove(void *prop, std::string *err) {
    if (g_inProvider) { *err = "cannot change the prop collection from a physics callback"; return false; }
    auto it = std::find_if(g_props.begin(), g_props.end(), [&](const Prop &p) { return p.frame == prop; });
    if (it == g_props.end()) { *err = "not a prop (props.list)"; return false; }
    // (its children props first go into the world where they are)
    for (Prop &c : g_props)
        if (c.frame != prop && c.parent && InChain(c.parent, prop)) { std::string e; PropAttach(c.frame, nullptr, true, &e); }
    it = std::find_if(g_props.begin(), g_props.end(), [&](const Prop &p) { return p.frame == prop; });
    Unmake(*it);
    g_props.erase(it);
    return true;
}

void PropsModGone(MmlMod *mod) {
    if (g_provider.owner == mod) {
        g_provider = {};
#ifndef MML_ENGINE_PORT
        ClearNativePhysics(true);
#elif defined(_WIN64)
        dynamics::clear(true);
#endif
        for (auto &p : g_props) ReleaseExternal(p);
    }
    std::vector<void *> mine;
    for (const Prop &p : g_props) if (p.mod == mod) mine.push_back(p.frame);
    std::string err;
    for (void *f : mine) PropRemove(f, &err);
}
int PropPhysicsProvider(MmlMod *mod, MmlPropPhysicsFn fn, void *user, uint32_t flags) {
    if (GetCurrentThreadId() != MainThread() || g_inProvider || (g_provider.owner && g_provider.owner != mod)) return 0;
#if defined(MML_ENGINE_PORT) && defined(_WIN64)
    if (!PhysKnown() || !dynamics::install(flags)) return 0;
    dynamics::clear(true);
#elif defined(MML_ENGINE_PORT)
    if (!PhysKnown() || flags) return 0;
#else
    if ((flags & ~(MML_PROP_PHYSICS_NATIVE | MML_PROP_PHYSICS_DEBRIS | MML_PROP_PHYSICS_WALK)) ||
        ((flags & MML_PROP_PHYSICS_WALK) && !InstallWalkPhysics()) ||
        ((flags & MML_PROP_PHYSICS_NATIVE) && !InstallNativePhysics()) ||
        ((flags & MML_PROP_PHYSICS_DEBRIS) && !InstallWeaponDebris())) return 0;
    ClearNativePhysics(true);
#endif
    for (auto &p : g_props) ReleaseExternal(p);
    g_provider = fn ? PhysicsProvider{mod, fn, user, flags} : PhysicsProvider{};
    return 1;
}

int PropPhysicsPose(MmlMod *mod, void *prop, const MmlVec3 *position, const float rotation[4]) {
    if (GetCurrentThreadId() != MainThread() || g_provider.owner != mod || !position || !rotation) return 0;
    auto *p = Find(prop);
#if defined(MML_ENGINE_PORT) && !defined(_WIN64)
    if (!p || !p->external) return 0;
#else
    void *native = NativePropActor(prop);
    if ((!p || !p->external) && !native) return 0;
#endif
    MmlVec3 local;
#ifdef MML_ENGINE_PORT
    if (!engine::localPoint(prop, position, &local)) return 0;
#else
    if (!FrameWorldToParent(prop, position, &local)) return 0;
#endif
    Q q{rotation[0], rotation[1], rotation[2], rotation[3]};
    const float len = std::hypot(std::hypot(q.w, q.x), std::hypot(q.y, q.z));
    if (!std::isfinite(len) || len < 1e-6f) return 0;
    float desired[16], parent[16];
    q = {q.w/len,q.x/len,q.y/len,q.z/len};
    QuatMatrix(q, desired);
    if (void *f = ParentInChain(prop); f && FrameWorld(f, parent))
        q = QuatOf(M3::FromWorld(desired) * M3::FromWorld(parent).T());
#ifdef MML_ENGINE_PORT
    const V3 pos{local.x, local.y, local.z};
    if (!engine::placeFrame(prop, &pos, &q, nullptr)) return 0;
#else
    const float localRotation[] = {q.w,q.x,q.y,q.z};
    if (!FrameLocalWrite(prop, &local, localRotation) || !FrameRefresh(prop, false)) return 0;
#endif
    bool refreshed = true;
    auto move = [&] {
        IntoWorld(prop);
#ifndef MML_ENGINE_PORT
        if (native) reinterpret_cast<NativeRefresh>(game::PublicPhysics().refresh)(native, nullptr);
#elif defined(_WIN64)
        if (native) refreshed = dynamics::refresh(native);
#endif
    };
    return Guarded(move) == 0 && refreshed;
}
#if !defined(MML_ENGINE_PORT) || defined(_WIN64)
int PropPhysicsMotion(MmlMod *mod, void *frame, const MmlVec3 *linear, const MmlVec3 *angular) {
    if (GetCurrentThreadId() != MainThread() || g_provider.owner != mod || !linear || !angular) return 0;
    void *native = NativePropActor(frame);
    if (!native) return 0;
    const auto finite = [](MmlVec3 value) { return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z); };
    if (!finite(*linear) || !finite(*angular)) return 0;
#ifdef MML_ENGINE_PORT
    return dynamics::motion(native, *linear, *angular);
#else
    const auto &layout = game::PublicPhysics();
    auto write = [&] {
        game::at<V3>(native, layout.linear) = {linear->x,linear->y,linear->z};
        game::at<V3>(native, layout.angular) = {angular->x,angular->y,angular->z};
    };
    return Guarded(write) == 0;
#endif
}
#endif
void PropsMissionClose() {   // (before the mission's world goes: the props unlinked and released; the physical objects
                             // go with the mission's actors, each releasing its own reference)
#ifndef MML_ENGINE_PORT
    ClearNativePhysics(false);
    for (void *&voice : g_rigidImpactVoices) {
        if (!voice) continue;
        auto release = [&] {
            reinterpret_cast<SetOnFn>(Vt(voice, kVtSetOn))(voice, false);
            reinterpret_cast<LinkToFn>(Vt(voice, kVtLinkTo))(voice, nullptr, 0);
            FrameRelease(voice);
        };
        Guarded(release);
        voice = nullptr;
    }
    g_magazines.clear();
    g_cartridgeEjections.clear();
#elif defined(_WIN64)
    dynamics::reset();
#endif
    for (Prop &p : g_props) {
        if (p.phys) p.physGone = p.phys;   // (the mission deletes its temporary actors itself)
        p.phys = nullptr;
        Unmake(p);          // (off the mission's list of animated models too)
    }
    g_props.clear();
}
void PropsActorGone(void *actor) {   // (its destructor, before the game's: props on it go into the world)
#ifdef MML_ENGINE_PORT
#ifdef _WIN64
    dynamics::forget(actor);
#endif
    if (g_props.empty() || !actor) return;
#else
    g_magazines.erase(actor);
    g_cartridgeEjections.erase(actor);
    if (auto native = g_nativeProps.extract(actor); !native.empty()) ReleaseNativePhysics(actor, native.mapped(), false);
#endif
    bool ours = false;
    for (Prop &p : g_props) {
        if (p.physGone == actor) { p.physGone = nullptr; ours = true; }
        if (p.phys == actor) { p.phys = nullptr; ours = true; }   // (the game destroyed it: the prop stays where it lies)
    }
#ifdef MML_ENGINE_PORT
    void *model = engine::world.frame(actor);
#else
    if (ours) return;   // (its frame is the prop's: what hangs on it stays)
    void *model = game::at<void *>(actor, game::kActorFrame);
#endif
    if (!model) return;
    for (Prop &p : g_props)
        if (p.parent && InChain(p.parent, model)) {
            std::string err;
            PropAttach(p.frame, nullptr, true, &err);
        }
}

#ifndef MML_ENGINE_PORT
void *ActorFrame(void *actor) {
    void *f = nullptr;
    auto g = [&] {
        int t = game::at<int>(actor, game::kActorType);
        if (t > 0 && t < 64) f = game::at<void *>(actor, game::kActorFrame);
    };
    if (!actor || Guarded(g)) return nullptr;
    return f;
}
int FrameWorld(void *frame, float out[16]) {
    bool ok = false;
    auto g = [&] {
        const float *w = game::WorldMatrix(frame);
        if (w) { memcpy(out, w, 64); ok = true; }
    };
    if (!frame || !game::g_exe || Guarded(g)) return 0;
    return ok ? 1 : 0;
}
#endif

namespace {
bool IsVec(const json &v) { return v.is_array() && v.size() == 3 && v[0].is_number() && v[1].is_number() && v[2].is_number(); }
json R3(const float *v) { return json::array({std::round(v[0] * 1000) / 1000, std::round(v[1] * 1000) / 1000, std::round(v[2] * 1000) / 1000}); }

// A parent from the bridge: none, "world"; an actor ("player", "car", "0x...") and `bone` (a frame's name in its
// model: "r_hand", "neck"...); `frame`: any frame's address (another prop's too).
bool Parent(const json &p, void **out, std::string *err) {
    *out = nullptr;
    if (p.contains("frame") && p["frame"].is_string()) {
        *out = reinterpret_cast<void *>(ParseAddress(p["frame"].get<std::string>()));
        if (!*out) { *err = "frame: an address"; return false; }
        return true;
    }
    std::string a = p.value("parent", "world");
    if (a == "world" || a.empty()) return true;
    void *actor = nullptr;
    if (!ParseActor(a, &actor, err)) { *err = "parent: " + *err; return false; }
    void *model = ActorFrame(actor);
    if (!model) { *err = "parent: the actor has no model"; return false; }
    if (p.contains("bone") && p["bone"].is_string()) {
        std::string b = p["bone"].get<std::string>();
        void *f = nullptr;
        auto g = [&] { f = FindFrame(model, b.c_str()); };
        Guarded(g);
        if (!f) { *err = "bone: no frame \"" + b + "\" in its model"; return false; }
        *out = f;
    } else {
        *out = model;
    }
    return true;
}

// pos/rot/dir/scale from the bridge: `rot` [w, x, y, z]; or `dir` [x, y, z] (where the prop's z axis points; y up).
bool Pose(const json &p, float *pos, bool *havePos, float *rot, bool *haveRot, float *scale) {
    *havePos = *haveRot = false;
    if (p.contains("pos") && IsVec(p["pos"])) { for (int i = 0; i < 3; i++) pos[i] = p["pos"][i].get<float>(); *havePos = true; }
    if (p.contains("rot") && p["rot"].is_array() && p["rot"].size() == 4) { for (int i = 0; i < 4; i++) rot[i] = p["rot"][i].get<float>(); *haveRot = true; }
    else if (p.contains("dir") && IsVec(p["dir"])) {
        V3 z = Norm({p["dir"][0].get<float>(), p["dir"][1].get<float>(), p["dir"][2].get<float>()}, {0, 0, 1});
        V3 up{0, 1, 0};
        if (std::fabs(Dot(z, up)) > 0.99f) up = {1, 0, 0};
        V3 x = Norm(Cross(up, z), {1, 0, 0}), y = Cross(z, x);
        Q q = QuatOf(M3{{x, y, z}});
        rot[0] = q.w; rot[1] = q.x; rot[2] = q.y; rot[3] = q.z;
        *haveRot = true;
    }
    *scale = p.value("scale", 0.0f);
    return true;
}

json PropJson(const Prop &p) {
    json j = {{"prop", HexOf(p.frame)}, {"model", p.model}, {"by", p.mod ? ModIdOf(p.mod) : "bridge"}, {"on", p.on},
              {"parent", p.parent ? HexOf(p.parent) : "world"}};
    float w[16];
    if (FrameWorld(p.frame, w)) {
        j["pos"] = R3(w + 12);
        j["axes"] = {R3(w), R3(w + 4), R3(w + 8)};
    }
    auto name = [&](void *f) -> std::string {
        std::string s;
        auto g = [&] { const char *n = FrameLabel(f); if (n) s.assign(n, strnlen(n, 64)); };
        Guarded(g);
        return s;
    };
    if (p.parent) j["parent_name"] = name(p.parent);
    j["name"] = name(p.frame);
    if (!p.anim.empty()) {
        MmlPropAnim a{};
        PropAnimState(p.frame, &a);
        j["anim"] = {{"file", a.anim}, {"playing", a.playing != 0}, {"loop", a.loop != 0}, {"ms", a.time_ms}, {"length_ms", a.length_ms},
                     {"weight", a.weight}};
    }
    if (p.external) j["physics"] = {{"backend", "model"}, {"mass", p.cartridge >= 0 ? p.physP.mass : std::max(p.physP.mass, 1.f)}};
    else if (p.phys) j["physics"] = {{"actor", HexOf(p.phys)}, {"mass", p.physP.mass > 1 ? p.physP.mass : 1.0f}};
    else if (p.want) j["physics"] = {{"pending", true}};
    if (p.cartridge >= 0) j["debris"] = {{"kind", "cartridge"}, {"sounds", p.played}};
    return j;
}
} // namespace

bool PropsMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
#ifdef MML_ENGINE_PORT
    if ((method == "prop.physics" || method == "prop.push") && !PhysKnown()) return false;
#endif
    if (method != "props.list" && method != "prop.create" && method != "prop.place" && method != "prop.attach" && method != "prop.show" &&
        method != "prop.remove" && method != "prop.anim" && method != "prop.physics" && method != "prop.push")
        return false;
    *ok = false;
    json p = json::parse(paramsJson.empty() ? "null" : paramsJson, nullptr, false);
    if (!p.is_object()) p = json::object();
    auto dump = [](const json &j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); };
    std::string err;
    try {
        if (method == "props.list") {
            json list = json::array();
            for (const Prop &pr : g_props) list.push_back(PropJson(pr));
            *reply = dump({{"known", Known()}, {"props", list}});
            *ok = true;
            return true;
        }
        if (method == "prop.remove" && p.value("all", false)) {
            std::vector<void *> all;
            for (const Prop &pr : g_props) all.push_back(pr.frame);
            for (void *f : all) PropRemove(f, &err);
            *reply = dump({{"removed", all.size()}});
            *ok = true;
            return true;
        }
        void *prop = nullptr;
        if (method != "prop.create") {
            prop = reinterpret_cast<void *>(ParseAddress(p.value("prop", "")));
            if (!Find(prop)) { *reply = method + ": prop: not a prop (props.list)"; return true; }
        }
        float pos[3] = {0, 0, 0}, rot[4] = {1, 0, 0, 0}, scale = 0;
        bool havePos, haveRot;
        Pose(p, pos, &havePos, rot, &haveRot, &scale);
        if (method == "prop.create") {
            void *parent = nullptr;
            if (!Parent(p, &parent, &err)) { *reply = "prop.create: " + err; return true; }
            if (!parent && !havePos) {   // `at`: a point or an actor and `ahead` metres in front of it, at its feet
                json at = p.contains("at") ? p["at"] : json("player");
                if (IsVec(at)) { for (int i = 0; i < 3; i++) pos[i] = at[i].get<float>(); }
                else {
                    void *a = nullptr;
                    if (!ParseActor(at.is_string() ? at.get<std::string>() : "player", &a, &err)) { *reply = "prop.create: at: " + err; return true; }
                    float w[16];
                    if (!FrameWorld(ActorFrame(a), w)) { *reply = "prop.create: at: the actor has no model"; return true; }
                    float ahead = p.value("ahead", 2.0f);
                    for (int i = 0; i < 3; i++) pos[i] = w[12 + i] + w[8 + i] * ahead;
                    pos[1] += p.value("up", 1.0f);
                }
            }
            void *made = PropCreate(nullptr, p.value("model", "").c_str(), parent, pos, haveRot ? rot : nullptr, scale, &err);
            if (!made) { *reply = "prop.create: " + err; return true; }
            *reply = dump(PropJson(*Find(made)));
        } else if (method == "prop.place") {
            if (!PropPlace(prop, havePos ? pos : nullptr, haveRot ? rot : nullptr, scale, &err)) { *reply = "prop.place: " + err; return true; }
            *reply = dump(PropJson(*Find(prop)));
        } else if (method == "prop.attach") {
            void *parent = nullptr;
            if (!Parent(p, &parent, &err)) { *reply = "prop.attach: " + err; return true; }
            if (!PropAttach(prop, parent, p.value("keep", true), &err)) { *reply = "prop.attach: " + err; return true; }
            if (!p.value("keep", true) && (havePos || haveRot || scale > 0)) PropPlace(prop, havePos ? pos : nullptr, haveRot ? rot : nullptr, scale, &err);
            *reply = dump(PropJson(*Find(prop)));
        } else if (method == "prop.show") {
            if (!PropShow(prop, p.value("on", true), &err)) { *reply = "prop.show: " + err; return true; }
            *reply = dump(PropJson(*Find(prop)));
        } else if (method == "prop.anim") {
            if (p.value("stop", false)) {
                if (!PropAnimStop(prop, &err)) { *reply = "prop.anim: " + err; return true; }
            } else {
                std::string a = p.value("play", "");
                if (a.empty()) { *reply = "prop.anim: play: an animation of anims\\ (\"walk1\"), or stop: true"; return true; }
                int n = PropAnimPlay(prop, a.c_str(), p.value("loop", false) ? MML_PROP_ANIM_LOOP : 0, p.value("weight", 1.0f), &err);
                if (n <= 0) { *reply = "prop.anim: " + err; return true; }
            }
            *reply = dump(PropJson(*Find(prop)));
        } else if (method == "prop.physics") {
            if (!p.value("on", true)) {
                if (!PropPhysics(prop, nullptr, &err)) { *reply = "prop.physics: " + err; return true; }
            } else {
                MmlPropPhysics ph{};
                ph.mass = p.value("mass", 10.0f);
                if (p.contains("velocity") && IsVec(p["velocity"]))
                    for (int i = 0; i < 3; i++) ph.velocity[i] = p["velocity"][i].get<float>();
                if (!PropPhysics(prop, &ph, &err)) { *reply = "prop.physics: " + err; return true; }
            }
            *reply = dump(PropJson(*Find(prop)));
        } else if (method == "prop.push") {
            if (!p.contains("impulse") || !IsVec(p["impulse"])) { *reply = "prop.push: impulse: [x, y, z] (kg m/s)"; return true; }
            float imp[3], at[3];
            for (int i = 0; i < 3; i++) imp[i] = p["impulse"][i].get<float>();
            bool haveAt = p.contains("at") && IsVec(p["at"]);
            if (haveAt) for (int i = 0; i < 3; i++) at[i] = p["at"][i].get<float>();
            if (!PropPush(prop, imp, haveAt ? at : nullptr, &err)) { *reply = "prop.push: " + err; return true; }
            *reply = dump(PropJson(*Find(prop)));
        } else {
            if (!PropRemove(prop, &err)) { *reply = "prop.remove: " + err; return true; }
            *reply = dump({{"removed", 1}});
        }
        *ok = true;
    } catch (const json::exception &e) {
        *reply = e.what();
    }
    return true;
}

} // namespace host
