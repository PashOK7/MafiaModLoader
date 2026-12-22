#pragma once
#include "mml/engine_transport.h"

namespace host {
bool EngineTransportBind(const MmlEngineTransport *api);
bool EngineTransportReady();
}
