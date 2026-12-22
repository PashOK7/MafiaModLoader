#pragma once
#include "mml/engine_recovery.h"
#include "mml/game/mathx.h"

struct MmlHumanHit;
namespace host {
bool EngineRecoveryBind(const MmlEngineRecovery *p);
bool EngineRecoveryReady();
namespace engine {
extern MmlEngineRecovery recovery;
template<class T> T &rigField(void *at, unsigned off) {
    return *reinterpret_cast<T *>(static_cast<unsigned char *>(at) + off);
}
void *poseOwnerModel(void *h);
void rememberPose(void *h, void *model);
void setJoint(void *frame, const V3 *pos, const Q *rot);
const float *jointLocal(void *frame);
void setPoseRoot(void *human, bool walker, void *model, const V3 &position, const V3 &direction);
bool haveMachine(void *human, bool walker);
void beginRecovery(void *human, bool walker, int clip, const V3 &root);
void rebaseRecovery(void *human, bool walker, float *matrix, const M3 &delta, const V3 &offset);
void tickRecovery(void *human, bool walker, void *model, bool back, int clip);
bool linkedTo(void *model, void *car);
bool apply(void *person, const MmlHumanHit *hit);
}
}
