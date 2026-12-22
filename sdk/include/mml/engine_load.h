/* Optional name lookup for stable embedded scene and script readers. The scene
 * hierarchy must stay stable until load_end. Pass the original lookup
 * so the host can delegate or compare exactly the same request. */
#ifndef MML_ENGINE_LOAD_H
#define MML_ENGINE_LOAD_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef void *(__stdcall *MmlLoadFind)(void *, const char *, unsigned);
MML_ENGINE_API void *__cdecl mml_engine_load_begin(void *scene, unsigned flags);
MML_ENGINE_API void *__cdecl mml_engine_load_find(void *batch, void *scene, const char *name, unsigned flags,
                                                 MmlLoadFind nativeFind);
MML_ENGINE_API void __cdecl mml_engine_load_end(void *batch);
#ifdef __cplusplus
}
#endif
#endif
