/* Optional native save manager binding. The game owns every .sav and
 * numbered file. MML keeps its records beside them, using the retail format. */
#ifndef MML_ENGINE_SAVES_H
#define MML_ENGINE_SAVES_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct MmlEngineProgress {
    char name[52];                 /* native profile header, bounded ANSI */
    unsigned raceCars, stealCars, freeCars, freeLevel;
    unsigned garage[25];           /* database index in low word, zero for an empty slot */
} MmlEngineProgress;

typedef struct MmlEngineSaves {
    unsigned size;
    int (__cdecl *profile)(void);
    int (__cdecl *slot)(void);
    void (__cdecl *select_slot)(int slot);
    void (__cdecl *write_full)(void); /* normal engine save, including its notifications */
    /* Return -1 without a game, 0 when idle, positive while leaving/loading.
     * With request set, request a load only if idle and return the old state. */
    int (__cdecl *load_state)(int request);
    void (__cdecl *resume_saving)(void);
    /* Optional with the original size ending immediately before this field. */
    int (__cdecl *progress)(MmlEngineProgress *out);
} MmlEngineSaves;

enum {
    MML_SAVE_WRITING = 1, MML_SAVE_WRITTEN, MML_SAVE_READING, MML_SAVE_READ,
    MML_SAVE_STARTING, MML_SAVE_STARTED, MML_SAVE_DELETED
};

/* Bind before start. Notify on the game thread, in matching before/after
 * pairs, including loads into an already open mission. alternate is NULL
 * for normal slots, or a filename (no directory) for a native quick save. */
MML_ENGINE_API int __cdecl mml_engine_bind_saves(const MmlEngineSaves *saves);
MML_ENGINE_API int __cdecl mml_engine_save_event(int operation, int profile, int slot, const char *alternate);

#ifdef __cplusplus
}
#endif
#endif
