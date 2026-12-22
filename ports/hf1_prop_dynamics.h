// Hf1-specific engine calls. The provider, client lifetime, frame ownership
// and atomic casing batches remain in the common prop service.
#pragma once
#include "mml/mml.h"
#include "mml/game/mathx.h"

namespace host::dynamics {
struct Sites {
    void *step, *update, *done, *impulse, *add, *cartridge, *walk, *sphere;
    void (*erase)(void *, void *);
    void (*insert)(void *, void *);
    void (*invalidate)(void *, void *, int);
    void (*setState)(void *, int);
    bool (*inverse)(float *, const float *);
    bool (*sound)(void *, void *, int);
    void *table;
    void **brassVoices;
    const float *distanceLimit;
    float *distance;
    void *classes[3];
    void *ejections[2];
    void *magazine;
    void *spheres[3];
};

void bind(const Sites &);
bool ready();
bool install(unsigned flags);
void stepFrame();
void forget(void *actor);
void clear(bool restore);
void reset();
void *actorFor(void *frame);
int soundGroup(void *actor);
bool refresh(void *actor);
bool motion(void *actor, const MmlVec3 &, const MmlVec3 &);
bool impact(bool cartridge, int group, const V3 &, const V3 &);
int suppressShadows(void *frame);
void restoreShadows(void *frame);

// These bridges keep policy, owner validity and fault handling in props.cpp.
int dispatch(MmlPropPhysicsRequest);
unsigned flags();
bool managed(void *frame);
bool controlled(void *frame);
bool eject(int variant, const V3 &point, const V3 &velocity, void *nativeFrame);
} // namespace host::dynamics
