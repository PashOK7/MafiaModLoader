/* Optional world rendering callbacks. A source build binds only the
 * stages it implements, before mml_engine_start. Game thread only. */
#ifndef MML_ENGINE_SURFACE_H
#define MML_ENGINE_SURFACE_H
#include "engine_render.h"
#ifdef __cplusplus
extern "C" {
#endif

#define MML_SURFACE_UI          1u
#define MML_SURFACE_VERTEX_FOG  2u
#define MML_RENDER_UI_BEGIN     4u
#define MML_RENDER_UI_END       5u

/* Identifies the face group that owns the following draws. The layout
 * describes the engine's live render entry and single-mesh vertex cache.
 * All entries are byte offsets. Pointer fields are native-width. */
typedef struct MmlEngineGroups {
    unsigned size;
    unsigned entrySort, entryGroup, entrySector, entryTexture, entryEnv;
    unsigned visualData, visualLods, shadowOwner;
    unsigned lodFirst, lodDef, lodCache, lodCacheFirst, defRigid;
    /* Optional byte offset of GetVertexPos in the single mesh vtable. */
    unsigned vertexPos;
    /* Optional draw attribution and billboard fields, as a group. */
    unsigned materialTexture, textureName, billboardAxis, billboardMode;
} MmlEngineGroups;

#define MML_GROUP_OBJECT     1
#define MML_GROUP_LIT        2
#define MML_GROUP_BILLBOARD  3
#define MML_GROUP_SHADOW     4
#define MML_GROUP_OBSERVE    1
#define MML_GROUP_SKIP       2

MML_ENGINE_API int __cdecl mml_engine_bind_groups(const MmlEngineGroups *layout);
/* 0: draw normally. OBSERVE: draw and pair with group_end, even on an
 * early return. SKIP: no draw and no group_end. */
MML_ENGINE_API int __cdecl mml_engine_group_begin(int kind, void *visual, void *entry);
MML_ENGINE_API void __cdecl mml_engine_group_end(void);
MML_ENGINE_API void __cdecl mml_engine_skin_copy(void *visual, unsigned char *dest, unsigned stride, int lod);

MML_ENGINE_API int __cdecl mml_engine_bind_surface(unsigned flags);
/* Return 1 when the host filled the alpha lane and the native operation
 * should be skipped. Mode 0 writes the visible fraction, mode 1 its inverse. */
MML_ENGINE_API int __cdecl mml_engine_vertex_fog(unsigned char *alpha, unsigned stride,
                                                 unsigned count, int mode);

#ifdef __cplusplus
}
#endif
#endif
