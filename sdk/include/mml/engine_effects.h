#ifndef MML_ENGINE_EFFECTS_H
#define MML_ENGINE_EFFECTS_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Optional, borrowed for the lifetime of the engine. A weather value is the
 * engine's unsigned word (float bits for a continuous parameter). The setter
 * also updates the game's detail-scaled weather state when applicable.
 * Exhaust offsets start at C_Vehicle. Particle definitions are 0xa4 bytes.
 * The emitter callback returns the six velocity floats for an emitter.
 * The source adapter reports the two hook sites directly. Only the pinned
 * x64 adapter supplies the verified function and particle vtable slots. */
typedef struct MmlEngineEffects {
    unsigned size;
    unsigned (__cdecl *get)(void *scene, int param);
    void (__cdecl *set)(void *scene, void *game, int param, unsigned bits);
    void (__cdecl *reset)(void *scene);
    unsigned char *(__cdecl *records)(unsigned *count);
    const float *(__cdecl *emitter)(int index);
    const unsigned char *(__cdecl *pipes)(void *vehicle, unsigned *count);
    unsigned detail, type, limit, jet;
    float death_share;
    void *exhaust;
    void **pooled, **emitted;
} MmlEngineEffects;

MML_ENGINE_API int __cdecl mml_engine_exhaust(void *vehicle, unsigned ms);
/* kind 1 pooled, 2 emitted, 0 forget the previous association. */
MML_ENGINE_API void __cdecl mml_engine_particle(void *frame, unsigned kind);
#ifdef __cplusplus
}
#endif
#endif
