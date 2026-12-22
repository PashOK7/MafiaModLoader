#pragma once
#include "load_lookup.h"
namespace host {
inline void LoadReport(const char *phase, unsigned calls, unsigned indexed, unsigned nodes, unsigned absent,
                       unsigned checked, unsigned mismatches, double lookupMs, double totalMs) {
    Log(mismatches ? MML_LOG_ERROR : MML_LOG_INFO, "host",
        "load index %s: %u calls, %u indexed, %u nodes, %u absent, %u checked, %u mismatches, %.3f ms lookup / %.3f ms reader",
        phase, calls, indexed, nodes, absent, checked, mismatches, lookupMs, totalMs);
}
} // namespace host
