/* Synchronous render adapter. Borrowed devices, game thread only, no COM
 * ownership crosses this boundary. Notify a reset outside the device lock. */
#ifndef MML_ENGINE_RENDER_H
#define MML_ENGINE_RENDER_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif
#define MML_DEVICE_ATTACH 1u
#define MML_DEVICE_DETACH 2u
#define MML_DEVICE_SHOW 3u
#define MML_DEVICE_RESETTING 4u
#define MML_DEVICE_RESTORED 5u
#define MML_RENDER_BEGIN 1u
#define MML_RENDER_WORLD 2u
#define MML_RENDER_END 3u
#ifdef _WIN64
/* Before creating a windowed device with implicit dimensions, match the
 * client area to the native engine's viewport. Unknown hosts are ignored. */
MML_ENGINE_API int __cdecl mml_engine_window(void *window, unsigned *width, unsigned *height);
#endif
/* Submit the native frame once unless a display provider has presented it.
 * The callback and context are borrowed for this call. The legacy SHOW
 * notification remains for runtimes that own presentation themselves. */
typedef long (__cdecl *MmlEnginePresentFn)(void *context);
MML_ENGINE_API long __cdecl mml_engine_present(void *device8, MmlEnginePresentFn submit, void *context);
MML_ENGINE_API int __cdecl mml_engine_device(unsigned operation, void *device8, void *device9, int succeeded);
MML_ENGINE_API int __cdecl mml_engine_render(unsigned stage, void *scene, void *device8, int world);
#ifdef __cplusplus
}
#endif
#endif
