#ifdef WEIGHTS_IN_HALF
/** Weights in half precision, two to a word, the earlier in its low bits. */
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer HalfRef {
    uint v[];
};

float half_at(HalfRef weights, uint at)
{
    return unpackHalf2x16(weights.v[at >> 1u])[at & 1u];
}
#endif
