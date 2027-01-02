// Place this launcher under a free name next to the installed runtime's
// game executable or beside A1.dta above the standard Mafia-RE-x64 folder.
// The original game files and the reviewed Hf1 images stay intact.
#include "hf1_bootstrap.h"

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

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
    const auto name = hf1::boot::executable(manifest);
    if (name.empty()) return fail(L"Expected the installed x64 runtime and a valid game filename.");
    const auto exe = dir / discovery::wideLeaf(name);
    if (!_wcsicmp(exe.c_str(), app)) return fail(L"The launcher needs a name of its own.");
    if (!check && activateExisting(exe)) return 0;
    if (!fs::is_regular_file(root / L"A1.dta"))
        return fail(L"Expected A1.dta in the game folder or its parent.");
    hf1::boot::Options config;
    config.player = player;
    if (auto error = hf1::boot::options(dir / L"mml/launcher.json", config); !error.empty()) return fail(error);
    player = config.player;
    const bool looseFiles = config.looseFiles, preloadArchives = config.preloadArchives;
    if (auto error = hf1::boot::validate(dir, runtime, manifest, name); !error.empty()) return fail(error);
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
    if (looseFiles && !SetEnvironmentVariableW(L"MAFIA_RE_MODS", L"1"))
        return fail(L"Cannot enable loose game assets.");
    if (!looseFiles) SetEnvironmentVariableW(L"MAFIA_RE_MODS", nullptr);
    if (!preloadArchives && !SetEnvironmentVariableW(L"MML_HF1_LOAD", L"no-preload"))
        return fail(L"Cannot disable archive preloading.");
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
