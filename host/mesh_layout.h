// The decoder and shader paths must agree on native mesh and material layouts.
// Ports supply their own verified offsets before exposing any draw services.
#pragma once
#include "mml/engine_geometry.h"
#ifdef MML_ENGINE_PORT
#include "mml/engine_surface.h"
#include "../ports/scene.h"
#include "../ports/services.h"
#else
#include "mml/game/game_build.h"
#include "mml/game/game.h"
#endif

namespace host {
struct MeshDrawLayout {
    unsigned visualLods, lodFirst, entryGroup, materialTexture, textureName;
};
#ifdef MML_ENGINE_PORT
inline const MmlEngineGeometry &MeshLayout() { return *engine::world.geometry; }
inline const MmlEngineGroups &MeshDrawFields() { return EngineGroups(); }
inline const char *MeshVisualName(const void *f) { return engine::world.name(const_cast<void *>(f)); }
#else
inline const MmlEngineGeometry &MeshLayout() {
    const auto &l = game::Ls3d();
    static const MmlEngineGeometry layout{
        sizeof(MmlEngineGeometry), 0x1D4, 0x1E0, 0x19C, 0x1A8, 0x1D8,
        0x08, 0x0C, 0x08, 0x0C, 0x14, 0x18, 0x1C,
        0x04, 0x08, 0x0C, 0x14, 0x18, 0x08,
        static_cast<unsigned>(l.vbFvf), static_cast<unsigned>(l.vbStride), static_cast<unsigned>(l.vbD3d)
    };
    return layout;
}
inline const MeshDrawLayout &MeshDrawFields() {
    static constexpr MeshDrawLayout fields{0x1E4, 0x18, 0x10, 0x0C, 0x1C};
    return fields;
}
inline const char *MeshVisualName(const void *f) {
    return *reinterpret_cast<const char *const *>(static_cast<const unsigned char *>(f) + game::kFrameName);
}
#endif
} // namespace host
