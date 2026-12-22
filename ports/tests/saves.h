// Stand-in game save manager. The bridge still has to transact real files,
// defer loads until a later tick and restore the active slot and mod state.
#pragma once
#include "mml/engine_saves.h"
#include <windows.h>

namespace saved {
inline int slot = 43;
inline bool pending = false, resumed = false;
inline constexpr wchar_t file[] = L"savegame\\mafia007.599";
inline constexpr DWORD marker = 0xAFE51239;

inline void save() {
    if (slot != 599 || !mml_engine_save_event(MML_SAVE_WRITING, 7, slot, nullptr)) return;
    HANDLE h = CreateFileW(file, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    bool ok = WriteFile(h, &marker, sizeof marker, &wrote, nullptr) && wrote == sizeof marker;
    CloseHandle(h);
    if (ok) mml_engine_save_event(MML_SAVE_WRITTEN, 7, slot, nullptr);
}
inline bool bind() {
    MmlEngineSaves api{sizeof api - 1, [] { return 7; }, [] { return slot; },
        [](int s) { slot = s; }, save, [](int request) {
            if (pending) return 1;
            pending = request != 0;
            return 0;
        }, [] { resumed = true; }};
    if (mml_engine_bind_saves(&api)) return false;
    ++api.size;
    return mml_engine_bind_saves(&api) && !mml_engine_bind_saves(&api);
}
inline bool step() {
    if (!pending) return true;
    pending = resumed = false;
    if (slot != 599 || !mml_engine_save_event(MML_SAVE_READING, 7, slot, nullptr)) return false;
    HANDLE h = CreateFileW(file, GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD read = 0, data = 0;
    bool ok = ReadFile(h, &data, sizeof data, &read, nullptr) && read == sizeof data && data == marker;
    CloseHandle(h);
    return ok && mml_engine_save_event(MML_SAVE_READ, 7, slot, nullptr) && slot == 43 && resumed;
}
}
