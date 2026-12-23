// Compare every installation-relative binding without disclosing addresses
// over the live bridge. Feed sites in ascending order of fully qualified name.
#pragma once
#include "match.h"
#include "json.hpp"

namespace discovery {
class Locations {
    std::string rows;
    nlohmann::json &report;
    bool detail;
public:
    Locations(nlohmann::json &out, bool includeSites) : report(out), detail(includeSites) {}
    void add(const std::string &name, const Binding &site) {
        const auto *role = names[site.role];
        rows += name + "\t" + role + "\t" + std::to_string(site.address) + "\t" +
                std::to_string(site.witnesses) + "\n";
        if (detail) report["locations"][name] = {
            {"module", role}, {"rva", site.address}, {"witnesses", site.witnesses}};
    }
    void publish() const {
        require(!rows.empty(), "empty location report");
        report["bindings_sha256"] = hex(digest({reinterpret_cast<const uint8_t *>(rows.data()), rows.size()}));
    }
};
} // namespace discovery
