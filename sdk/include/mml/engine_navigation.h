#ifndef MML_ENGINE_NAVIGATION_H
#define MML_ENGINE_NAVIGATION_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Optional, on the mission thread. The engine owns the web for one
 * call. No node pointer or link pointer survives the query. */
#pragma pack(push, 1)
typedef struct MmlEngineWebLink {
    unsigned short node, flags;
    float cost;
} MmlEngineWebLink;
typedef struct MmlEngineWebNode {
    float pos[3];
    unsigned short kind, id;
    unsigned width, description;
    const MmlEngineWebLink *links;
    unsigned char capacity, count;
} MmlEngineWebNode;
#pragma pack(pop)
typedef struct MmlEngineNavigation {
    unsigned size;
    /* Native road index or -1. The host supplies a writable position. */
    int (__cdecl *road)(const float at[3], float out[3]);
    unsigned (__cdecl *web)(const MmlEngineWebNode **nodes);
} MmlEngineNavigation;

MML_ENGINE_API int __cdecl mml_engine_bind_navigation(const MmlEngineNavigation *bindings);
#ifdef __cplusplus
}
#endif
#endif
