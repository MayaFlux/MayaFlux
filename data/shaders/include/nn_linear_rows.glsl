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

const uint LANES = 64u;
const uint COLUMNS = 4u;

shared vec4 s_partial[LANES];

/**
 * @brief nn_linear for a few columns, such as one token: a workgroup to each row of weights.
 *
 * The same layout, flags and result as nn_linear, for n of 1 to 4. The invocations of a
 * workgroup share out the row, each reading its weights once for every column, and their sums
 * are added up through the subgroups. Rows are numbered along x and then y.
 */
void main()
{
    const uint row = workgroup_index();
    if (row >= pc.m)
        return;

    vec4 sum = vec4(0.0);
    for (uint inner = gl_LocalInvocationID.x; inner < pc.k; inner += LANES) {
        const float weight = WEIGHT_AT(row * pc.k + inner);
        for (uint col = 0u; col < min(pc.n, COLUMNS); ++col)
            sum[col] += weight * pc.src.v[inner * pc.n + col];
    }
    sum = subgroupAdd(sum);
    if (subgroupElect())
        s_partial[gl_SubgroupID] = sum;
    memoryBarrierShared();
    barrier();
    if (gl_LocalInvocationID.x != 0u)
        return;

    vec4 total = vec4(0.0);
    for (uint i = 0u; i < gl_NumSubgroups; ++i)
        total += s_partial[i];
    const float offset = (pc.flags & FLAG_BIAS) != 0u ? pc.bias.v[row] : 0.0;
    const uint activation = (pc.flags >> ACT_SHIFT) & 3u;
    for (uint col = 0u; col < min(pc.n, COLUMNS); ++col) {
        float value = total[col] + offset;
        if (activation == ACT_RELU)
            value = max(value, 0.0);
        else if (activation == ACT_SIGMOID)
            value = 1.0 / (1.0 + exp(-value));
        else if (activation == ACT_GELU)
            value = gelu(value);
        pc.dst.v[row * pc.n + col] = value;
    }
}
