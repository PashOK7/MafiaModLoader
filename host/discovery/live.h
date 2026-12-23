// Process-local names selected once, before the loader publishes its API.
// Existing SDK clients can keep using the historical names as aliases.
#pragma once
#include <windows.h>
#include <string>

namespace discovery {
struct Libraries {
    std::string scene = "LS3DF.dll";
    std::string archive = "rw_data.dll";
    std::string controller = "IJoy.dll";
    std::string saves = "savegame";
    bool resolved = false;
};
inline Libraries live;

inline HMODULE module(const char *name) {
    if (name && live.resolved) {
        if (!_stricmp(name, "Game.exe")) name = nullptr;
        else if (!_stricmp(name, "LS3DF.dll")) name = live.scene.c_str();
        else if (!_stricmp(name, "rw_data.dll")) name = live.archive.c_str();
        else if (!_stricmp(name, "IJoy.dll")) name = live.controller.c_str();
    }
    return GetModuleHandleA(name);
}

inline HMODULE scene() { return GetModuleHandleA(live.scene.c_str()); }
inline HMODULE archive() { return GetModuleHandleA(live.archive.c_str()); }
inline HMODULE controller() { return GetModuleHandleA(live.controller.c_str()); }
} // namespace discovery
