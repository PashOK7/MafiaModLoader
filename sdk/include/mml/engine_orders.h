#ifndef MML_ENGINE_ORDERS_H
#define MML_ENGINE_ORDERS_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Native mission thread only. A drive view is borrowed for one operation.
 * Its vector can move as soon as the engine runs again. The host compares
 * driver identity on every update and never retains these field addresses. */
typedef struct MmlEngineDrive {
    void *driver;
    unsigned *flags, *timer;
    unsigned *cursor, *resume, *state;
    unsigned char *roadSpeeds;
    void *nodes;
    unsigned count, stride, speed;
} MmlEngineDrive;

typedef struct MmlEngineOrders {
    unsigned size;
    void *(__cdecl *program)(void *entity);
    unsigned (__cdecl *flags)(void *entity);
    unsigned (__cdecl *aiState)(void *entity);
    int (__cdecl *ended)(void *entity);
    int (__cdecl *force)(void *entity);
    int (__cdecl *drive)(void *car, MmlEngineDrive *view);
} MmlEngineOrders;

MML_ENGINE_API int __cdecl mml_engine_bind_orders(const MmlEngineOrders *bindings);
#ifdef __cplusplus
}
#endif
#endif
