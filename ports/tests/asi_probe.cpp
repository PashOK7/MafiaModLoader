// Lab-only observation of the documented ASI callback. Never install in a distribution.
// Opt in with an empty asi-probe.enabled in the test game directory.
#include <windows.h>
#include <cstdio>
#include <filesystem>

namespace {
namespace fs = std::filesystem;
HANDLE receipt = INVALID_HANDLE_VALUE;
void record(const char* stage) {
    char line[256];
    const int count = sprintf_s(line, "%s pid=%lu tid=%lu tick=%llu scene=%d dxvk=%d system=%d mml=%d\n",
        stage, GetCurrentProcessId(), GetCurrentThreadId(), GetTickCount64(),
        !!(GetModuleHandleW(L"lsm64.dll") || GetModuleHandleW(L"lsv73.dll") || GetModuleHandleW(L"lsv74.dll")),
        !!GetModuleHandleW(L"m648.dll"), !!GetModuleHandleW(L"d3d8.dll"), !!GetModuleHandleW(L"MmlD3D8.dll"));
    DWORD written;
    if (count > 0) WriteFile(receipt, line, static_cast<DWORD>(count), &written, nullptr);
}
}

extern "C" __declspec(dllexport) void InitializeASI() try {
    wchar_t exe[4096]{};
    const DWORD n = GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    if (!n || n >= ARRAYSIZE(exe) || receipt != INVALID_HANDLE_VALUE) return;
    const auto dir = fs::path(exe).parent_path();
    if (!fs::is_regular_file(dir / L"asi-probe.enabled")) return;
    receipt = CreateFileW((dir / L"asi-probe.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (receipt == INVALID_HANDLE_VALUE) return;
    record("InitializeASI");
    auto write = [](const std::wstring& text) {
        char bytes[16384];
        const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                             bytes, sizeof(bytes), nullptr, nullptr);
        DWORD written;
        if (size > 0) WriteFile(receipt, bytes, size, &written, nullptr);
    };
    write(std::wstring(exe) + (wcsstr(GetCommandLineW(), L"--steam-menu") ? L" --steam-menu\n" : L"\n"));
    for (auto key : {L"MAFIA_RE_D3D8_X64", L"MAFIA_RE_ROOT", L"MAFIA_RE_MODS", L"DXVK_CONFIG_FILE"}) {
        wchar_t value[4096]{};
        if (GetEnvironmentVariableW(key, value, ARRAYSIZE(value)) < ARRAYSIZE(value))
            write(std::wstring(key) + L"=" + value + L"\n");
    }
} catch (...) {}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_DETACH && receipt != INVALID_HANDLE_VALUE) {
        DWORD written;
        constexpr char end[] = "detach\n";
        WriteFile(receipt, end, sizeof(end) - 1, &written, nullptr);
        CloseHandle(receipt);
    }
    return TRUE;
}
