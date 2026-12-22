#ifndef MML_ENGINE_USE_H
#define MML_ENGINE_USE_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Action records stay owned by the host. A record is registered only during
 * its mission. The game places the same address in the selected S_GameItem.
 * Send null when another action won or the player cancelled the menu. */
typedef struct MmlEngineUse {
    unsigned size, record_size;
    void *(__cdecl *registry)(void);
    void (__cdecl *add)(void *, void *);
    void (__cdecl *erase)(void *, void *);
} MmlEngineUse;
MML_ENGINE_API int __cdecl mml_engine_bind_use(const MmlEngineUse *bindings);
MML_ENGINE_API void __cdecl mml_engine_pick(void *record);

/* Private adapter contract. The item registry's record has the same
 * alignment as the native action record. Its flying and settled versions
 * are different allocations for the same item. Bracket the change to
 * preserve outstanding control and grab requests. */
typedef struct MmlEngineDrops {
    unsigned size, record_size;
    unsigned velocity, impact_group;
    void (__cdecl *settle)(void *actor);
    int (__cdecl *collect)(void *human, void *record);
} MmlEngineDrops;
enum {
    MML_ENGINE_DROP_FLIGHT = 1, MML_ENGINE_DROP_SETTLED, MML_ENGINE_DROP_RESTORED,
    MML_ENGINE_DROP_ERASE, MML_ENGINE_DROP_CLEAR, MML_ENGINE_DROP_BEGIN, MML_ENGINE_DROP_END
};
MML_ENGINE_API int __cdecl mml_engine_bind_drops(const MmlEngineDrops *bindings);
MML_ENGINE_API unsigned __cdecl mml_engine_drop(unsigned action, void *object, unsigned previous);

#ifdef __cplusplus
}
#endif
#endif
