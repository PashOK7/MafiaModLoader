/* A synchronous native call. Do not retain actor pointers or Hit arguments.
 * The adapter calls before the game's human Hit, after any player override.
 * A negative answer suppresses the engine hit. A positive answer requests
 * a second callback with the same record immediately after the game returns.
 * A zero answer leaves the game untouched. */
#ifndef MML_ENGINE_COMBAT_H
#define MML_ENGINE_COMBAT_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct MmlEngineHit {
    void *human, *attacker;
    int type, part;
    float dir[3], pos[3], damage;
    int was_alive;
} MmlEngineHit;
/* The shot data is copied before the engine scatters a shotgun's pellets.
 * Delivery is after the native call, including nested explosions. */
enum { MML_EFFECT_SHOT = 1, MML_EFFECT_EXPLOSION = 2, MML_EFFECT_CAR_EXPLODED = 3 };
typedef struct MmlEngineEffect {
    int kind;
    void *actor;
    float pos[3], dir[3], damage, range;
    int count;
} MmlEngineEffect;

typedef struct MmlEngineCombat {
    unsigned size;
    /* Native dispatch through the person's virtual Hit. Does not skip
     * the player override. The actor events are part of this binding. */
    void (__cdecl *hit)(const MmlEngineHit *hit);
    int effects; /* All three native callbacks installed. */
} MmlEngineCombat;

MML_ENGINE_API int __cdecl mml_engine_human_hit(MmlEngineHit *hit, int after);
MML_ENGINE_API int __cdecl mml_engine_effect(const MmlEngineEffect *effect);
MML_ENGINE_API int __cdecl mml_engine_actor(void *actor, int human_created);

#ifdef __cplusplus
}
#endif
#endif
