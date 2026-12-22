#ifndef MML_ENGINE_TRANSPORT_H
#define MML_ENGINE_TRANSPORT_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct MmlEngineTransport {
    unsigned size;
    unsigned driver_model, passenger_model, killed;
    unsigned rail_driver, model, wagon, saved_state;
    unsigned (__cdecl *roster)(void *rail, void *const **first);
} MmlEngineTransport;
MML_ENGINE_API int __cdecl mml_engine_bind_transport(const MmlEngineTransport *api);
/* Traffic uses the actual model, rail uses the S_rail_human record.
 * A non-null clone is observed before the new human takes ownership. */
enum { MML_ENGINE_TRAFFIC_HIT = 1, MML_ENGINE_RAIL_HIT = 2 };
MML_ENGINE_API void __cdecl mml_engine_occupant(unsigned kind, void *carrier, void *subject, void *clone);

/* On the stack of a native Hit. Non-bullet responses also hide the
 * surrounding scope while they run, so unrelated deaths cannot join it. */
typedef struct MmlEngineShot {
    struct MmlEngineShot *previous;
    unsigned id, kind;
    void *carrier, *occupant_model, *attacker;
    float origin[3], direction[3], damage;
    int human_hit;
} MmlEngineShot;
MML_ENGINE_API void __cdecl mml_engine_shot_begin(MmlEngineShot *shot, unsigned kind, void *carrier, int type,
    const void *direction, const void *origin, float damage, void *attacker);
MML_ENGINE_API void __cdecl mml_engine_shot_end(MmlEngineShot *shot);

#ifdef __cplusplus
}

struct MmlTransportScope {
    MmlEngineShot shot;
    MmlTransportScope(unsigned kind, void *carrier, int type, const void *direction, const void *origin,
                      float damage, void *attacker) {
        mml_engine_shot_begin(&shot, kind, carrier, type, direction, origin, damage, attacker);
    }
    ~MmlTransportScope() { mml_engine_shot_end(&shot); }
};
#endif
#endif
