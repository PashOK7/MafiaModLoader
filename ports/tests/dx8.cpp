// Exercise the same dynamic entry and presentation calls as Hf1, without
// loading any game image or asking a graphics driver to create a device.
#include <windows.h>
#include <d3d8.h>
#include <cstdio>
#include <cwchar>
#include <filesystem>

namespace fs = std::filesystem;
int wmain(int argc, wchar_t **argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const bool validateOnly = argc == 2 && !wcscmp(argv[1], L"--paths");
    wchar_t path[32768]{};
    if (!GetEnvironmentVariableW(L"MAFIA_RE_D3D8_X64", path, 32768)) return 1;
    // A user overlay may already have loaded D3D9. Bind no graphics
    // device, just keep the original module loaded throughout the test.
    auto stock = LoadLibraryExW(L"d3d9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!stock) return 14;
    const fs::path folder = fs::path(path).parent_path();
    HMODULE dll = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return 2;
    auto create = reinterpret_cast<decltype(&Direct3DCreate8)>(GetProcAddress(dll, "Direct3DCreate8"));
    if (!create) return 3;
    if (stock != GetModuleHandleW(L"d3d9.dll")) return 15;
    for (const auto *name : {L"MmlD3D9.dll", L"MmlEngine.dll"}) {
        auto mod = GetModuleHandleW(name);
        if (!mod || !GetModuleFileNameW(mod, path, 32768) || !fs::equivalent(path, folder / name)) return 4;
    }
    if (validateOnly) return 0;
    // Refuse to run the device test without the dedicated fake backend.
    if (!GetProcAddress(GetModuleHandleW(L"MmlD3D9.dll"), "mml_test_only")) return 5;
    auto api = create(D3D_SDK_VERSION);
    if (!api || api->GetAdapterCount() != 1) return 6;
    D3DPRESENT_PARAMETERS pp{};
    pp.Windowed = TRUE;
    pp.BackBufferWidth = 640;
    pp.BackBufferHeight = 480;
    pp.BackBufferCount = 1;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    IDirect3DDevice8 *device = nullptr;
    auto open = [&] {
        return api->CreateDevice(0, D3DDEVTYPE_HAL, nullptr, D3DCREATE_MULTITHREADED, &pp, &device);
    };
    auto present = [&] { return device->Present(nullptr, nullptr, nullptr, nullptr); };
    if (FAILED(open()) || !device) return 7;
    // SM3 is legal only through the host's D3D9 interface. Stop at
    // the D3D8 boundary before translation or calls into the fixture.
    const DWORD v[] = {0xfffe0300, 0xffff}, p[] = {0xffff0300, 0xffff};
    const DWORD decl[] = {0xffffffff};
    DWORD handle = 0;
    if (device->CreateVertexShader(decl, v, &handle, 0) != D3DERR_INVALIDCALL ||
        device->CreatePixelShader(p, &handle) != D3DERR_INVALIDCALL) return 17;
    if (present() != D3DERR_DEVICELOST || fs::exists("mml/bridge.json")) return 8;
    if (FAILED(device->Reset(&pp)) || present() != S_OK) return 9;
    if (device->Release() != 0 || FAILED(open()) || present() != S_OK) return 10;
    if (FAILED(device->Reset(&pp)) || present() != S_OK) return 16;
    char value[] = "pointer-check";
    char *slots[] = {value, nullptr};
    std::printf("%p %p\n", static_cast<void *>(slots), static_cast<void *>(value));
    std::fflush(stdout);
    auto stop = GetStdHandle(STD_INPUT_HANDLE);
    const auto end = GetTickCount64() + 120000;
    while (GetTickCount64() < end) {
        DWORD ready = 0;
        if (!PeekNamedPipe(stop, nullptr, 0, nullptr, &ready, nullptr) || ready) break;
        if (present() != S_OK) return 11;
        Sleep(10);
    }
    if (device->Release() || api->Release()) return 12;
    if (fs::exists("mml/bridge.json")) return 13;
    return 0;
}
