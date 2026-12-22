/* Optional menu adapter for a native engine. All addresses are borrowed
 * on the game thread. A command may replace the entire stack. */
#ifndef MML_ENGINE_MENUS_H
#define MML_ENGINE_MENUS_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct MmlEngineMenuWindow {
    const char *name;
    void *parent, *active;
    void *vtable, *command;
    unsigned count, closing, track;
    float scale_x, scale_y;
} MmlEngineMenuWindow;

typedef struct MmlEngineMenuControl {
    void *object, *parent;
    unsigned id, flags, tag, text_id;
    const char *text; /* game code page */
    float x, y, width, height, rel_x, rel_y;
} MmlEngineMenuControl;

/* GM_Menu engines only. All objects, vector entries and controls are created
 * by the native game and destroyed by its normal menu lifetime. A page is
 * built synchronously, with the same records as a version 1 menu definition.
 * create, destroy and exchange are nonvirtual void GM_Menu::methods(void).
 * The host observes those three entry points on the engine thread. */
typedef struct MmlEngineMenuRecord {
    unsigned id, type;
    float x, y, width, height;
    unsigned text_id, flags;
} MmlEngineMenuRecord;
typedef struct MmlEngineMenuPages {
    unsigned size;
    void *create, *destroy, *exchange;
    void *(__cdecl *allocate)(void);
    int (__cdecl *known)(unsigned type);
    int (__cdecl *populate)(void *menu, const MmlEngineMenuRecord *items, unsigned count);
    void (__cdecl *open)(void *menu);
    void (__cdecl *close)(void *menu);
    void (__cdecl *insert)(void *menu, unsigned after, unsigned id, unsigned grow);
    /* Four GM_Component *(GM_Menu::*)(unsigned) search methods in
     * Up, Down, Shift+Tab and Tab order. */
    void *focus[4];
    const char *(__cdecl *lookup)(unsigned id);
} MmlEngineMenuPages;

enum { MML_MENU_FLOAT = 1, MML_MENU_BOOL, MML_MENU_INT };
typedef struct MmlEngineMenus {
    unsigned size;
    void *(__cdecl *current)(void);
    int (__cdecl *describe)(void *menu, MmlEngineMenuWindow *out);
    int (__cdecl *control)(void *menu, unsigned index, MmlEngineMenuControl *out);
    void (__cdecl *click)(void *menu, unsigned command);
    float (__cdecl *value)(void *control, unsigned type, const float *set);
    /* index starts at zero in the engine's own order. A null save name
     * asks the host to take its localized label from the load menu. */
    int (__cdecl *entry)(int saves, unsigned index, unsigned *number, const char **name);
    unsigned (__cdecl *freeride_level)(void);
    unsigned (__cdecl *profile)(void);
    unsigned window_size, control_size;
    /* Optional. The logical mouse in client pixels, before menu hit testing. */
    int (__cdecl *cursor)(int *x, int *y, float *scale_x, float *scale_y);
    /* Optional. The host copies this binding during registration. */
    const MmlEngineMenuPages *pages;
} MmlEngineMenus;

MML_ENGINE_API int __cdecl mml_engine_bind_menus(const MmlEngineMenus *menus);
#ifdef __cplusplus
}
#endif
#endif
