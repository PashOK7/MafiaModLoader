// Optional x64 game plugin. A normal ASI host calls InitializeASI outside
// DllMain. The scene library itself opens the configured D3D8 runtime.
// No game code or file is changed here.
#include "hf1_bootstrap.h"
#include <atomic>
#include <optional>

namespace {
namespace fs = std::filesystem;
using namespace hf1::boot;
constexpr auto selector = L"MAFIA_RE_D3D8_X64";
std::atomic_flag entered = ATOMIC_FLAG_INIT;

fs::path location(HMODULE module) {
    wchar_t path[32768];
    const auto n = GetModuleFileNameW(module, path, ARRAYSIZE(path));
    if (!n || n >= ARRAYSIZE(path)) throw std::runtime_error("module path unavailable");
    return fs::path(path);
}
bool same(const fs::path &a, const fs::path &b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}
std::optional<std::wstring> get(const wchar_t *key) {
    wchar_t value[32768];
    SetLastError(ERROR_SUCCESS);
    auto n = GetEnvironmentVariableW(key, value, ARRAYSIZE(value));
    if (n >= ARRAYSIZE(value)) throw std::runtime_error("invalid environment");
    if (!n && GetLastError() == ERROR_ENVVAR_NOT_FOUND) return std::nullopt;
    return std::wstring(value, n);
}

// Only commit after validation. If setting any variable fails, restore
// the previous values, including the distinction between empty and unset.
struct Environment {
    struct Entry {
        const wchar_t *key;
        std::optional<std::wstring> old;
        std::wstring value;
    };
    std::vector<Entry> pending;
    void add(const wchar_t *key, std::wstring value) {
        pending.push_back({key, get(key), std::move(value)});
    }
    bool commit() const {
        for (auto it = pending.begin(); it != pending.end(); ++it) {
            if (SetEnvironmentVariableW(it->key, it->value.c_str())) continue;
            while (it != pending.begin()) {
                --it;
                SetEnvironmentVariableW(it->key, it->old ? it->old->c_str() : nullptr);
            }
            return false;
        }
        return true;
    }
};

// A different selected renderer belongs to another consumer. Only accept
// the original distribution pairs, beside the verified game executable.
bool stock(const fs::path &dir, const fs::path &selected) {
    if (selected.empty()) return true;
    if (same(selected, dir / L"m648.dll"))
        return matches(selected, "cb6c48f5020b298af027f458e9faee12be9e7eed51ef8115a7b3009e24e2ffc3") &&
               matches(dir / L"m649.dll", "cc97c35c130bf277dae375759fbe1b5bd1e965395ce57d1570f99ef9eec88fd5");
    if (!same(selected, dir / L"d3d8.dll")) return false;
    const auto images = Json::parse(hf1::profileJson).at("images");
    return matches(selected, images.at("d3d8.dll").get<std::string>()) &&
           matches(dir / L"d3d9.dll", images.at("d3d9.dll").get<std::string>());
}

std::wstring initialize() {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             reinterpret_cast<LPCWSTR>(&entered), &self)) return L"Cannot identify ASI module.";
    const auto exe = location(nullptr), dir = exe.parent_path();
    const auto mml = location(self).parent_path();
    // LoadExtraPlugins names the plugin inside the selected mml folder.
    // Never scan another tree if the selected folder is missing or renamed.
    if (!same(mml, dir / L"mml") && !same(mml, dir / L"MML64" / L"mml")) return {};
    if (!fs::is_regular_file(mml / L"engine.json")) return {};
    const auto runtime = mml / L"runtime" / L"mafia-re-x64";
    const auto renderer = runtime / L"MmlD3D8.dll";
    const fs::path selected(get(selector).value_or(L""));
    if (same(selected, renderer)) return {}; // Existing launcher or lab request.
    if (GetModuleHandleW(L"MmlEngine.dll") || GetModuleHandleW(L"MmlD3D8.dll") ||
        GetModuleHandleW(L"MmlD3D9.dll") || GetModuleHandleW(L"m648.dll") || GetModuleHandleW(L"d3d8.dll"))
        return L"Renderer already loaded.";
    if (!stock(dir, selected)) return L"Keeping a custom renderer.";
    const auto manifest = Json::parse(std::ifstream(mml / L"engine.json"));
    auto name = executable(manifest);
    if (name.empty()) return L"Invalid x64 package.";
    const bool sibling = !same(exe, dir / discovery::wideLeaf(name));
    if (sibling) {
        const auto opt = mml / L"asi.json";
        if (!fs::is_regular_file(opt) || !Json::parse(std::ifstream(opt)).value("compatible_siblings", false))
            return L"Game not selected.";
        auto utf = exe.filename().u8string();
        name.assign(reinterpret_cast<const char *>(utf.data()), utf.size());
        if (!discovery::safeLeaf(name, ".exe")) return L"Invalid executable name.";
    }
    auto root = fs::is_regular_file(dir / L"A1.dta") ? dir : dir.parent_path();
    if (auto offered = get(L"MAFIA_RE_ROOT"); offered && !offered->empty()) root = *offered;
    if (!root.is_absolute() || !fs::is_regular_file(root / L"A1.dta")) return L"Missing game data.";
    Options config;
    if (auto error = options(mml / L"launcher.json", config); !error.empty()) return error;
    if (auto error = validate(dir, runtime, manifest, name, sibling, false); !error.empty()) return error;

    Environment changes;
    changes.add(L"MAFIA_RE_ROOT", root.native());
    // Respect the original launcher's variant and graphics options.
    // With no launcher, the installation's loose file setting applies.
    if (selected.empty() && config.looseFiles && !get(L"MAFIA_RE_MODS")) changes.add(L"MAFIA_RE_MODS", L"1");
    if (!config.preloadArchives && !get(L"MML_HF1_LOAD")) changes.add(L"MML_HF1_LOAD", L"no-preload");
    if (config.player >= 0 && !get(L"MML_ENGINE_START"))
        changes.add(L"MML_ENGINE_START", LR"({"go":"menu","profile":)" + std::to_wstring(config.player) +
                                          LR"(,"skip_logos":true})");
    changes.add(L"MML_ASI_PID", std::to_wstring(GetCurrentProcessId()));
    changes.add(selector, renderer.native());
    if (!changes.commit()) return L"Could not select the x64 runtime.";
    return {};
}
} // namespace

extern "C" __declspec(dllexport) void InitializeASI() noexcept {
    if (entered.test_and_set()) return;
    try {
        if (auto reason = initialize(); !reason.empty())
            OutputDebugStringW((L"MafiaModLoader64: " + reason + L"\n").c_str());
    } catch (...) {
        OutputDebugStringW(L"MafiaModLoader64: validation failed. Leaving the original renderer selected.\n");
    }
}
