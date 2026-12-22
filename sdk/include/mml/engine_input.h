/* Optional input provider. Samples are borrowed on the game thread only.
 * Keys are DIK codes with bit 7 set for down. Actions follow C_controls order.
 * Slot metadata is queried only by input.actions. */
#ifndef MML_ENGINE_INPUT_H
#define MML_ENGINE_INPUT_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif
#define MML_ENGINE_INPUT_KEYS 1u
#define MML_ENGINE_INPUT_ACTIONS 2u
#define MML_ENGINE_INPUT_MOUSE 4u
typedef struct MmlEngineInput {
    unsigned size;
    int (__cdecl *keys)(unsigned char *state256);
    int (__cdecl *actions)(float **held, float **pressed);
    int (__cdecl *binding)(int slot, unsigned short *device, unsigned short *code);
    /* Optional. Set a bit only when the corresponding sampling callback
     * is installed before the game consumes this input. */
    unsigned filters;
    float (__cdecl *sensitivity_x)(void);
} MmlEngineInput;
MML_ENGINE_API int __cdecl mml_engine_keys(unsigned char *state256);
/* After a native device read, before the game consumes relative XYZ deltas
 * (three signed 32-bit integers) and four button bytes. */
MML_ENGINE_API int __cdecl mml_engine_mouse(void *state16);
MML_ENGINE_API int __cdecl mml_engine_actions(void);
MML_ENGINE_API int __cdecl mml_engine_bind_input(const MmlEngineInput *input);
#ifdef __cplusplus
}
#endif
#endif
