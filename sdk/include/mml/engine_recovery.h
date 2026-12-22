#ifndef MML_ENGINE_RECOVERY_H
#define MML_ENGINE_RECOVERY_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Optional extension for a physical pose handed back to the native
 * animation machine. Offsets describe live engine objects, not saves.
 * A person and a traffic element have unrelated storage. Native vector
 * fields are three floats, matrices are 16 floats in LS3D row order. */
typedef struct MmlEngineRecovery {
    unsigned size;
    unsigned pos, dir, playing, steps, step, state, machine;
    unsigned track, previous, offset, lift;
    unsigned walker_machine, walker_pos, walker_dir, origin, travel;
    unsigned wait, hit_car, hit_wait, active, requested, next, once, next_once, delay, in_grid;
    unsigned collision, cell, center;
    void (__cdecl *rebase)(void *machine, float *matrix);
    void (__cdecl *update_grid)(void *collision, int insert);
    void (__cdecl *start)(void *element);
    int (__cdecl *contact)(void *vehicle, const float *velocity, void *model);
} MmlEngineRecovery;

MML_ENGINE_API int __cdecl mml_engine_bind_recovery(const MmlEngineRecovery *bindings);

/* Tokens are private to the engine thread and expire on the matching
 * end call. Pass through unchanged if the begin call returns NULL. */
enum { MML_WALKER_TICK = 1, MML_WALKER_SWEEP = 2, MML_WALKER_CONTACT = 3 };
MML_ENGINE_API void *__cdecl mml_engine_walker_begin(unsigned op, void *element_or_model);
MML_ENGINE_API void __cdecl mml_engine_walker_end(void *token);
/* The test starts at the clip origin in the native game. Return zero
 * to skip an empty residual sweep. Use caller-owned copies of both vectors. */
MML_ENGINE_API int __cdecl mml_engine_walker_step(float *start, float *delta);

#ifdef __cplusplus
}
#endif
#endif
