/* Optional LS3D HUD bindings for the embedding engine. Keep the 2D
 * callback between the stock indicators and menu, on the owning thread. */
#ifndef MML_ENGINE_DRAW_H
#define MML_ENGINE_DRAW_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct MmlEngineDraw {
    unsigned size;
    int (__cdecl *surface)(void **graph, void **driver, float *width, float *sx, float *sy, float *left);
    unsigned (__cdecl *language)(void);
    float (__cdecl *width)(const char *text, float size, unsigned font);
    void (__cdecl *text)(const char *text, float x, float y, float height, unsigned argb,
                         unsigned alignment, unsigned font);
} MmlEngineDraw;

MML_ENGINE_API int __cdecl mml_engine_bind_draw(const MmlEngineDraw *draw);
MML_ENGINE_API int __cdecl mml_engine_draw(void);
#ifdef __cplusplus
}
#endif
#endif
