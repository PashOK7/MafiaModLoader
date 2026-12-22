// Hf1 uses native x64 calls for the pose, buffer locks, joint cache and
// light selection. The definitions and the GPU resources live in the host.
#pragma once
#include <cstdint>
namespace host {
struct EngineSkinSites {
    void *pose, *rigid, *lighting;
    const float *(*jointMatrix)(void *);
    uint8_t *(*lockVertices)(void *, unsigned first, unsigned flags);
    const unsigned *vertexPath;
    const float *lightSlots, *lightAmbient;
    const int *lightCount;
};
void EngineSkinBind(const EngineSkinSites &sites);
bool EngineSkinReady();
void EngineSkinFrameGone(void *object);
void EngineSkinSource(void *visual);
} // namespace host
