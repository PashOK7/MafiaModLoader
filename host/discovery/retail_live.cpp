// Connect the read-only retail resolver to the Win32 host. Run once in
// startup, before hooks. No live mod has to scan already patched code.
#include "host.h"
#include "live.h"
#include "retail_report.h"
#include "status.h"
#include "mml/game/game_build.h"
#include <chrono>
#include <cstddef>
#include <stdexcept>

namespace {
using namespace discovery;
game::ExeBuild executable{};
game::Ls3dBuild renderer{};
uintptr_t rendererBase = 0;
unsigned layouts = 0;

void mapped(const std::string &root, Image &p, HMODULE module, bool instructions) {
    require(module && !_wcsicmp(host::Wide(root + p.file).c_str(), host::Wide(host::ModulePath(module)).c_str()),
            "unexpected loaded path for " + p.file);
    if (!instructions) return;
    auto base = reinterpret_cast<uintptr_t>(module);
    // Keep on-disk import names. Load relative instructions, preferred-base
    // pointers and virtual tables as Windows actually mapped them. Ignore
    // discarded relocations and neighboring plugins' unrelated data.
    for (auto &s : p.sections) {
        if (s.writable || s.start == s.rawEnd) continue;
        auto at = base + s.start;
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery(reinterpret_cast<const void *>(at), &mi, sizeof mi) || mi.State != MEM_COMMIT) {
            require(!s.code, "unmapped instructions in " + p.file);
            continue;
        }
        require(at >= base && mi.AllocationBase == module && mi.Type == MEM_IMAGE &&
                host::MemRead(at, p.mapped.data() + s.start, s.rawEnd - s.start),
                "cannot validate loaded section in " + p.file);
    }
    p.base = base;
}

void complete(const retail::Selection &selection, const Image &module) {
    if (selection.abi) return;
    auto &rejected = selection.sites.rejected;
    std::string message = module.file + " has " + std::to_string(rejected.size()) + " unresolved sites";
    size_t shown = 0;
    for (auto &[key, reason] : rejected) {
        if (++shown > 5) break;
        message += " [" + key + " " + reason + "]";
    }
    throw std::runtime_error(message);
}

void publishRetail(const Modules &modules, const retail::Plan &plan) {
    complete(plan.game, modules[Game]);
    complete(plan.scene, modules[Scene]);
    require(plan.complete(), "incomplete retail profile");
    auto exe = plan.game.abi == 10 ? game::kExe10 : game::kExe12;
    auto ls = plan.scene.abi == 10 ? game::kLs3d10 : game::kLs3d12;
    const auto base = static_cast<uintptr_t>(modules[Game].base);
    const auto scene = static_cast<uintptr_t>(modules[Scene].base);
    size_t gameCount = 0, sceneCount = 0;
    // The reference tables supply layout offsets and optional-field presence.
    // Replace every active address with its own independently resolved target.
    auto assign = [](uintptr_t &out, const Result &result, const char *key, Role role,
                     uintptr_t offset, size_t &count) {
        if (!out) return;
        auto rva = result.get(key, role);
        require(rva && rva <= UINTPTR_MAX - offset, "invalid resolved address");
        out = offset + rva;
        ++count;
    };
#define MML_EXE(index, field) \
    static_assert(offsetof(game::ExeBuild, field) == (index) * 4); \
    assign(exe.field, plan.game.sites, #field, Game, base, gameCount);
#define MML_SCENE(index, field) \
    static_assert(offsetof(game::Ls3dBuild, field) == (index) * 4); \
    assign(ls.field, plan.scene.sites, #field, Scene, 0, sceneCount);
#include "retail_members.inc"
#undef MML_SCENE
#undef MML_EXE
    require(gameCount == plan.game.sites.resolved.size() && sceneCount == plan.scene.sites.resolved.size(),
            "retail SDK and discovery catalogue differ");
    require(game::detail::ExeIs(exe) && game::detail::Ls3dIs(ls, scene), "unexpected live retail ABI");
    live = {modules[Scene].file, modules[Archive].file, modules[Controller].file, plan.saves, true};
    executable = exe;
    renderer = ls;
    rendererBase = scene;
    game::g_exe = &executable;
    game::g_ls3d = &renderer;
    layouts = 100u * plan.game.abi + plan.scene.abi;
}
} // namespace

namespace host {
void DiscoverRetail() {
    try {
        auto start = std::chrono::steady_clock::now();
        const auto path = ModulePath(nullptr);
        const auto root = path.substr(0, path.find_last_of("\\/") + 1);
        auto read = siblings(Wide(root));
        auto file = path.substr(root.size());
        auto modules = identify(Image::parse(file, read(file)), read);
        for (size_t j = 0; j < Roles; ++j) {
            auto h = j ? GetModuleHandleA(modules[j].file.c_str()) : GetModuleHandleW(nullptr);
            mapped(root, modules[j], h, j == Game || j == Scene);
        }
        auto plan = retail::inspect(modules);
        status = retail::describe(modules, plan);
        publishRetail(modules, plan);
        const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
        HLOG("Retail discovery %s %s + %s %s, %zu + %zu locations, %zu verified links, %.3f ms",
             file.c_str(), plan.game.name(), live.scene.c_str(), plan.scene.name(),
             plan.game.sites.resolved.size(), plan.scene.sites.resolved.size(),
             plan.game.sites.links + plan.scene.sites.links, elapsed.count());
    } catch (const std::exception &e) {
        status["machine"] = "x86";
        status["compatible"] = false;
        status["error"] = e.what();
        HWARN("Retail discovery unavailable (%s)", e.what());
    } catch (...) {
        status = {{"machine", "x86"}, {"compatible", false}, {"error", "unable to inspect engine"}};
        HWARN("Retail discovery unavailable");
    }
}
} // namespace host

// Private handshake for game_build.h and the equivalent Rust wrapper.
// Unlike the portable MmlHost ABI this is meaningful only inside retail
// Win32. The loader never unloads. Published tables are read-only.
extern "C" __declspec(dllexport) unsigned __cdecl mml_retail_layout_v1(
    uintptr_t ls, unsigned exeBytes, unsigned lsBytes,
    const game::ExeBuild **outExe, const game::Ls3dBuild **outScene) {
    if (!layouts || ls != rendererBase || exeBytes != sizeof(executable) || lsBytes != sizeof(renderer) ||
            !outExe || !outScene) return 0;
    *outExe = &executable;
    *outScene = &renderer;
    return layouts;
}
