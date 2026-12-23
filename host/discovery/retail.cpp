#include "retail.h"
#include <chrono>
#include <cstring>

namespace discovery::retail {
namespace {
#include "retail.inc"

Catalogue catalogue(Role role, int abi) {
    if (role == Game) {
        if (abi == 12) return {retailGame12Probes, retailGame12Edges};
        return {retailGame10Probes, retailGame10Edges};
    }
    if (abi == 12) return {retailScene12Probes, retailScene12Edges};
    return {retailScene10Probes, retailScene10Edges};
}

bool table(const Image &image, Rva address, unsigned slots) {
    const auto *s = image.section(address, slots * 4);
    if (!s || s->code || s->writable || address % 4) return false;
    for (unsigned i = 0; i < slots; ++i) {
        uint32_t va;
        memcpy(&va, image.mapped.data() + address + 4 * i, 4);
        if (va < image.base || !image.code(va - static_cast<Rva>(image.base))) return false;
    }
    return true;
}

Result probe(const Modules &modules, Role role, int abi) {
    auto result = resolve(modules, catalogue(role, abi));
    for (auto &[key, site] : result.resolved) {
        unsigned slots = key.starts_with("m10Kind") ? 10 : key.starts_with("m10Screen") ? 6 :
                         key.ends_with("Vtable") || key.ends_with("Vt") ? 3 : 0;
        if (slots && !table(modules[role], site.address, slots)) {
            result.complete = false;
            result.rejected.emplace(key, "invalid virtual methods");
        }
    }
    return result;
}

Selection select(const Modules &modules, Role role) {
    auto patched = probe(modules, role, 12);
    auto original = probe(modules, role, 10);
    require(!patched.complete || !original.complete, "ambiguous retail layout");
    if (patched.complete) return {12, std::move(patched)};
    if (original.complete) return {10, std::move(original)};
    // Report the closest incomplete proof, withhold the ABI in both cases.
    if (patched.resolved.size() > original.resolved.size()) return {0, std::move(patched)};
    return {0, std::move(original)};
}
} // namespace

Plan inspect(const Modules &modules) {
    auto start = std::chrono::steady_clock::now();
    require(!modules[Game].amd64 && !modules[Scene].amd64, "retail layouts require PE32");
    Plan plan;
    plan.game = select(modules, Game);
    plan.scene = select(modules, Scene);
    if (plan.game.abi && plan.scene.abi) plan.saves = saveFolder(modules[Game]);
    plan.micros = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start).count();
    return plan;
}
} // namespace discovery::retail
