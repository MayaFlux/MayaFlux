layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

#include "nn_invocation.glsl"

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer SourceRef {
    float v[];
};

layout(buffer_reference, std430, buffer_reference_align = 4) writeonly buffer ResultRef {
    float v[];
};

#include "nn_half_weights.glsl"

#ifdef WEIGHTS_IN_HALF
#define WeightsRef HalfRef
#define WEIGHT_AT(at) half_at(pc.table, at)
#else
#define WeightsRef SourceRef
#define WEIGHT_AT(at) pc.table.v[at]
#endif

layout(push_constant) uniform PC {
    WeightsRef table;
    SourceRef picks;
    ResultRef dst;
    uint rows;
    uint width;
    uint count;
    uint reserved;
} pc;

/**
 * @brief Writes [width, count]: column i is row picks[i] of a table [rows, width].
 *
 * A pick that names no row gives a column that is not a number.
 */
void main()
{
    const uint idx = invocation_index();
    if (idx >= pc.width * pc.count)
        return;

    const float pick = pc.picks.v[idx % pc.count];
    const bool named = pick >= 0.0 && pick < float(pc.rows);
    pc.dst.v[idx] = named ? WEIGHT_AT(uint(pick) * pc.width + idx / pc.count) : uintBitsToFloat(0x7fc00000u);
}
