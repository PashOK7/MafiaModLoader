#ifndef MML_ENGINE_PEDESTRIANS_H
#define MML_ENGINE_PEDESTRIANS_H
#include "engine_combat.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Walkers are traffic elements. A generator owns an array of slots. The
 * active roster also holds independent walkers (e.g. a parked driver).
 * The engine can reuse an inactive slot for a different model. */
typedef struct MmlEnginePedestrians {
    unsigned size;
    unsigned array, count, stride, active, pos, model, energy, animation, collision_frame, actor_pos;
    unsigned (__cdecl *roster)(void *const **elements);
    void (__cdecl *hit)(MmlEngineHit *hit);
} MmlEnginePedestrians;

MML_ENGINE_API int __cdecl mml_engine_bind_pedestrians(const MmlEnginePedestrians *bindings);
MML_ENGINE_API int __cdecl mml_engine_ped_hit(MmlEngineHit *hit, int after);
#ifdef __cplusplus
}
#endif
#endif
