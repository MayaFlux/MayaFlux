layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

#include "nn_activation.glsl"

layout(buffer_reference, std430) readonly buffer FloatRef {
    float v[];
};

layout(buffer_reference, std430) buffer ResultRef {
    float v[];
};

#include "nn_half_weights.glsl"

#ifdef WEIGHTS_IN_HALF
#define WeightsRef HalfRef
#define WEIGHT_AT(at) half_at(pc.weights, at)
#else
#define WeightsRef FloatRef
#define WEIGHT_AT(at) pc.weights.v[at]
#endif

layout(push_constant) uniform PC {
    FloatRef src;
    WeightsRef weights;
    FloatRef bias;
    ResultRef dst;
    uint m;
    uint n;
    uint k;
    uint flags;
} pc;

const uint FLAG_BIAS = 1u;
const uint ACT_SHIFT = 2u;
const uint ACT_RELU = 1u;
const uint ACT_SIGMOID = 2u;
const uint ACT_GELU = 3u;

const uint TILE = 64u;
const uint STEP = 16u;
const uint THREADS = 256u;

shared float weight_tile[TILE][STEP + 1u];
shared float source_tile[STEP][TILE];

/**
 * @brief A dense layer over every column of a matrix: dst [m, n] = weights [m, k] times src [k, n], plus a bias per row.
 *
 * Each workgroup of 16 by 16 invocations makes a tile of 64 rows by 64 columns,
 * every invocation four rows and four columns, staging the weights and the
 * source through shared memory sixteen values of k at a time. Rows are output
 * channels and columns are positions, so the same layout as nn_conv1d with a
 * kernel of one, and the same flags: bit 0 adds the bias, bits 2 and 3 pick
 * the output activation (0 none, 1 ReLU, 2 sigmoid, 3 GELU). m, n and k need
 * not be multiples of the tile. The workgroup grid is x over columns, y over rows.
 */
void main()
{
    const uint tx = gl_LocalInvocationID.x;
    const uint ty = gl_LocalInvocationID.y;
    const uint lane = ty * 16u + tx;
    const uint row0 = gl_WorkGroupID.y * TILE;
    const uint col0 = gl_WorkGroupID.x * TILE;

    float acc[4][4];
    for (uint i = 0u; i < 4u; ++i)
        for (uint j = 0u; j < 4u; ++j)
            acc[i][j] = 0.0;

    for (uint k0 = 0u; k0 < pc.k; k0 += STEP) {
        for (uint i = 0u; i < 4u; ++i) {
            const uint at = lane + i * THREADS;

            const uint wr = at / STEP;
            const uint wc = at % STEP;
            const uint row = row0 + wr;
            const uint inner = k0 + wc;
            weight_tile[wr][wc] = (row < pc.m && inner < pc.k) ? WEIGHT_AT(row * pc.k + inner) : 0.0;

            const uint sr = at / TILE;
            const uint sc = at % TILE;
            const uint depth = k0 + sr;
            const uint col = col0 + sc;
            source_tile[sr][sc] = (depth < pc.k && col < pc.n) ? pc.src.v[depth * pc.n + col] : 0.0;
        }
        barrier();

        for (uint kk = 0u; kk < STEP; ++kk) {
            float a[4];
            float b[4];
            for (uint i = 0u; i < 4u; ++i)
                a[i] = weight_tile[ty + 16u * i][kk];
            for (uint j = 0u; j < 4u; ++j)
                b[j] = source_tile[kk][tx + 16u * j];
            for (uint i = 0u; i < 4u; ++i)
                for (uint j = 0u; j < 4u; ++j)
                    acc[i][j] += a[i] * b[j];
        }
        barrier();
    }

    const uint activation = (pc.flags >> ACT_SHIFT) & 3u;
    for (uint i = 0u; i < 4u; ++i) {
        const uint row = row0 + ty + 16u * i;
        if (row >= pc.m)
            continue;
        const float offset = (pc.flags & FLAG_BIAS) != 0u ? pc.bias.v[row] : 0.0;
        for (uint j = 0u; j < 4u; ++j) {
            const uint col = col0 + tx + 16u * j;
            if (col >= pc.n)
                continue;
            float value = acc[i][j] + offset;
            if (activation == ACT_RELU)
                value = max(value, 0.0);
            else if (activation == ACT_SIGMOID)
                value = 1.0 / (1.0 + exp(-value));
            else if (activation == ACT_GELU)
                value = gelu(value);
            pc.dst.v[row * pc.n + col] = value;
        }
    }
}
