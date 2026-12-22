/* Optional scene camera bindings. The adapter owns this table for the
 * process lifetime. Its offsets are native-byte offsets into I3D_camera. */
#ifndef MML_ENGINE_CAMERA_H
#define MML_ENGINE_CAMERA_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct MmlEngineCamera {
    unsigned size;
    unsigned matrix, flags, serial, params, end, sector;
    void *(__cdecl *current)(void *scene);
    void (__cdecl *lens)(void *camera, float fov, float aspect, float near_z, float far_z);
    void (__cdecl *update)(void *camera);
    void (__cdecl *invalidate)(void);
} MmlEngineCamera;

/* Only the current camera's own sector query can be held. A null result
 * falls through to the native scene's lookup (including other cameras). */
MML_ENGINE_API void *__cdecl mml_engine_sector(const void *scene, const void *eye);

#ifdef __cplusplus
}
#endif
#endif
