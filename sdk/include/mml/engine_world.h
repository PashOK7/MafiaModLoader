/* Optional scene bindings supplied once by the embedding engine, before
 * mml_engine_start. Engine calls only. Mods consume MmlHost as usual.
 * VC6 and Win64 share the same declarations, with native pointer width. */
#ifndef MML_ENGINE_WORLD_H
#define MML_ENGINE_WORLD_H
#include "engine.h"
#include "engine_camera.h"
#include "engine_geometry.h"
#include "engine_combat.h"
#include "engine_cars.h"
#include "engine_effects.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MmlEngineMotion {
    int state, clip;
    unsigned time_ms, length_ms;
    float fall, velocity[3], previous[3], ramp;
} MmlEngineMotion;

enum {
    MML_ENGINE_MISSION_ACTORS = 1,
    MML_ENGINE_TEMPORARY_ACTORS = 2,
    MML_ENGINE_TRAFFIC = 3
};

/* A borrowed view of the engine's transform for one operation. 'access'
 * must check that this is a live frame before returning writable fields.
 * The native EnumFrames context is pointer-sized on both architectures. */
typedef struct MmlEngineFrame {
    float *local, *rotation, *scale;
    unsigned *flags;
    unsigned type;
} MmlEngineFrame;
typedef int (__stdcall *MmlEngineVisit)(void *frame, void *context);
typedef struct MmlEngineFrames {
    unsigned size;
    int (__cdecl *access)(void *frame, MmlEngineFrame *data);
    void *(__cdecl *find)(void *frame, const char *name);
    void (__cdecl *children)(void *frame, MmlEngineVisit visit, void *context);
    void (__cdecl *update)(void *frame);
    void (__cdecl *set_on)(void *frame, int on);
    void (__cdecl *quat)(float out[4], const float matrix[16]);
    /* Optional. Borrow the local hierarchy box after lazy evaluation.
     * Six floats, minimum followed by maximum. */
    const float *(__cdecl *local_box)(void *frame);
} MmlEngineFrames;

/* The item definitions are fixed-size records from the same file on both
 * platforms. Slot storage, item insertion and removal belong to the game.
 * The two ammo fields are borrowed only for this one inventory operation. */
typedef struct MmlEngineSlot {
    unsigned id;
    int *loaded, *reserve;
} MmlEngineSlot;
typedef struct MmlEngineInventory {
    unsigned size;
    unsigned (__cdecl *table)(const void **records); /* tables/predmety.def, stride 0xbc */
    int (__cdecl *slot)(void *human, int index, MmlEngineSlot *out);
    int (__cdecl *edit)(void *human, int item, int loaded, int reserve, int give);
    /* Optional extension. The engine can free and reload its table. Reserve
     * an array on the same heap, then publish the populated array and count
     * on the game thread. The engine owns the array after publication. */
    void *(__cdecl *allocate)(unsigned bytes);
    void (__cdecl *publish)(void *records, unsigned count);
} MmlEngineInventory;

/* read returns one of the values below. The caller can classify a frame
 * with a null output. Sector pointers are borrowed for this call stack.
 * A multi-glow lens flare is LS3D's directional sky object. */
enum { MML_ENGINE_LIGHT = 1, MML_ENGINE_SKY_FLARE = 2 };
typedef struct MmlEngineLight {
    unsigned type;
    float power, color[3], range[2], cone[2];
    void *const *sectors;
    unsigned sector_count;
} MmlEngineLight;
typedef struct MmlEngineLights {
    unsigned size;
    void (__cdecl *visit)(void *scene, MmlEngineVisit callback, void *context, int include_flares);
    int (__cdecl *read)(void *frame, MmlEngineLight *out);
    void (__cdecl *set)(void *frame, const float *color, const float *power, const float *range, int on);
} MmlEngineLights;

/* The grids and exclusion list belong to gifCollision. Preserve the full
 * callback pointer when borrowing its exclusion list for a native query.
 * Both grids are the original LS3D layouts for the binding's pointer width. */
typedef struct MmlEngineCollision {
    unsigned size;
    void *self;
    unsigned level, dynamic_grid, callback, owners, count;
    void *(__cdecl *line)(void *self, const float *from, const float *delta, float *at, float *normal,
                          unsigned moving, unsigned fixed_mask);
    void *(__cdecl *sphere)(void *self, const float *from, const float *delta, float radius, float *at,
                            float *normal, unsigned moving, unsigned fixed_mask);
    void (__cdecl *exclude)(void *self, void *objects, unsigned count, void *callback);
    const void *materials; /* address of the live table pointer */
    const unsigned *material_count;
} MmlEngineCollision;

/* Frames and animation sets returned here each carry one reference.
 * Use LS3D Release on both. The mission animation list borrows a model. */
typedef struct MmlEngineResources {
    unsigned size;
    void *(__cdecl *create)(int type);
    int (__cdecl *model)(void *frame, const char *name);
    void *(__cdecl *animation)(const char *name);
    void (__cdecl *animate)(void *frame, int add);
    void (__cdecl *sector)(void *frame);
    /* Ambient and positional sounds use create(4). Music uses IShow. */
    void *(__cdecl *create_show)(void);
    float (__cdecl *music_volume)(void);
    void (__cdecl *pause_city)(void *game, int pause);
} MmlEngineResources;

/* Optional. The two matrix offsets each point to consecutive world and
 * inverse matrices. All offsets are relative to the C_Vehicle base.
 * Pass this base to mml_engine_vehicle at the native Engine entry. */
typedef struct MmlEngineControl {
    unsigned size;
    unsigned matrix, previous, still_timer, still_position, rest_timer;
    unsigned start_pose; /* pos, forward, up, right before this step */
    unsigned step_available;
    void (__cdecl *lock_player)(void *player, int lock);
    /* Optional paired MovementIntern/Do_Jump notifications. With local ==
     * NULL cancel the fall term and leave the airborne state. Otherwise
     * update the actor's local position after moving its model frame. */
    void (__cdecl *motion)(void *person, const float *local);
} MmlEngineControl;

/* Optional actor factory. A successful init takes the frame's reference.
 * Removal is queued by the game. Destruction is reported separately. */
typedef struct MmlEngineActors {
    unsigned size;
    unsigned (__cdecl *cars)(unsigned index, const char **prefix, const char **name);
    void (__cdecl *release)(void *frame);
    void (__cdecl *unlink)(void *frame);
    void (__cdecl *orient)(void *frame, void *actor, const char *name, const float direction[3]);
    void *(__cdecl *create)(int type);
    int (__cdecl *init)(void *actor, void *frame, int type, int calm);
    void (__cdecl *remove)(void *actor);
} MmlEngineActors;

/* Positions, frames and passenger state live on different objects. Keep
 * all offsets in the engine's binding. A collision grid is one native
 * vector per carriage, including the leading car at index zero. */
typedef struct MmlEngineRailway {
    unsigned size;
    unsigned count, frames, speed, target, phase, grids, stride;
    unsigned current, pending, carriage;
    int (__cdecl *nearest)(void *railway, const float *point);
    void (__cdecl *platform)(void *human, int enter);
    void *(__cdecl *ray)(void *collision, void *grid, const float *from, const float *delta,
                        float *point, float *normal, unsigned flags);
} MmlEngineRailway;

/* The game's own camera manager, distinct from a renderer's view override.
 * First four native pointers are link, camera, person, car, followed by
 * the mode. The shared mode table has 17 pointer-free 68-byte records. */
typedef struct MmlEngineGameCamera {
    unsigned size;
    const void *records;
    void *(__cdecl *manager)(void *game);
    void (__cdecl *set_mode)(void *manager, unsigned mode, unsigned char begin);
    void (__cdecl *set_car)(void *manager, void *car);
} MmlEngineGameCamera;

/* The engine owns the actor until the normal destruction notification.
 * The prop and its actor each retain a frame reference. A retiring actor
 * must restore the latest local pose and leave a removed prop detached. */
typedef struct MmlEnginePropBodies {
    unsigned size;
    void *(__cdecl *create)(void *frame, float mass, const float velocity[3]);
    void (__cdecl *save_pose)(void *actor, int detach);
    void (__cdecl *push)(void *actor, const float impulse[3], const float point[3]);
    void (__cdecl *no_shadow)(void *frame);
} MmlEnginePropBodies;

typedef struct MmlEngineWorld {
    unsigned size;
    void *(__cdecl *game)(void);
    void *(__cdecl *player)(void *game);
    /* A borrowed contiguous range of actor pointers. Valid for this call
     * stack. The engine can replace it between any two host calls. */
    unsigned (__cdecl *actors)(void *const **begin);
    int (__cdecl *type)(void *actor);
    void *(__cdecl *frame)(void *actor);
    const char *(__cdecl *name)(void *frame);  /* engine code page */
    const float *(__cdecl *matrix)(void *frame); /* lazy update, 16 floats */
    int (__cdecl *alive)(void *human);
    void *(__cdecl *vehicle)(void *human);
    float (__cdecl *health)(void *human, float *maximum);
    void (__cdecl *set_health)(void *human, float value, unsigned hud_percent);
    int (__cdecl *money)(void *game, int *shown);
    void (__cdecl *set_money)(void *game, int value);
    /* Optional. The engine can also pass the world flag to render directly. */
    void *(__cdecl *scene)(void);
    /* Actor group. The adapter returns local pose and native movement inputs.
     * The common host computes world transforms and the decaying velocity. */
    void (__cdecl *pose)(void *actor, float position[3], float facing[3]);
    void *(__cdecl *parent)(void *frame);
    void (__cdecl *motion)(void *human, int track, MmlEngineMotion *result);
    void (__cdecl *clear_fall)(void *human);
    /* Scene membership is distinct from the lifetime registry above.
     * The third range holds traffic entries, including inactive slots. */
    unsigned (__cdecl *objects)(unsigned group, void *const **begin);
    void *(__cdecl *traffic_car)(void *entry);
    void *(__cdecl *last_car)(void);
    const MmlEngineFrames *frames;
    const MmlEngineCamera *camera;
    const MmlEngineInventory *inventory;
    const MmlEngineCombat *combat;
    /* Optional. The name the engine opened for this model frame. Borrowed,
     * in the engine's code page. The host resolves the parent chain. */
    const char *(__cdecl *model_name)(void *frame);
    const MmlEngineLights *lights;
    const MmlEngineGeometry *geometry;
    const MmlEngineCollision *collision;
    const MmlEngineResources *resources;
    const MmlEngineCars *cars;
    const MmlEngineControl *control;
    const MmlEngineActors *factory;
    const MmlEngineRailway *railway;
    const MmlEngineGameCamera *game_camera;
    const MmlEngineEffects *effects;
    const MmlEnginePropBodies *prop_bodies;
} MmlEngineWorld;

/* Return nonzero to skip this movement (0) or jump (1) only. */
MML_ENGINE_API int __cdecl mml_engine_kinematic(void *person, int jump);
MML_ENGINE_API int __cdecl mml_engine_bind_world(const MmlEngineWorld *bindings);
#ifdef __cplusplus
}
#endif
#endif
