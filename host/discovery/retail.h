// Runtime identity is the combination of two independently proved layouts.
// A partial match is diagnostic only. It never allows an address to escape.
#pragma once
#include "match.h"

namespace discovery::retail {
struct Selection {
    int abi = 0;
    Result sites;
    const char *name() const { return abi == 12 ? "1.2" : abi == 10 ? "1.0" : "unknown"; }
};

struct Plan {
    Selection game, scene;
    std::string saves;
    int64_t micros = 0;
    bool complete() const { return game.abi && scene.abi && !saves.empty(); }
};
Plan inspect(const Modules &modules);
} // namespace discovery::retail
