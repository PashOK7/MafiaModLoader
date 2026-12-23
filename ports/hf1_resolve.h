// Private Hf1-family adapter. Only resolved sites reach the existing SDK.
#pragma once
#include "discovery/match.h"
#include "json.hpp"

namespace hf1 {
inline constexpr const char *vorbis[] = {
    "ov_clear", "ov_open_callbacks", "ov_info", "ov_read", "ov_time_seek", "ov_time_tell"
};
struct Plan {
    nlohmann::json profile;
    nlohmann::json identity;
    nlohmann::json report;
    std::map<std::pair<discovery::Role, discovery::Rva>, discovery::Rva> resumes;
    int trafficLocal = 0;
    bool nativeMusic = false;
};
Plan inspect(const discovery::Modules &images, const discovery::Read &read, bool detail = false);
const Plan *bindings();
std::string rejection();
} // namespace hf1
