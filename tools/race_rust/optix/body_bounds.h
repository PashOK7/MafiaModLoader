#pragma once

#include <optix.h>
#include <vector_types.h>

struct BodyRay {
    float3 center, delta;
};
static_assert(sizeof(BodyRay) == 24);
static_assert(sizeof(OptixAabb) == 24);

struct BodyBoundsBatch {
    OptixTraversableHandle geometry;
    const BodyRay *rays;
    const OptixAabb *bounds;
    unsigned *candidates;
    unsigned words_per_ray;
    unsigned *sparse_counts;
    unsigned sparse_stride;
};
