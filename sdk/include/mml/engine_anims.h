#ifndef MML_ENGINE_ANIMS_H
#define MML_ENGINE_ANIMS_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Optional, on the game thread. The engine retains the clip table and
 * its names. change() copies the replacement, or restores it on NULL.
 * 'walker' receives a validated traffic element, never a C_human. */
typedef struct MmlEngineAnims {
    unsigned size;
    unsigned count;
    const char *(__cdecl *clip)(unsigned index, unsigned *id);
    int (__cdecl *play)(void *human, const char *file, int simple);
    void (__cdecl *stop)(void *human);
    void (__cdecl *change)(void *human, const char *own, const char *file);
    int (__cdecl *requested)(void *human);
    void (__cdecl *walker)(void *element, int *playing, int *requested, int *state);
} MmlEngineAnims;

MML_ENGINE_API int __cdecl mml_engine_bind_anims(const MmlEngineAnims *bindings);
#ifdef __cplusplus
}
#endif
#endif
