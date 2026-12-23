// Keep live and offline evidence comparable. Include concrete RVAs only
// in a complete offline report when explicitly requested.
#pragma once
#include "retail.h"
#include "report.h"

namespace discovery::retail {
inline nlohmann::json describe(const Modules &modules, const Plan &plan, bool detail = false) {
    using Json = nlohmann::json;
    Json report = {{"machine", "x86"}};
    for (size_t j = 0; j < Roles; ++j) {
        const auto &p = modules[j];
        report["modules"][names[j]] = p.file;
        report["images"][p.file] = p.fingerprint;
    }
    report["compatible"] = plan.complete();
    report["lookup_us"] = plan.micros;
    report["save_dir"] = plan.saves;
    report["layouts"] = {{"game", plan.game.name()}, {"scene", plan.scene.name()}};
    report["resolved"] = plan.game.sites.resolved.size() + plan.scene.sites.resolved.size();
    report["links"] = plan.game.sites.links + plan.scene.sites.links;
    report["rejected"] = Json::object();
    Locations locations(report, detail);
    size_t checks = 0;
    for (const auto *part : {&plan.game, &plan.scene}) {
        const std::string prefix = part == &plan.game ? "game." : "scene.";
        for (const auto &[name, result] : part->sites.resolved) {
            checks += result.witnesses;
            if (plan.complete()) locations.add(prefix + name, result);
        }
        for (const auto &[name, why] : part->sites.rejected) report["rejected"][prefix + name] = why;
    }
    if (plan.complete()) locations.publish();
    report["evidence"] = checks;
    return report;
}
} // namespace discovery::retail
