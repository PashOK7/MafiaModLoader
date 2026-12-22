#pragma once

// LS3D's ordinary portal planes converge on the eye. A directional light
// needs two parallel pairs of planes, in the engine's normal/d order.
inline void BuildShadowPlanes(const float *world, const float *proj, float *normals, float *distances) {
    for (int plane = 0; plane < 5; ++plane) {
        const int axis = plane == 0 ? 8 : plane <= 2 ? 0 : 4;
        const float sign = plane == 2 || plane == 4 ? -1.0f : 1.0f;
        float d = plane == 0 ? 0 : 1 / proj[plane <= 2 ? 0 : 5];
        for (int k = 0; k < 3; ++k) {
            const float n = world[axis + k] * sign;
            normals[plane * 3 + k] = n;
            d -= n * world[12 + k];
        }
        distances[plane] = d;
    }
}
