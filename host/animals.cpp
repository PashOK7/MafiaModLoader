#include "host.h"
#ifdef MML_ENGINE_PORT
#include "../ports/animals.h"
#include "../ports/scene.h"
#else
#include "mml/game/effects.h"
#endif
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace host {
namespace {

#ifdef MML_ENGINE_PORT
MmlEngineAnimals dogs{};
template<class T> T &DogField(void *actor, unsigned offset) {
    return *reinterpret_cast<T *>(static_cast<char *>(actor) + offset);
}
#else
constexpr int kDogHealth = 0xD0, kDogState = 0xB4, kDogDeath = 0x0F, kRequestedFacing = 0xB8;
constexpr int kDogVolumeA = 0x234, kDogVolumeB = 0x238;
using AiFn = void(__fastcall *)(void *, void *, unsigned);
using HitFn = char(__fastcall *)(void *, void *, int, MmlVec3 *, MmlVec3 *, MmlVec3 *, float, void *, int, void *);
AiFn oAi;
HitFn oHit;
bool g_hooked;
#endif

struct Filter { MmlMod *owner; MmlDogAiFn fn; void *user; uint64_t revision; };
using Filters = std::vector<Filter>;
std::shared_ptr<const Filters> g_filters;
uint64_t g_revision;

bool IsDog(void *actor) {
#ifdef MML_ENGINE_PORT
    return actor && dogs.size && engine::known(actor, false) && engine::world.type(actor) == MML_ACTOR_DOG;
#else
    return actor && game::at<int>(actor, game::kActorType) == MML_ACTOR_DOG;
#endif
}

V3 Vec(MmlVec3 v) { return {v.x, v.y, v.z}; }
bool Finite(V3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

struct AiCall { const Filter &filter; const MmlDogState &dog; unsigned elapsed; int skip = 0; };
void InvokeAi(void *data) {
    auto &call = *static_cast<AiCall *>(data);
    call.skip = call.filter.fn(&call.dog, call.elapsed, call.filter.user);
}

bool SkipDogAi(void *actor, unsigned elapsed) {
    const auto snapshot = g_filters;
    if (snapshot) {
        MmlDogState dog{sizeof(MmlDogState)};
        if (DogState(actor, &dog)) {
            for (const Filter &f : *snapshot) {
                if (snapshot != g_filters && (!g_filters || std::none_of(g_filters->begin(), g_filters->end(),
                    [&](const Filter &live) { return live.revision == f.revision; }))) continue;
                AiCall call{f, dog, elapsed};
                if (ModCall(f.owner, InvokeAi, &call, "its dog AI filter") && call.skip) return true;
            }
        }
    }
    return false;
}

#ifndef MML_ENGINE_PORT
void __fastcall DogAi(void *actor, void *edx, unsigned elapsed) {
    if (!SkipDogAi(actor, elapsed)) oAi(actor, edx, elapsed);
}

char __fastcall DogHit(void *actor, void *edx, int type, MmlVec3 *dir, MmlVec3 *origin, MmlVec3 *point,
                       float damage, void *attacker, int flags, void *frame) {
    if (!Subscribed(MML_EVENT_DOG_HIT))
        return oHit(actor, edx, type, dir, origin, point, damage, attacker, flags, frame);
    MmlDogHit hit{sizeof(MmlDogHit), type, game::at<float>(actor, kDogHealth), 0.f, damage, attacker,
                  game::at<void *>(actor, game::kActorFrame), origin ? *origin : MmlVec3{}, dir ? *dir : MmlVec3{},
                  origin && dir};
    const char result = oHit(actor, edx, type, dir, origin, point, damage, attacker, flags, frame);
    hit.health_after = game::at<float>(actor, kDogHealth);
    MmlEvent event{};
    event.size = sizeof event;
    event.type = MML_EVENT_DOG_HIT;
    event.actor = actor;
    event.dog_hit = &hit;
    Dispatch(event);
    return result;
}

bool Matches(uintptr_t site, const uint8_t (&expected)[6]) {
    uint8_t actual[6];
    return site && MemRead(site, actual, sizeof actual) && memcmp(expected, actual, sizeof actual) == 0;
}

#endif

} // namespace

bool EnsureDogHooks(std::string *error) {
#ifdef MML_ENGINE_PORT
    if (EngineAnimalsReady()) return true;
    *error = "dog bindings unavailable";
    return false;
#else
    if (g_hooked) return true;
    if (!game::g_exe) { *error = "game build unavailable"; return false; }
    const auto &exe = game::Exe();
    constexpr uint8_t ai[] = {0x83, 0xEC, 0x5C, 0x53, 0x55, 0x8B};
    constexpr uint8_t hit[] = {0x83, 0xEC, 0x30, 0x56, 0x8B, 0xF1};
    if (!Matches(exe.dogAI, ai) || !Matches(exe.dogHit, hit)) {
        *error = "native dog sites differ";
        return false;
    }
    if (!HookAdd(nullptr, exe.dogAI, reinterpret_cast<void *>(&DogAi), reinterpret_cast<void **>(&oAi), error))
        return false;
    if (!HookAdd(nullptr, exe.dogHit, reinterpret_cast<void *>(&DogHit), reinterpret_cast<void **>(&oHit), error)) {
        HookRemove(nullptr, exe.dogAI);
        return false;
    }
    return g_hooked = true;
#endif
}

int DogAiFilter(MmlMod *mod, MmlDogAiFn filter, void *user, std::string *error) {
    if (!filter) { DogModGone(mod); return 1; }
    if (!EnsureDogHooks(error)) return 0;
    auto next = g_filters ? std::make_shared<Filters>(*g_filters) : std::make_shared<Filters>();
    auto existing = std::find_if(next->begin(), next->end(), [&](const Filter &f) { return f.owner == mod; });
    const Filter replacement{mod, filter, user, ++g_revision};
    if (existing == next->end()) next->push_back(replacement);
    else *existing = replacement;
    g_filters = std::move(next);
    return 1;
}

void DogModGone(MmlMod *mod) {
    if (!g_filters || std::none_of(g_filters->begin(), g_filters->end(), [&](const Filter &f) { return f.owner == mod; }))
        return;
    auto next = std::make_shared<Filters>(*g_filters);
    std::erase_if(*next, [&](const Filter &f) { return f.owner == mod; });
    if (next->empty()) g_filters.reset();
    else g_filters = std::move(next);
}

#ifndef MML_ENGINE_PORT
int DogState(void *actor, MmlDogState *state) {
    if (!game::g_exe || !state) return 0;
    __try {
        if (state->size < sizeof *state || !IsDog(actor)) return 0;
        auto *model = game::at<void *>(actor, game::kActorFrame);
        uint32_t flags = game::at<int>(actor, kDogState) == kDogDeath ? MML_DOG_DEATH_ANIMATION : 0;
        if (model && (game::at<uint32_t>(model, game::kFrameFlags) & 1)) flags |= MML_DOG_MODEL_VISIBLE;
        *state = {sizeof *state, flags, actor, model, {game::at<void *>(actor, kDogVolumeA), game::at<void *>(actor, kDogVolumeB)},
                  game::at<float>(actor, kDogHealth), game::at<MmlVec3>(actor, game::kActorPos),
                  game::at<MmlVec3>(actor, game::kActorFacing)};
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int DogPlace(void *actor, const MmlVec3 *position, const MmlVec3 *facing) {
    if (!game::g_exe || !position || !facing) return 0;
    __try {
        if (!IsDog(actor)) return 0;
        auto *model = game::at<void *>(actor, game::kActorFrame);
        const V3 at = Vec(*position), heading = Vec(*facing);
        if (!model || !Finite(at) || !Finite(heading)) return 0;
        const V3 up{0, 1, 0}, forward = Norm({heading.x, 0, heading.z}, {0, 0, 1});
        game::at<V3>(actor, game::kActorPos) = at;
        game::at<V3>(actor, game::kActorFacing) = forward;
        game::at<V3>(actor, kRequestedFacing) = forward;
        game::SetLocalPosition(model, at);
        game::SetLocalRotation(model, QuatOf(M3{{Cross(up, forward), up, forward}}));
        return FrameRefresh(model, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int DogResume(void *actor) {
    if (!game::g_exe) return 0;
    __try {
        if (!IsDog(actor) || game::at<float>(actor, kDogHealth) <= 0) return 0;
        using Choose = char(__thiscall *)(void *, int, int);
        using Animation = void(__thiscall *)(void *, int);
        reinterpret_cast<Choose>(game::Exe().dogChooseAction)(actor, 0xD, 0);
        reinterpret_cast<Animation>(game::Exe().dogSetAnim)(actor, 0);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int DogBulletHit(void *actor, const MmlVec3 *origin, const MmlVec3 *direction, float damage, void *attacker) {
    if (!game::g_exe || !origin || !direction || !std::isfinite(damage) || damage < 0) return 0;
    __try {
        if (!IsDog(actor) || !Finite(Vec(*origin)) || !Finite(Vec(*direction))) return 0;
        MmlVec3 from = *origin, dir = *direction;
        reinterpret_cast<HitFn>(game::Exe().dogHit)(actor, nullptr, 0, &dir, &from, nullptr, damage, attacker, 0, nullptr);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int BloodImpact(const MmlVec3 *position, const MmlVec3 *velocity, float amount) {
    if (!game::g_exe || !position || !velocity || !std::isfinite(amount)) return 0;
    __try {
        return Finite(Vec(*position)) && Finite(Vec(*velocity)) && game::EmitBloodImpact(Vec(*position), Vec(*velocity), amount);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

#else
bool EngineAnimalsBind(const MmlEngineAnimals *api) {
    if (!api || api->size < sizeof *api || !api->position || !api->facing || !api->move ||
        !api->state || !api->health || !api->volumes || !api->resume || !api->hit || !api->blood)
        return false;
    dogs = *api;
    return true;
}
bool EngineAnimalsReady() {
    return dogs.size && engine::world.frames && engine::world.frame && engine::world.type;
}
int DogState(void *actor, MmlDogState *state) {
    if (!state || !engine::ready()) return 0;
    __try {
        if (state->size < sizeof *state || !IsDog(actor)) return 0;
        auto *model = engine::world.frame(actor);
        uint32_t flags = DogField<int>(actor, dogs.state) == 15 ? MML_DOG_DEATH_ANIMATION : 0;
        if (model && FrameIsOn(model) == 1) flags |= MML_DOG_MODEL_VISIBLE;
        *state = {sizeof *state, flags, actor, model,
                  {DogField<void *>(actor, dogs.volumes), DogField<void *>(actor, dogs.volumes + sizeof(void *))},
                  DogField<float>(actor, dogs.health), DogField<MmlVec3>(actor, dogs.position),
                  DogField<MmlVec3>(actor, dogs.facing)};
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int DogPlace(void *actor, const MmlVec3 *position, const MmlVec3 *facing) {
    if (!position || !facing || !engine::ready()) return 0;
    __try {
        if (!IsDog(actor)) return 0;
        auto *model = engine::world.frame(actor);
        const V3 at = Vec(*position), heading = Vec(*facing);
        if (!model || !Finite(at) || !Finite(heading)) return 0;
        const V3 up{0, 1, 0}, forward = Norm({heading.x, 0, heading.z}, {0, 0, 1});
        const Q q = QuatOf(M3{{Cross(up, forward), up, forward}});
        if (!engine::placeFrame(model, &at, &q, nullptr)) return 0;
        DogField<V3>(actor, dogs.position) = at;
        DogField<V3>(actor, dogs.facing) = forward;
        DogField<V3>(actor, dogs.move) = forward;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int DogResume(void *actor) {
    if (!engine::ready()) return 0;
    __try {
        if (!IsDog(actor) || !(DogField<float>(actor, dogs.health) > 0)) return 0;
        dogs.resume(actor);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int DogBulletHit(void *actor, const MmlVec3 *origin, const MmlVec3 *direction, float damage, void *attacker) {
    if (!engine::ready() || !origin || !direction || !std::isfinite(damage) || damage < 0) return 0;
    __try {
        if (!IsDog(actor) || (attacker && !engine::known(attacker, false)) ||
            !Finite(Vec(*origin)) || !Finite(Vec(*direction))) return 0;
        dogs.hit(actor, &origin->x, &direction->x, damage, attacker);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
int BloodImpact(const MmlVec3 *position, const MmlVec3 *velocity, float amount) {
    if (!engine::ready() || !dogs.blood || !position || !velocity || !std::isfinite(amount) || !(amount > 0)) return 0;
    __try {
        return Finite(Vec(*position)) && Finite(Vec(*velocity)) && dogs.blood(&position->x, &velocity->x, amount);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void EngineDogHit(void *actor, int type, float before, float damage, void *attacker, const void *origin, const void *dir) {
    if (!dogs.size || !actor || !Subscribed(MML_EVENT_DOG_HIT)) return;
    MmlDogHit hit{sizeof hit, type, before, DogField<float>(actor, dogs.health), damage, attacker,
                  engine::world.frame(actor), {}, {}, origin && dir};
    if (origin) memcpy(&hit.origin, origin, sizeof hit.origin);
    if (dir) memcpy(&hit.direction, dir, sizeof hit.direction);
    MmlEvent event{};
    event.size = sizeof event;
    event.type = MML_EVENT_DOG_HIT;
    event.actor = actor;
    event.dog_hit = &hit;
    Dispatch(event);
}
#endif
} // namespace host

#ifdef MML_ENGINE_PORT
int __cdecl mml_engine_bind_animals(const MmlEngineAnimals *api) {
    return !host::MainThread() && host::EngineAnimalsBind(api);
}
int __cdecl mml_engine_dog_ai(void *actor, unsigned elapsed) {
    return host::SkipDogAi(actor, elapsed);
}
void __cdecl mml_engine_dog_hit(void *actor, int type, float before, float damage,
                                 void *attacker, const void *origin, const void *dir) {
    host::EngineDogHit(actor, type, before, damage, attacker, origin, dir);
}
#endif
