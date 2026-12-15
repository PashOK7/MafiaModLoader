// Keep the arithmetic and candidate order aligned with contacts.rs.
struct Ray {
    float origin[3], up[3], reach;
};

struct Hit {
    float point[3], normal[3];
};

struct Grid {
    int left, near, width, height;
};

template<bool mapped>
__device__ void road_hit_batch(
    const Ray *rays, unsigned count, const float4 *planes, const double *triangles,
    unsigned triangle_count, Grid grid, const unsigned *offsets, const unsigned *indices,
    Hit *hits, const unsigned *tiles, const unsigned *surface) {
    const unsigned ray_id = blockIdx.x * blockDim.x + threadIdx.x;
    if (ray_id >= count) return;
    const Ray ray = rays[ray_id];
    const float ox = ray.origin[0], oy = ray.origin[1], oz = ray.origin[2];
    const float dx = -(ray.reach * ray.up[0]);
    const float dy = -(ray.reach * ray.up[1]);
    const float dz = -(ray.reach * ray.up[2]);
    const bool indexed = fabsf(dx) <= 2.f && fabsf(dz) <= 2.f
        && fabsf(ox) <= 100000.f && fabsf(oz) <= 100000.f;
    unsigned first = 0, last = triangle_count, single = ~0u;
    if (indexed) {
        const int cx = __float2int_rd(ox * 0.125f) - grid.left;
        const int cz = __float2int_rd(oz * 0.125f) - grid.near;
        if (cx >= 0 && cz >= 0 && cx < grid.width && cz < grid.height) {
            const unsigned cell = cz * grid.width + cx;
            first = offsets[cell];
            last = offsets[cell + 1];
            if (mapped && tiles[cell] != ~0u) {
                const int mx = __float2int_rd(ox), mz = __float2int_rd(oz);
                // Certify the full projected ray segment before using one triangle.
                if (ox + dx >= mx && ox + dx < mx + 1 &&
                    oz + dz >= mz && oz + dz < mz + 1) {
                    single = surface[tiles[cell] + (unsigned(mz) & 7) * 8 + (unsigned(mx) & 7)];
                }
            }
        } else {
            last = 0;
        }
    }
    const float missing = __int_as_float(0x7fc00000);
    Hit hit{{missing, missing, missing}, {missing, missing, missing}};
    float nearest = __int_as_float(0x7f800000);
    if (single != ~0u) { first = 0; last = 1; }
    for (unsigned i = first; i < last; ++i) {
        const unsigned id = single != ~0u ? single : indexed ? indices[i] : i;
        const float4 plane = planes[id];
        const float divisor = (dz * plane.z + dy * plane.y) + dx * plane.x;
        if (fabsf(divisor) < 1e-8f) continue;
        const float height = ((oy * plane.y + oz * plane.z) + ox * plane.x) + plane.w;
        const float fraction = -height / divisor;
        if (!(fraction >= 0.f && fraction <= 1.f && fraction < nearest)) continue;
        const float x = ox + fraction * dx, y = oy + fraction * dy, z = oz + fraction * dz;
        const double *triangle = triangles + 7 * id;
        const double tx = double(x) - triangle[0], tz = double(z) - triangle[1];
        const double alpha = (tx * triangle[5] - tz * triangle[4]) / triangle[6];
        const double beta = (tz * triangle[2] - tx * triangle[3]) / triangle[6];
        if (alpha >= 0.0 && beta >= 0.0 && alpha + beta <= 1.0) {
            nearest = fraction;
            hit = Hit{{x, y, z}, {plane.x, plane.y, plane.z}};
        }
    }
    if (isfinite(nearest)) {
        const float x = hit.normal[0], y = hit.normal[1], z = hit.normal[2];
        const float squared = (x * x + y * y) + z * z;
        const float scale = copysignf(fabsf(squared - 1.f) < 1e-8f ? 1.f : 1.f / sqrtf(squared), y);
        hit.normal[0] *= scale;
        hit.normal[1] *= scale;
        hit.normal[2] *= scale;
    }
    hits[ray_id] = hit;
}

extern "C" __global__ void road_hits(
    const Ray *rays, unsigned count, const float4 *planes, const double *triangles,
    unsigned triangle_count, Grid grid, const unsigned *offsets, const unsigned *indices, Hit *hits) {
    road_hit_batch<false>(rays, count, planes, triangles, triangle_count, grid, offsets, indices, hits, nullptr, nullptr);
}

extern "C" __global__ void road_hits_map(
    const Ray *rays, unsigned count, const float4 *planes, const double *triangles,
    unsigned triangle_count, Grid grid, const unsigned *offsets, const unsigned *indices, Hit *hits,
    const unsigned *tiles, const unsigned *surface) {
    road_hit_batch<true>(rays, count, planes, triangles, triangle_count, grid, offsets, indices, hits, tiles, surface);
}
