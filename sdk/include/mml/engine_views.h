#ifndef MML_ENGINE_VIEWS_H
#define MML_ENGINE_VIEWS_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Optional tail on MmlEngineViews. lens sets an orthographic projection.
 * The shadow continuation selects full LODs, preserves the five fitted
 * camera planes through portal traversal and omits audio and lens flares.
 * props are the 19 cached DWORDs saved by IGraph::ResetRenderProps.
 * viewport is the six-DWORD viewport cache, not the scene's rectangle. */
typedef struct MmlEngineShadow {
    unsigned size, near_sector, child, planes;
    void *viewport;
    void *props[19];
    void (__cdecl *lens)(void *camera, float half_x, float half_y, float near_z, float far_z);
    int (__stdcall *render)(void *driver, void *scene);
} MmlEngineShadow;

/* Optional, bound before start. A view uses the current scene and device.
 * driver points at the driver singleton, current and view_proj at the two
 * pointers selected by the native renderer. The auxiliary continuation
 * must omit sound processing and lens flare collection, keep the world's
 * post-scene callback and return synchronously on the rendering thread.
 * Counters measure the actual audio boundary in normal/auxiliary draws. */
typedef struct MmlEngineViews {
    unsigned size;
    unsigned callback, mask, viewport, listener, lens_count;
    void *const *driver;
    void *const *current;
    void *const *view_proj;
    const unsigned *audio_main, *audio_skipped;
    int (__stdcall *render)(void *driver, void *scene);
    const MmlEngineShadow *shadow;
} MmlEngineViews;

MML_ENGINE_API int __cdecl mml_engine_bind_views(const MmlEngineViews *layout);
MML_ENGINE_API int __cdecl mml_engine_view_active(void);
MML_ENGINE_API int __cdecl mml_engine_shadow_active(void);

#ifdef __cplusplus
}
#endif
#endif
