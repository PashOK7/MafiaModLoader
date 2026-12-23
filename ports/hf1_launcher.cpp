// Place this launcher under a free name next to the installed runtime's
// game executable or beside A1.dta above the standard Mafia-RE-x64 folder.
// The original game files and the reviewed Hf1 images stay intact.
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <execution>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include "json.hpp"
#include "hf1_profile.h"
#include "hf1_resolve.h"

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

bool matches(const fs::path &path, const std::string &expected) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    auto length = file.tellg();
    if (length <= 0 || length > 32 * 1024 * 1024) return false;
    std::vector<unsigned char> data(static_cast<size_t>(length));
    if (!file.seekg(0).read(reinterpret_cast<char *>(data.data()), length)) return false;
    unsigned char hash[32];
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, data.data(), static_cast<ULONG>(data.size()),
                   hash, sizeof hash) != 0) return false;
    constexpr char digits[] = "0123456789abcdef";
    std::string actual;
    for (auto v : hash) {
        actual += digits[v >> 4];
        actual += digits[v & 15];
    }
    return actual == expected;
}

bool activateExisting(const fs::path &exe) {
    HWND window = nullptr;
    while ((window = FindWindowExW(nullptr, window, L"LS3D", nullptr))) {
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process) continue;
        wchar_t name[32768];
        DWORD len = 32768;
        const bool same = QueryFullProcessImageNameW(process, 0, name, &len) && !_wcsicmp(name, exe.c_str());
        CloseHandle(process);
        if (!same) continue;
        if (IsIconic(window)) ShowWindowAsync(window, SW_RESTORE);
        SetForegroundWindow(window);
        return true;
    }
    return false;
}

int launch(bool check, int player) {
    const auto fail = [check](const std::wstring &why) {
        if (!check) MessageBoxW(nullptr, why.c_str(), L"Mafia x64", MB_OK | MB_ICONERROR);
        return 1;
    };
    wchar_t app[32768];
    DWORD size = GetModuleFileNameW(nullptr, app, 32768);
    if (!size || size >= 32768) return fail(L"Cannot locate the launcher.");
    const auto here = fs::path(app).parent_path();
    const auto dir = fs::is_regular_file(here / L"mml/engine.json") ? here : here / L"Mafia-RE-x64";
    const auto root = fs::is_regular_file(dir / L"A1.dta") ? dir : dir.parent_path();
    const auto runtime = dir / L"mml/runtime/mafia-re-x64";
    const auto manifest = Json::parse(std::ifstream(dir / L"mml/engine.json"));
    if (manifest.at("build") != "mafia-re-x64" || manifest.at("schema") != 1)
        return fail(L"Expected the installed x64 runtime.");
    const auto name = manifest.contains("discovery")
        ? manifest.at("discovery").at("modules").at("game").get<std::string>() : std::string("Game.exe");
    if (!discovery::safeLeaf(name, ".exe")) return fail(L"Invalid game filename.");
    const auto exe = dir / discovery::wideLeaf(name);
    if (!_wcsicmp(exe.c_str(), app)) return fail(L"The launcher needs a name of its own.");
    if (!check && activateExisting(exe)) return 0;
    if (!fs::is_regular_file(root / L"A1.dta"))
        return fail(L"Expected A1.dta in the game folder or its parent.");
    // An installation can select its own profile without changing the
    // launcher binary. No setting means normal game startup.
    const auto settings = dir / L"mml/launcher.json";
    if (player < 0 && fs::exists(settings)) {
        const auto config = Json::parse(std::ifstream(settings), nullptr, false);
        if (!config.is_object() || !config.contains("profile") ||
            !config.at("profile").is_number_unsigned() || config.at("profile") > 999u)
            return fail(L"Expected a profile number from 0 to 999 in mml\\launcher.json.");
        player = config.at("profile").get<int>();
    }
    struct Check {
        fs::path path;
        std::string hash;
        bool ok = false;
    };
    std::vector<Check> files;
    if (manifest.contains("discovery")) {
        // The marker names the selected game. Validate the installed
        // program and derive the dependencies before trusting the marker.
        auto read = discovery::siblings(dir.native());
        auto modules = discovery::identify(discovery::Image::parse(name, read(name)), read);
        auto plan = hf1::inspect(modules, read);
        if (plan.profile.is_null() || plan.identity != manifest.at("discovery"))
            return fail(L"Game modules changed. Inspect the installation before updating the loader.");
    } else {
        const auto profile = Json::parse(hf1::profileJson);
        for (const auto &[file, hash] : profile.at("images").items())
            files.push_back({dir / file, hash.get<std::string>()});
    }
    for (auto file : {"MmlEngine.dll", "MmlD3D8.dll", "MmlD3D9.dll"})
        files.push_back({runtime / file, manifest.at("files").at(file).get<std::string>()});
    // Independent files, one result per worker item. Join before creating the game.
    std::for_each(std::execution::par, files.begin(), files.end(), [](Check &item) noexcept {
        try { item.ok = matches(item.path, item.hash); }
        catch (...) { item.ok = false; }
    });
    for (const auto &item : files)
        if (!item.ok) return fail(L"Unexpected or unreadable file: " + item.path.wstring());
    if (check) return 0;
    // This short-lived process owns its environment. Do not write to the
    // registry, a shared startup file or the parent process.
    for (auto key : {L"MML_ENGINE_BACKGROUND", L"MAFIA_RE_FULLSCREEN", L"MML_LOAD_INDEX", L"MML_HF1_LOAD",
                     L"MML_HF1_NATIVE_CLOCK", L"MML_HF1_STATE", L"MML_HF1_TRACE", L"MML_HF1_POSES"})
        SetEnvironmentVariableW(key, nullptr);
    // Clear inherited automation requests unless a profile was selected.
    std::wstring request;
    if (player >= 0)
        request = LR"({"go":"menu","profile":)" + std::to_wstring(player) + LR"(,"skip_logos":true})";
    if (!SetEnvironmentVariableW(L"MAFIA_RE_ROOT", root.c_str()) ||
        !SetEnvironmentVariableW(L"MAFIA_RE_D3D8_X64", (runtime / L"MmlD3D8.dll").c_str()) ||
        !SetEnvironmentVariableW(L"DXVK_LOG_PATH", dir.c_str()) ||
        !SetEnvironmentVariableW(L"MML_ENGINE_START", request.empty() ? nullptr : request.c_str()))
        return fail(L"Cannot configure the Hf1 runtime.");
    std::wstring command = L"\"" + exe.wstring() + L"\" --steam-menu";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        dir.c_str(), &si, &process))
        return fail(L"Cannot start " + exe.wstring() + L". Windows error " + std::to_wstring(GetLastError()));
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return 0;
}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR args, int) {
    const bool check = args && !_wcsicmp(args, L"--check");
    int player = -1;
    if (!check && args && *args) {
        constexpr wchar_t prefix[] = L"--profile ";
        const size_t n = std::size(prefix) - 1;
        if (_wcsnicmp(args, prefix, n)) return 2;
        const auto digits = args + n;
        const size_t count = wcslen(digits);
        if (!count || count > 3 || wcsspn(digits, L"0123456789") != count) return 2;
        player = _wtoi(digits);
    }
    try { return launch(check, player); }
    catch (...) {
        if (!check) MessageBoxW(nullptr, L"Check mml\\engine.json and the game files.",
                                L"Mafia x64", MB_OK | MB_ICONERROR);
        return 1;
    }
}
