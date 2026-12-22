#ifndef MML_ENGINE_ANIMALS_H
#define MML_ENGINE_ANIMALS_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Optional, per engine executable. The two native collision handles are
 * consecutive pointers. Hit goes through the instrumented game virtual. */
typedef struct MmlEngineAnimals {
    unsigned size, position, facing, move, state, health, volumes;
    void (__cdecl *resume)(void *actor);
    void (__cdecl *hit)(void *actor, const float *origin, const float *dir, float damage, void *attacker);
    int (__cdecl *blood)(const float *point, const float *velocity, float amount);
} MmlEngineAnimals;
MML_ENGINE_API int __cdecl mml_engine_bind_animals(const MmlEngineAnimals *api);
MML_ENGINE_API int __cdecl mml_engine_dog_ai(void *actor, unsigned elapsed);
MML_ENGINE_API void __cdecl mml_engine_dog_hit(void *actor, int type, float before,
    float damage, void *attacker, const void *origin, const void *direction);
#ifdef __cplusplus
}
#endif
#endif
