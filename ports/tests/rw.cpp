// File reader for stand-in tests only. Same handle width on both architectures.
#include <windows.h>
#include <cstdint>

namespace {
HANDLE handles[32]{};
constexpr uint32_t invalid = UINT32_MAX;
}

extern "C" __declspec(dllexport) uint32_t __stdcall dtaOpen(const char *path, int) {
    for (unsigned i = 0; i < 32; ++i) {
        if (handles[i]) continue;
        HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return invalid;
        handles[i] = h;
        return i;
    }
    return invalid;
}

extern "C" __declspec(dllexport) uint32_t __stdcall dtaRead(uint32_t h, void *data, uint32_t size) {
    DWORD count = 0;
    return h < 32 && ReadFile(handles[h], data, size, &count, nullptr) ? count : invalid;
}

extern "C" __declspec(dllexport) uint32_t __stdcall dtaSeek(uint32_t h, int32_t offset, int mode) {
    return h < 32 ? SetFilePointer(handles[h], offset, nullptr, mode) : invalid;
}

extern "C" __declspec(dllexport) uint32_t __stdcall dtaClose(uint32_t h) {
    if (h >= 32 || !CloseHandle(handles[h])) return invalid;
    handles[h] = nullptr;
    return 0;
}
