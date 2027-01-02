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
    uint batch;
    uint c_in;
    uint h_in;
    uint w_in;
    uint c_out;
    uint h_out;
    uint w_out;
    uint kernel_h;
    uint kernel_w;
    uint stride;
    uint pad;
    uint flags;
    uint dilation;
    uint groups;
    uint stride_w;
    uint pad_w;
    uint dilation_w;
    uint reserved;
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
 * @brief The input value tap k of the window at output position col reads, 0 in the padding.
 *
 * k counts the taps of every input channel, channel after channel, rows of
 * kernel_w, and col the output positions of every batch in turn.
 */
float tap(uint k, uint col)
{
    const uint taps = pc.kernel_h * pc.kernel_w;
    const uint plane = pc.h_out * pc.w_out;
    const uint channel = k / taps;
    const uint at = k % taps;
    const uint position = col % plane;
    const int y = int(position / pc.w_out * pc.stride + (at / pc.kernel_w) * pc.dilation) - int(pc.pad);
    const int x = int(position % pc.w_out * pc.stride_w + (at % pc.kernel_w) * pc.dilation_w) - int(pc.pad_w);
    if (y < 0 || x < 0 || y >= int(pc.h_in) || x >= int(pc.w_in))
        return 0.0;
    return pc.src.v[((col / plane * pc.c_in + channel) * pc.h_in + uint(y)) * pc.w_in + uint(x)];
}

/**
 * @brief The convolution of nn_conv2d with one group, as tiles of a matrix product.
 *
 * Output channels are rows, output positions columns, and the taps of every
 * input channel the inner dimension, so a workgroup of 16 by 16 invocations
 * makes a tile of 64 channels by 64 positions through shared memory, as
 * nn_linear does, reading each input value from its place in the image. The
 * workgroup grid is x over positions and y over channels.
 */
void main()
{
    const uint tx = gl_LocalInvocationID.x;
    const uint ty = gl_LocalInvocationID.y;
    const uint lane = ty * 16u + tx;
    const uint row0 = gl_WorkGroupID.y * TILE;
    const uint col0 = gl_WorkGroupID.x * TILE;

    const uint inner_extent = pc.c_in * pc.kernel_h * pc.kernel_w;
    const uint columns = pc.batch * pc.h_out * pc.w_out;

    float acc[4][4];
    for (uint i = 0u; i < 4u; ++i)
        for (uint j = 0u; j < 4u; ++j)
            acc[i][j] = 0.0;

    for (uint k0 = 0u; k0 < inner_extent; k0 += STEP) {
        for (uint i = 0u; i < 4u; ++i) {
            const uint at = lane + i * THREADS;

            const uint wr = at / STEP;
            const uint wc = at % STEP;
            const uint row = row0 + wr;
            const uint inner = k0 + wc;
            weight_tile[wr][wc] = (row < pc.c_out && inner < inner_extent) ? WEIGHT_AT(row * inner_extent + inner) : 0.0;

            const uint sr = at / TILE;
            const uint sc = at % TILE;
            const uint depth = k0 + sr;
            const uint col = col0 + sc;
            source_tile[sr][sc] = (depth < inner_extent && col < columns) ? tap(depth, col) : 0.0;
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

    const uint plane = pc.h_out * pc.w_out;
    const uint activation = (pc.flags >> ACT_SHIFT) & 3u;
    for (uint i = 0u; i < 4u; ++i) {
        const uint row = row0 + ty + 16u * i;
        if (row >= pc.c_out)
            continue;
        const float offset = (pc.flags & FLAG_BIAS) != 0u ? pc.bias.v[row] : 0.0;
        for (uint j = 0u; j < 4u; ++j) {
            const uint col = col0 + tx + 16u * j;
            if (col >= columns)
                continue;
            float value = acc[i][j] + offset;
            if (activation == ACT_RELU)
                value = max(value, 0.0);
            else if (activation == ACT_SIGMOID)
                value = 1.0 / (1.0 + exp(-value));
            else if (activation == ACT_GELU)
                value = gelu(value);
            pc.dst.v[(col / plane * pc.c_out + row) * plane + col % plane] = value;
        }
    }
}
