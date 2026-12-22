#ifndef MML_ENGINE_BULLETS_H
#define MML_ENGINE_BULLETS_H
#include "engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Native projectile records. The engine adapter verifies the layout of its
 * own S_shoot at build or profile review time. An impact can change the
 * endpoint and clear an existing static collision, never grow a shot. */
typedef struct MmlEngineBullet {
    float origin[3], way[3], range, current[3], damage;
    void *shooter, *frame, *primitive;
    float point[3], normal[3];
    unsigned char hit;
    int sound;
    unsigned char material;
} MmlEngineBullet;
typedef struct MmlEngineBulletEnd {
    float point[3], distance_squared; /* negative if native travel continues */
} MmlEngineBulletEnd;
typedef struct MmlEngineBullets {
    unsigned size;
    unsigned human_proxies, human_count, pedestrian_proxy, flags, owner;
    void *(__cdecl *shot)(void *game, unsigned index, unsigned *count);
    void *(__cdecl *cast)(void *grid, const float *from, const float *delta, float *point,
                          float *normal, unsigned flags);
    int (__cdecl *part)(void *human, const float *from, const float *delta, float length_squared);
} MmlEngineBullets;
MML_ENGINE_API int __cdecl mml_engine_bind_bullets(const MmlEngineBullets *api);
MML_ENGINE_API void *__cdecl mml_engine_bullet_ray(void *game, unsigned index, const float *from,
    const float *delta, float *point, float *normal, MmlEngineBulletEnd *end);
MML_ENGINE_API int __cdecl mml_engine_bullet_shape(void *human);

/* Human moving volumes. Offsets are byte offsets in the current engine.
 * Mode -2 refreshes positions, -1 removes all. Modes 0, 1 and 2 are the
 * engine's standard all, upper and lower registration paths. */
typedef struct MmlEngineBodyCollision {
    unsigned size, proxies, count, enabled, flags, cell;
    void (__cdecl *apply)(void *actor, int mode);
} MmlEngineBodyCollision;
MML_ENGINE_API int __cdecl mml_engine_bind_body_collision(const MmlEngineBodyCollision *api);
/* Return nonzero to skip native reinsertion while a mod controls the corpse. */
MML_ENGINE_API int __cdecl mml_engine_body_update(void *human);

#ifdef __cplusplus
}
#endif
#endif
