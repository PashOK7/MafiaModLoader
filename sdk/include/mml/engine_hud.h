/* Game-thread bindings for the game's own indicators. No drawing or
 * storage is transferred to a mod. The engine may retain interned text. */
#ifndef MML_ENGINE_HUD_H
#define MML_ENGINE_HUD_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct MmlEngineHud {
    unsigned size;
    void *(__cdecl *graph)(void);
    void (__cdecl *dimensions)(void *texture, int *width, int *height);
    void (__cdecl *console)(const char *line, unsigned rgb);
    unsigned (__cdecl *help)(unsigned text);
    unsigned (__cdecl *flags)(void);
    void *(__cdecl *destination)(void);
    void (__cdecl *compass)(void *frame, int show);
    void (__cdecl *radar_add)(void *bounds, unsigned argb);
    void (__cdecl *radar_remove)(void *bounds);
} MmlEngineHud;
MML_ENGINE_API int __cdecl mml_engine_bind_hud(const MmlEngineHud *hud);
/* Before DrawAll. A true return skips just the stock indicators. */
MML_ENGINE_API int __cdecl mml_engine_hide_hud(void);
/* Before GetText and GetTextOrNULL. NULL leaves the lookup to the game. */
MML_ENGINE_API const char *__cdecl mml_engine_text(unsigned id);
#ifdef __cplusplus
}
#endif
#endif
