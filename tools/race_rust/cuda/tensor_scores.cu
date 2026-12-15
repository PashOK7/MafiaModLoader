#include <cuda_fp16.h>
#include <mma.h>

namespace wmma = nvcuda::wmma;

extern "C" __global__ void score_fp32(const float *rows, const float *weights, float *scores) {
    const unsigned base = 256 * blockIdx.x;
    for (unsigned i = threadIdx.x; i < 256; i += blockDim.x) {
        const unsigned row = i / 16;
        const unsigned column = i % 16;
        float score = 0.f;
        for (unsigned k = 0; k < 16; ++k)
            score += rows[base + 16 * row + k] * weights[16 * k + column];
        scores[base + i] = score;
    }
}

extern "C" __global__ void score_tensor(const float *rows, const float *weights, float *scores) {
    const unsigned base = 256 * blockIdx.x;
    __shared__ __align__(32) half a[256], b[256];
    for (unsigned i = threadIdx.x; i < 256; i += 32) {
        a[i] = __float2half_rn(rows[base + i]);
        b[i] = __float2half_rn(weights[i]);
    }
    __syncwarp();
    wmma::fragment<wmma::matrix_a, 16, 16, 16, half, wmma::row_major> left;
    wmma::fragment<wmma::matrix_b, 16, 16, 16, half, wmma::row_major> right;
    wmma::fragment<wmma::accumulator, 16, 16, 16, float> result;
    wmma::load_matrix_sync(left, a, 16);
    wmma::load_matrix_sync(right, b, 16);
    wmma::fill_fragment(result, 0.f);
    wmma::mma_sync(result, left, right, result);
    wmma::store_matrix_sync(scores + base, result, 16, wmma::mem_row_major);
}
