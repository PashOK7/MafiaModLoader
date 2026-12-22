#pragma once
#include "mml/engine_bullets.h"

namespace host {
bool EngineBodyCollisionBind(const MmlEngineBodyCollision *api);
bool EngineBodyCollisionReady();
bool EngineBulletsBind(const MmlEngineBullets *api);
bool EngineBulletsReady();
}
