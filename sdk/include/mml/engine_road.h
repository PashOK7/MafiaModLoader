#ifndef MML_ENGINE_ROAD_H
#define MML_ENGINE_ROAD_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Private engine adapter. The seat array belongs to C_car. Reacquire on
 * each operation, including after callbacks. Never expose a native slot. */
typedef struct MmlEngineRoad {
    unsigned size, stride, current, pending, last, seat, mass;
    unsigned (__cdecl *slots)(void *car, const void **first);
    int (__cdecl *wreck)(void *car);
    int (__cdecl *owner)(void *car, void *human, int seat, float mass);
    void (__cdecl *exit_car)(void *human);
} MmlEngineRoad;
MML_ENGINE_API int __cdecl mml_engine_bind_road(const MmlEngineRoad *api);

/* Enable only if the wheel and side queries see the mask. Read this on
 * the game thread for the current car, never cache it across queries. */
MML_ENGINE_API void __cdecl mml_engine_bind_support(void);
MML_ENGINE_API unsigned __cdecl mml_engine_car_support(void *car, unsigned checks);

typedef struct MmlEngineEntry {
    unsigned size;
    int (__cdecl *can)(void *human, void *car, int seat);
    void (__cdecl *use)(void *human, void *car, int seat, int alternate);
    int (__cdecl *pull)(void *human, void *car, int seat);
    void (__cdecl *cancel)(void *human, void *car);
    int (__cdecl *choice)(void *car, void *record);
} MmlEngineEntry;
enum {
    MML_ENGINE_CAR_CHOICE = 1, MML_ENGINE_CAR_RESOLVED, MML_ENGINE_CAR_SLIDE,
    MML_ENGINE_CAR_ENTER, MML_ENGINE_CAR_LEAVE
};
MML_ENGINE_API int __cdecl mml_engine_bind_entry(const MmlEngineEntry *api);
/* A nonzero result suppresses this choice, entry, slide or completion.
 * CHOICE passes a use record in place of the human. */
MML_ENGINE_API int __cdecl mml_engine_car(unsigned phase, void *human, void *car, int seat, int alternate);

#ifdef __cplusplus
}
#endif
#endif
