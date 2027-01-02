layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

#include "nn_activation.glsl"
#include "nn_invocation.glsl"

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

/**
 * @brief Strided two dimensional convolution over [batch, c_in, h_in, w_in] into [batch, c_out, h_out, w_out].
 *
 * weights are [c_out, c_in / groups, kernel_h, kernel_w]. The input is zero
 * padded by pad above and below and by pad_w at the sides, and tap (ky, kx)
 * reads dilation * ky rows and dilation_w * kx columns past the window start.
 * Windows advance by stride rows and stride_w columns.
 * Each output channel reads only the input channels of its own group, so
 * groups = c_in = c_out is a depthwise convolution. flags: bit 0 adds bias,
 * bits 2 and 3 pick the output activation (0 none, 1 ReLU, 2 sigmoid,
 * 3 GELU). Invocations are numbered along x and then y.
 */
void main()
{
    const uint idx = invocation_index();
    if (idx >= pc.batch * pc.c_out * pc.h_out * pc.w_out)
        return;

    const uint xo = idx % pc.w_out;
    const uint yo = (idx / pc.w_out) % pc.h_out;
    const uint co = (idx / (pc.w_out * pc.h_out)) % pc.c_out;
    const uint n = idx / (pc.w_out * pc.h_out * pc.c_out);

    const uint groups = max(pc.groups, 1u);
    const uint c_in_group = pc.c_in / groups;
    const uint c_out_group = pc.c_out / groups;
    const uint first_in = (co / c_out_group) * c_in_group;

    float acc = 0.0;
    if ((pc.flags & FLAG_BIAS) != 0u)
        acc = pc.bias.v[co];

    const int y0 = int(yo * pc.stride) - int(pc.pad);
    const int x0 = int(xo * pc.stride_w) - int(pc.pad_w);

    for (uint ci = 0u; ci < c_in_group; ++ci) {
        const uint x_base = (n * pc.c_in + first_in + ci) * pc.h_in * pc.w_in;
        const uint w_base = (co * c_in_group + ci) * pc.kernel_h * pc.kernel_w;
        for (uint ky = 0u; ky < pc.kernel_h; ++ky) {
            const int yi = y0 + int(ky * pc.dilation);
            if (yi < 0 || yi >= int(pc.h_in))
                continue;
            for (uint kx = 0u; kx < pc.kernel_w; ++kx) {
                const int xi = x0 + int(kx * pc.dilation_w);
                if (xi < 0 || xi >= int(pc.w_in))
                    continue;
                acc += WEIGHT_AT(w_base + ky * pc.kernel_w + kx) * pc.src.v[x_base + uint(yi) * pc.w_in + uint(xi)];
            }
        }
    }

    const uint activation = (pc.flags >> ACT_SHIFT) & 3u;
    if (activation == ACT_RELU)
        acc = max(acc, 0.0);
    else if (activation == ACT_SIGMOID)
        acc = 1.0 / (1.0 + exp(-acc));
    else if (activation == ACT_GELU)
        acc = gelu(acc);

    pc.dst.v[idx] = acc;
}
