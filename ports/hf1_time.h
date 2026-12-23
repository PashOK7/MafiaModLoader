#pragma once
#include "hf1.h"

// Hf1 adapter for the sites that turn elapsed milliseconds into continuous
// quantities. The core game still owns its update order and collision solver.
namespace hf1::motion {
bool install(const MotionSites &s);
bool installShots(const ShotSites &s);
// The SDK can recast one native projectile ray with additional exclusions.
using BulletRay = void *(*)(void *, const float *, const float *, float *, float *, unsigned);
using BulletPart = int (*)(void *, const float *, const float *, float);
void *castBullet(BulletRay native, void *grid, const float *from, const float *delta,
                 float *point, float *normal, unsigned flags);
int testBullet(BulletPart native, void *skeleton, const float *from, const float *delta, float length2);
void resetShots();
bool installRoad(const RoadSites &s, bool diagnostics, bool smooth);
void resetRoad();
bool installDrive(const DriveSites &s);
void resetDrive();
bool installFollowing(const FollowingSites &s);
void resetFollowing();
void finishFollowing(void (*log)(const char *));
bool vehicleStep(void *vehicle, float seconds, int (*overrideStep)(void *, float));
bool splice(void *site, unsigned bytes, void (*detour)(), void *&original, void *&resume);
bool splice(MotionBlock block, void (*detour)(), void *&original, void *&resume);
using Solver = bool (*)(void *, float, float, float, float, float, float);
bool integrate(void *v, float dt, float drag, float front, float rear, float f, float r, Solver next);
void finishTrials(void (*log)(const char *));
void tick(void *mission, int ms, void (*next)(void *, int));
void scripts(int ms, double seconds, void (*next)(int));
void weather(const WeatherSites &, void *scene, bool hold, void (*next)(void *));
void resetWeather();
void move(void *actor, unsigned ms, void (*next)(void *, unsigned));
} // namespace hf1::motion
