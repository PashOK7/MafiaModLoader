// The physical actor stays in its mission and in the native save lists.
// Only the two integration steps and the OBB grid entry change owners.
// All addresses belong to the verified Hf1 profile.
#include "hf1_prop_dynamics.h"
#include "scene.h"
#include "services.h"
#include "../host/prop_walk.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <intrin.h>
#include <unordered_map>
#include <vector>

namespace host::dynamics {
namespace {
using engine::world;
Sites s{};
template<class T> T &at(void *p, size_t offset) {
    return *reinterpret_cast<T *>(static_cast<unsigned char *>(p) + offset);
}
template<class F> F slot(void *object, unsigned index) {
    return reinterpret_cast<F>((*static_cast<void ***>(object))[index]);
}
using Step = void (*)(void *, unsigned);
using Actor = void (*)(void *);
using Add = void (*)(void *, void *);
using Impulse = void (*)(void *, const float *, const float *);
using Sweep = void *(*)(void *, const V3 *, const V3 *, float, V3 *, V3 *, unsigned, unsigned);
using Walk = void *(*)(void *, const V3 *, const V3 *, V3 *);
Step nextStep, nextUpdate, nextCartridge;
Actor nextDone;
Add nextAdd;
Impulse nextImpulse;
Walk nextWalk;
Sweep nextSphere;
WalkScope *walking;
std::unordered_map<void *, void *> adopted;
std::unordered_map<void *, ULONGLONG> magazines;
enum class Slot { Pending, Transferred };
std::unordered_map<void *, Slot> casings;
void *offered;
ULONGLONG nextScan;
void *voices[8]{};
using Receivers = std::vector<std::pair<void *, int>>;
std::unordered_map<void *, Receivers> receivers;

constexpr unsigned grid = 0xe0, cell = grid + 0x18, origin = grid + 0x20;
constexpr unsigned linear = 0x268, angular = 0x274;
constexpr unsigned state = 0x28, position = 0x30;
constexpr unsigned kinds[] = {0x20, 0x1a, 0x23};
constexpr ULONGLONG magazineLife = 45000;
constexpr size_t magazineLimit = 24;

bool supported(void *a) {
    for (unsigned i = 0; i != std::size(kinds); ++i)
        if (at<void *>(a, 0) == s.classes[i] && world.type(a) == static_cast<int>(kinds[i])) return true;
    return false;
}

void onStep(void *a, unsigned ms) {
    if (adopted.empty() || !adopted.contains(a)) nextStep(a, ms);
}
void onUpdate(void *a, unsigned ms) {
    if (adopted.empty() || !adopted.contains(a)) nextUpdate(a, ms);
}
void onImpulse(void *a, const float *force, const float *point) {
    const auto found = adopted.find(a);
    if (found == adopted.end()) return nextImpulse(a, force, point);
    if (!force || !point) return;
    MmlPropPhysicsRequest request{sizeof request, MML_PROP_PHYSICS_IMPULSE, found->second};
    request.native_actor = a;
    request.impulse = {force[0], force[1], force[2]};
    request.point = {point[0], point[1], point[2]};
    dispatch(request);
}

void release(void *a, void *frame, bool restore) {
    restoreShadows(frame);
    if (restore) {
        bool returned = false;
        engine::attempt([&] {
            if (world.frame(a) != frame || !supported(a) || at<int>(a, state) == 2) return;
            refresh(a);
            // The native impulse entry resets both rest timers. A sleeping
            // object also needs to rejoin the game's list of active actors.
            at<unsigned>(a, 0xc4) = 0;
            at<float>(a, 0x374) = 0;
            if (!at<void *>(a, cell)) s.insert(world.collision->self, &at<unsigned>(a, grid));
            if (at<int>(a, state) == 1) s.setState(a, 0);
            returned = at<void *>(a, cell) != nullptr;
        });
        if (!returned) HWARN("props: could not return native physics for %p to the grid", a);
    }
    MmlPropPhysicsRequest request{sizeof request, MML_PROP_PHYSICS_REMOVE, frame};
    request.native_actor = a;
    dispatch(request);
}

void onDone(void *a) {
    // GameDone may precede the destructor by several ticks or be followed
    // by another GameInit on a pooled actor. Remove once, while it is live.
    forget(a);
    nextDone(a);
}

void onAdd(void *game, void *a) {
    auto *site = _ReturnAddress();
    const auto enabled = flags();
    const bool ejection = site == s.ejections[0] || site == s.ejections[1];
    if (ejection) {
        // This is the slot actually chosen by NewCartidge, even when the
        // engine elides GameInit because it is recycling a live slot.
        if (auto old = casings.extract(a); !old.empty() && old.mapped() == Slot::Transferred)
            FrameSetOn(world.frame(a), true);
        if (enabled & MML_PROP_PHYSICS_DEBRIS) casings.emplace(a, Slot::Pending);
    }
    nextAdd(game, a);
    if (!enabled || ejection || !a) return;
    if (site == s.magazine && (enabled & MML_PROP_PHYSICS_DEBRIS))
        magazines.insert_or_assign(a, GetTickCount64());
    if (supported(a)) {
        if (at<void *>(a, 0) == s.classes[1]) MeshesTopologyChanged();
        nextScan = 0;
    }
}

void onCartridge(void *a, unsigned ms) {
    auto it = casings.find(a);
    if (it == casings.end()) return nextCartridge(a, ms);
    if (it->second == Slot::Transferred) return;
    casings.erase(it);
    auto *game = world.game();
    if (game && (flags() & MML_PROP_PHYSICS_DEBRIS)) {
        V3 velocity = at<V3>(a, 0x98) * at<float>(a, 0xa4);
        velocity.y -= at<float>(a, 0xa8);
        const V3 point = at<V3>(a, position);
        if (eject(at<unsigned char>(a, 0x190) != 0, point, velocity, world.frame(a))) {
            casings.emplace(a, Slot::Transferred);
            at<unsigned char>(a, 0x70) = 0; // visibility restored by C_actor::GameDone
            s.invalidate(game, a, 0);
            world.factory->remove(a);
            return;
        }
    }
    nextCartridge(a, ms);
}

void *onSphere(void *self, const V3 *from, const V3 *delta, float radius, V3 *centre,
               V3 *normal, unsigned moving, unsigned fixed) {
    auto *site = _ReturnAddress();
    void *native = nextSphere(self, from, delta, radius, centre, normal, moving, fixed);
    if (!walking || GetCurrentThreadId() != MainThread()) return native;
    for (unsigned i = 0; i != std::size(s.spheres); ++i)
        if (site == s.spheres[i])
            return walking->sweep(i, native, *s.distance, from, delta, radius, centre, normal, dispatch);
    return native;
}

void *onWalk(void *human, const V3 *from, const V3 *delta, V3 *out) {
    if (GetCurrentThreadId() != MainThread() || walking || !(flags() & MML_PROP_PHYSICS_WALK) ||
        MissionState() != MML_MISSION_RUNNING || !world.game() || world.player(world.game()) != human)
        return nextWalk(human, from, delta, out);
    WalkScope scope{human, *delta};
    void *result;
    walking = &scope;
    __try { result = nextWalk(human, from, delta, out); }
    __finally { walking = nullptr; }
    scope.notify(dispatch);
    return result;
}

void offer(void *a, bool magazine) {
    if (!a || offered || adopted.contains(a)) return;
    MmlPropPhysicsRequest req{sizeof req, MML_PROP_PHYSICS_CREATE};
    if (!engine::attempt([&] {
        if (!supported(a) || at<int>(a, state) == 2 || !at<void *>(a, cell)) return;
        auto *frame = world.frame(a);
        if (!frame || managed(frame)) return;
        req.initial.mass = magazine ? .25f : at<float>(a, 0x258);
        if (!std::isfinite(req.initial.mass) || req.initial.mass <= 0.f) return;
        if (!engine::finite(at<MmlVec3>(a, linear)) || !engine::finite(at<MmlVec3>(a, angular))) return;
        memcpy(req.initial.velocity, &at<MmlVec3>(a, linear), sizeof req.initial.velocity);
        req.angular_velocity = at<MmlVec3>(a, angular);
        req.flags = magazine ? MML_PROP_PHYSICS_DEBRIS : 0;
        req.native_actor = a;
        req.frame = frame;
    }) || !req.frame) return;

    offered = a;
    const bool accepted = dispatch(req) == 1;
    const bool current = offered == a;
    offered = nullptr;
    if (!accepted) return;
    if (current && engine::known(a, false) && world.frame(a) == req.frame && at<void *>(a, cell) &&
        engine::attempt([&] { s.erase(world.collision->self, &at<unsigned>(a, grid)); }) &&
        !at<void *>(a, cell)) {
        adopted.emplace(a, req.frame);
    } else {
        release(a, req.frame, false);
    }
}

void retireMagazines(ULONGLONG now) {
    while (!magazines.empty()) {
        auto oldest = std::min_element(magazines.begin(), magazines.end(),
            [](const auto &a, const auto &b) { return a.second < b.second; });
        if (magazines.size() <= magazineLimit && oldest->second + magazineLife > now) break;
        void *a = oldest->first;
        magazines.erase(oldest);
        auto active = adopted.extract(a);
        if (active.empty()) continue;
        release(a, active.mapped(), true);
        if (engine::known(a, false)) world.factory->remove(a);
    }
}
void setReceiver(void *visual, int mode) {
    slot<void (*)(void *, int)>(visual, 23)(visual, mode);
}
int __stdcall remember(void *f, void *ctx) {
    if (f) static_cast<std::vector<void *> *>(ctx)->push_back(f);
    return 1;
}
} // namespace

void bind(const Sites &sites) { s = sites; }

bool ready() {
    return s.step && s.update && s.done && s.impulse && s.add && s.cartridge && s.walk && s.sphere &&
           s.erase && s.insert && s.invalidate && s.setState && s.inverse && s.sound && s.table &&
           s.brassVoices && s.distanceLimit && s.distance && EnginePropBodiesReady() && EngineCollisionReady() &&
           EngineDropsReady() && EngineSoundReady() && world.objects && world.frames->children && world.frames->set_on;
}
bool install(unsigned options) {
    if (options & ~(MML_PROP_PHYSICS_NATIVE | MML_PROP_PHYSICS_DEBRIS | MML_PROP_PHYSICS_WALK)) return false;
    if (!options) return true;
    if (!ready()) return false;
    std::string err;
    auto hook = [&](void *entry, auto fn, auto &next) {
        return next || HookAdd(nullptr, reinterpret_cast<uintptr_t>(entry), reinterpret_cast<void *>(fn),
                               reinterpret_cast<void **>(&next), &err);
    };
    if ((options & MML_PROP_PHYSICS_WALK) &&
        !(hook(s.sphere, onSphere, nextSphere) && hook(s.walk, onWalk, nextWalk))) return false;
    if ((options & (MML_PROP_PHYSICS_NATIVE | MML_PROP_PHYSICS_DEBRIS)) &&
        !(hook(s.step, onStep, nextStep) && hook(s.update, onUpdate, nextUpdate) && hook(s.done, onDone, nextDone) &&
          hook(s.impulse, onImpulse, nextImpulse) && hook(s.add, onAdd, nextAdd))) return false;
    return !(options & MML_PROP_PHYSICS_DEBRIS) || hook(s.cartridge, onCartridge, nextCartridge);
}

void *actorFor(void *frame) {
    for (const auto &[a, f] : adopted) if (f == frame) return a;
    return nullptr;
}
int soundGroup(void *a) { return at<int>(a, 0x394); }

bool refresh(void *a) {
    // UpdateImportantVariables is inlined on Hf1. Mirror its matrix,
    // inverse, two rotation-only copies, centre and three basis vectors.
    float m[16]{}, inv[16]{};
    if (!engine::matrix(world.frame(a), m) || !s.inverse(inv, m)) return false;
    memcpy(&at<float>(a, 0x154), m, sizeof m);
    memcpy(&at<float>(a, 0x194), inv, sizeof inv);
    const V3 pos{m[12], m[13], m[14]};
    at<V3>(a, position) = at<V3>(a, origin) = pos;
    at<V3>(a, 0xc8) = {m[0], m[1], m[2]};
    at<V3>(a, 0xd4) = {m[4], m[5], m[6]};
    at<V3>(a, 0x3c) = {m[8], m[9], m[10]};
    at<V3>(a, 0xac) = at<bool>(a, 0x9e) ? pos + M3::Raw(m).Apply(at<V3>(a, 0xa0)) : pos;
    m[12] = m[13] = m[14] = inv[12] = inv[13] = inv[14] = 0.f;
    memcpy(&at<float>(a, 0x1d4), m, sizeof m);
    memcpy(&at<float>(a, 0x214), inv, sizeof inv);
    return true;
}
bool motion(void *a, const MmlVec3 &velocity, const MmlVec3 &spin) {
    return engine::attempt([&] {
        at<MmlVec3>(a, linear) = velocity;
        at<MmlVec3>(a, angular) = spin;
    });
}

void stepFrame() {
    if (!(flags() & (MML_PROP_PHYSICS_NATIVE | MML_PROP_PHYSICS_DEBRIS)) || !engine::ready()) return;
    const auto now = GetTickCount64();
    retireMagazines(now);
    if (now < nextScan) return;
    nextScan = now + 250;
    std::vector<void *> actors;
    if (!engine::collectActors(-1, false, actors)) return;
    for (void *a : actors) {
        const bool magazine = magazines.contains(a);
        if (!(flags() & (magazine ? MML_PROP_PHYSICS_DEBRIS : MML_PROP_PHYSICS_NATIVE))) continue;
        offer(a, magazine);
    }
}

void forget(void *a) {
    if (!a) return;
    if (offered == a) offered = nullptr;
    magazines.erase(a);
    casings.erase(a);
    if (auto body = adopted.extract(a); !body.empty()) release(a, body.mapped(), false);
}
void clear(bool restore) {
    auto bodies = std::move(adopted);
    adopted.clear();
    offered = nullptr;
    for (const auto &[a, f] : bodies) release(a, f, restore);
    magazines.clear();
    nextScan = 0;
}
void restoreShadows(void *frame) {
    auto kept = receivers.extract(frame);
    if (kept.empty()) return;
    for (const auto &[visual, mode] : kept.mapped())
        engine::attempt([&] {
            setReceiver(visual, mode);
            slot<unsigned long (*)(void *)>(visual, 0)(visual);
        });
}
int suppressShadows(void *frame) {
    if (receivers.contains(frame)) return 1;
    auto &saved = receivers[frame];
    if (!engine::attempt([&] {
        std::vector<void *> frames{frame};
        for (size_t i = 0; i != frames.size(); ++i) {
            void *f = frames[i];
            world.frames->children(f, remember, &frames);
            if (at<unsigned>(f, 0x130) != 1) continue;
            const auto mode = slot<int (*)(void *)>(f, 24)(f);
            if (mode == 0) continue;
            saved.emplace_back(f, mode);
            ++at<unsigned>(f, 8);
            setReceiver(f, 0);
        }
    })) {
        restoreShadows(frame);
        return 0;
    }
    if (saved.empty()) receivers.erase(frame);
    return 1;
}

bool impact(bool cartridge, int group, const V3 &point, const V3 &normal) {
    if (!engine::ready() || group < 0 || group >= (cartridge ? 2 : 14)) return false;
    bool started = false;
    return engine::attempt([&] {
        auto *scene = world.scene();
        float camera[16];
        if (!scene || !engine::matrix(at<void *>(scene, 0x1e0), camera)) return;
        const V3 delta = V3{camera[12], camera[13], camera[14]} - point;
        if (Dot(delta, delta) >= *s.distanceLimit) return;

        const auto start = point + normal * .045f, end = point - normal * .045f;
        MmlHit hit{};
        const bool found = WorldRay(&start.x, &end.x, MML_WORLD_ALL | MML_WORLD_NO_PEOPLE, nullptr, &hit) > 0;
        if (!found && cartridge) return;
        const auto *collision = world.collision;
        const unsigned material = found ? hit.flags >> 24 : 1;
        const auto *table = *static_cast<const unsigned char *const *>(collision->materials);
        if (!table || material >= *collision->material_count) return;
        const size_t column = (cartridge ? 0x28 : 0x130) + 4 * group;
        const int sound = *reinterpret_cast<const int *>(table + 0x170 * material + column);
        if (sound < 0) return;

        // Pool entries for casings are owned by the game. A generic prop uses
        // a separate voice so it cannot starve the three ejection sounds.
        auto **pool = cartridge ? s.brassVoices : voices;
        const auto count = cartridge ? 3u : std::size(voices);
        for (size_t i = 0; i != count; ++i) {
            void *&voice = pool[i];
            if (!voice && !cartridge) voice = world.resources->create(4);
            if (!voice || slot<bool (*)(void *, bool)>(voice, 21)(voice, false)) continue;
            if (!s.sound(s.table, voice, sound) || !engine::placeFrame(voice, &point, nullptr, nullptr)) return;
            world.resources->sector(voice);
            world.frames->update(voice);
            world.frames->set_on(voice, true);
            started = true;
            return;
        }
    }) && started;
}
void reset() {
    clear(false);
    casings.clear();
    for (void *&voice : voices) {
        if (!voice) continue;
        engine::attempt([&] {
            world.frames->set_on(voice, false);
            slot<int (*)(void *, void *, unsigned)>(voice, 11)(voice, nullptr, 0);
            slot<unsigned long (*)(void *)>(voice, 0)(voice);
        });
        voice = nullptr;
    }
}
} // namespace host::dynamics
