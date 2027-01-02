// Test-only, never packaged. Two independent copies exercise the typed
// adapter continuations used by scripting, world rendering and weather.
#include <mml/mml.h>
#include <mml/engine_scripts.h>
#include <windows.h>
#include "../hf1_resolve.h"
#include <atomic>
#include <iterator>
#include <filesystem>

namespace {
const MmlHost *host;
constexpr const char *names[] = {
    "render.driverRender", "render.fogProcess", "render.views.shadowView.lod",
    "scripts.params", "scripts.decode", "render.shadow", "render.object",
    "render.lit", "render.billboard", "pacing.weather"
};
std::atomic<uint64_t> calls[std::size(names)]{};

// Match the typed functions in hf1_events.cpp. No addresses from a
// particular binary or mod are accepted by the fixture.
template<size_t Id, class Return, class... Arg>
struct Observe {
    static inline Return (*next)(Arg...);
    static Return observe(Arg... args) {
        calls[Id].fetch_add(1, std::memory_order_relaxed);
        return next(args...);
    }
    static bool install(MmlMod *owner, const hf1::Plan &plan) {
        const auto &entry = plan.report.at("locations").at(names[Id]);
        constexpr auto module = Id == 3 || Id == 4 ? "game" : "scene";
        if (entry.at("module") != module) return false;
        const auto name = plan.identity.at("modules").at(module).get<std::string>();
        const uintptr_t base = host->module_base(name.c_str());
        const auto rva = entry.at("rva").get<uint32_t>();
        return base && rva && host->hook(owner, base + rva, reinterpret_cast<void *>(observe),
                                          reinterpret_cast<void **>(&next));
    }
};

int state(const char *, MmlReply *reply, void *) {
    nlohmann::json result;
    result["calls"] = calls[0].load();
    for (size_t i = 0; i < std::size(names); ++i) result["entries"][names[i]] = calls[i].load();
    const auto text = result.dump();
    host->reply_append(reply, text.c_str(), text.size());
    return 0;
}

bool install(MmlMod *owner) {
    wchar_t file[32768];
    const auto len = GetModuleFileNameW(nullptr, file, ARRAYSIZE(file));
    if (!len || len == ARRAYSIZE(file)) return 0;
    const std::filesystem::path game(file);
    const auto leaf = game.filename().u8string();
    const std::string name(reinterpret_cast<const char *>(leaf.data()), leaf.size());
    const auto read = discovery::siblings(game.parent_path().native());
    const auto modules = discovery::identify(discovery::Image::parse(name, read(name)), read);
    const auto plan = hf1::inspect(modules, read, true);
    if (!plan.report.at("compatible").get<bool>()) return false;
    return Observe<0, int, void *, void *>::install(owner, plan) &&
           Observe<1, void, unsigned char *, float *, unsigned, unsigned, void *, int>::install(owner, plan) &&
           Observe<2, int, void *, float *>::install(owner, plan) &&
           Observe<3, bool, void *, char *, MmlEngineCommand *>::install(owner, plan) &&
           Observe<4, int, void *, char *, int *>::install(owner, plan) &&
           Observe<5, void, void *, void *>::install(owner, plan) &&
           Observe<6, void, void *, void *>::install(owner, plan) &&
           Observe<7, void, void *, void *>::install(owner, plan) &&
           Observe<8, void, void *, void *>::install(owner, plan) &&
           Observe<9, void, void *>::install(owner, plan);
}
}

MML_EXPORT uint32_t mml_mod_api() { return MML_API_VERSION; }
MML_EXPORT int mml_mod_load(const MmlHost *api, MmlMod *owner) {
    host = api;
    if (!MML_HAS(host, hook) || !MML_HAS(host, module_base) || !MML_HAS(host, command) ||
        !MML_HAS(host, reply_append)) return 1;
    try {
        if (!install(owner)) return 1;
        return host->command(owner, "state", "{} -> observed adapter calls by function", state, nullptr) ? 0 : 1;
    } catch (const std::exception &error) {
        host->log(owner, MML_LOG_ERROR, "%s", error.what());
        return 1;
    }
}
MML_EXPORT void mml_mod_unload(MmlMod *) {}
