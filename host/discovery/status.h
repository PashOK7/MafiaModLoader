// Written once during host startup and read by sdk.capabilities. A source
// engine can supply callbacks without any instruction discovery.
#pragma once
#include "json.hpp"

namespace discovery {
inline nlohmann::json status;
} // namespace discovery
