#ifndef MML_ENGINE_TELEMETRY_H
#define MML_ENGINE_TELEMETRY_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Wrap each native tyre solve. Finish once if begin returned true, even
 * after a rejected step. A contact is reported after the game's callback.
 * All pointers are borrowed and all calls are synchronous on the game thread. */
MML_ENGINE_API int __cdecl mml_engine_move_begin(void *vehicle, float seconds);
MML_ENGINE_API int __cdecl mml_engine_move_end(void *vehicle, int solved);
MML_ENGINE_API int __cdecl mml_engine_contact(void *car, const void *impulse, const void *point,
                                              void *other, const void *primitive);

#ifdef __cplusplus
}
#endif
#endif
