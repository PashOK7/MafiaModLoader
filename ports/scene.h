#pragma once
#include "host.h"
#include "mml/engine_world.h"
#include "mml/game/mathx.h"
#include "json.hpp"

namespace host::engine {
using Json = nlohmann::json;
extern MmlEngineWorld world;

template<typename F> bool attempt(const F &f) {
    __try { f(); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool ready();
bool valid(MmlMod *m);
bool known(void *actor, bool person);
bool actorState(void *actor, MmlActorState *out);
bool refreshFrame(void *frame, bool changedParent);
bool parentOf(void *frame, void **out);
bool localPoint(void *frame, const MmlVec3 *point, MmlVec3 *out);
bool collectActors(int kind, bool nearby, std::vector<void *> &actors);
bool isPerson(int type);
void *player();
int matrix(void *frame, float *out);
bool finite(const MmlVec3 &p);
V3 vector3(const float *p);
MmlVec3 xyz(const V3 &v);
std::string hex(void *p);
void *resolve(const Json &args);
bool point(const Json &v, MmlVec3 &p);

void installInventory(MmlHost &api);
void installCombat(MmlHost &api);
bool combatReady();
bool effectsReady();
int nativeEffect(const MmlEngineEffect &effect);
int nativeHit(MmlEngineHit &hit, bool after, bool pedestrian = false);
void actorLife(void *actor, bool created);
void forgetActor(void *actor);
void forgetState(void *actor);
bool inventoryReady();
int items(void *h, MmlItem *out, int max, bool fromRoster = false);
bool inventoryMethod(const std::string &method);
bool inventoryMethod(const std::string &method, const Json &args, Json &out, std::string &error);
bool placeFrame(void *frame, const V3 *pos, const Q *rot, const V3 *scale);
void installFrames(MmlHost &api);
void clearPoses();
void beforePoses();
void flushPoses();
bool poseMethod(const std::string &method, const Json &args, Json &out, const char *&err);
} // namespace host::engine
