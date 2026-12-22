#ifndef MML_ENGINE_SCRIPTS_H
#define MML_ENGINE_SCRIPTS_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Mission programs use the game's allocator, instruction decoder and
 * interpreter. Native array pointers and operands have the host width.
 * Counts, opcode numbers, floats and instruction indices stay 32-bit. */
typedef struct MmlEngineCommand {
    int opcode;
    void *operand;
} MmlEngineCommand;

typedef struct MmlEngineScripts {
    unsigned size;
    unsigned pc, previous, saved, actor, priority;
    unsigned floats, float_count, frames, frame_count, actors, actor_count;
    void *(__cdecl *allocate)(unsigned bytes);
    void *(__cdecl *create)(void);
    void (__cdecl *done)(void *program);
    void (__cdecl *destroy)(void *program);
    unsigned (__cdecl *commands)(void *program, const MmlEngineCommand **first);
    /* 'source' is private writable storage. Return zero on success,
     * otherwise identify the first rejected command (offset, length). */
    int (__cdecl *compile)(void *program, char *source, int *offset, int *length);
    int (__cdecl *decode)(void *program, char *line, int *length);
    void (__cdecl *process)(void *program, unsigned milliseconds);
    void (__cdecl *forget)(void *program, void *actor);
    int debug_text;
} MmlEngineScripts;

MML_ENGINE_API int __cdecl mml_engine_bind_scripts(const MmlEngineScripts *bindings);
#define MML_ENGINE_DEBUG_TEXT 0x4D4C
MML_ENGINE_API int __cdecl mml_engine_debug_name(const char *line, int *length);
MML_ENGINE_API int __cdecl mml_engine_debug_params(const char *args, void **operand);
MML_ENGINE_API void __cdecl mml_engine_debug_execute(void *program);

#ifdef __cplusplus
}
#endif
#endif
