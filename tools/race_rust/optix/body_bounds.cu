#include "body_bounds.h"
#include <optix_device.h>

extern "C" __constant__ BodyBoundsBatch params;

extern "C" __global__ void __raygen__body_bounds() {
    const auto ray = params.rays[optixGetLaunchIndex().x];
    auto direction = ray.delta;
    auto end = __uint_as_float(0x3f800001);  // Include the end of the closed segment.
    if (direction.x == 0.f && direction.y == 0.f && direction.z == 0.f) {
        direction.x = 1.f;
        end = 0x1p-20f;  // A point query is covered by this short ray.
    }
    optixTrace(params.geometry, ray.center, direction, 0.f, end, 0.f, OptixVisibilityMask(255),
               OPTIX_RAY_FLAG_DISABLE_ANYHIT, 0, 1, 0);
}

extern "C" __global__ void __miss__body_bounds() {}

extern "C" __global__ void __intersection__body_bounds() {
    const unsigned primitive = optixGetPrimitiveIndex();
    const unsigned query = optixGetLaunchIndex().x;
    const auto box = params.bounds[primitive];
    const auto ray = params.rays[query];
    const float lower[] = {box.minX, box.minY, box.minZ}, upper[] = {box.maxX, box.maxY, box.maxZ};
    const float origin[] = {ray.center.x, ray.center.y, ray.center.z};
    const float move[] = {ray.delta.x, ray.delta.y, ray.delta.z};
    float enter = 0.f, leave = 1.f;
    // Traversal can visit a group of primitives through its shared bound.
    #pragma unroll
    for (unsigned i = 0; i < 3; ++i) {
        if (move[i] == 0.f) {
            if (origin[i] < lower[i] || origin[i] > upper[i]) return;
        } else {
            const float a = (lower[i] - origin[i]) / move[i], b = (upper[i] - origin[i]) / move[i];
            enter = fmaxf(enter, fminf(a, b));
            leave = fminf(leave, fmaxf(a, b));
            if (enter > leave) return;
        }
    }
    if (params.sparse_counts) {
        const unsigned slot = atomicAdd(params.sparse_counts + query, 1);
        if (slot < params.sparse_stride) params.candidates[size_t(query) * params.sparse_stride + slot] = primitive;
    } else {
        auto *row = params.candidates + query * params.words_per_ray;
        atomicOr(row + primitive / 32u, 1u << (primitive % 32u));
    }
    // Keep traversing at the original tmax to retain every candidate.
}
