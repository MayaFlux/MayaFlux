#ifndef MF_LAYER_TABLE_GLSL
#define MF_LAYER_TABLE_GLSL

/**
 * The shader side of Buffers::LayerTable. An entry is a list of images and a
 * list of vec4 values; the including shader decides what each one means. An
 * entry past the end reads the last one.
 */

#define LAYER_NONE 0xFFFFFFFFu

layout(set = 0, binding = 13, std430) readonly buffer LayerRecords {
    uvec4 layer_header;
    uvec4 layer_words[];
};

layout(set = 0, binding = 15) uniform sampler2DArray layer_array0;
layout(set = 0, binding = 16) uniform sampler2DArray layer_array1;
layout(set = 0, binding = 17) uniform sampler2DArray layer_array2;
layout(set = 0, binding = 18) uniform sampler2DArray layer_array3;
layout(set = 0, binding = 19) uniform sampler2DArray layer_array4;
layout(set = 0, binding = 20) uniform sampler2DArray layer_array5;
layout(set = 0, binding = 21) uniform sampler2DArray layer_array6;
layout(set = 0, binding = 22) uniform sampler2DArray layer_array7;

uint layer_entry_base(uint entry)
{
    return min(entry, layer_header.x - 1u) * layer_header.w;
}

uint layer_reference(uint entry, uint position)
{
    if (position >= layer_header.y) {
        return LAYER_NONE;
    }
    return layer_words[layer_entry_base(entry) + position / 4u][position % 4u];
}

bool layer_present(uint entry, uint position)
{
    return layer_reference(entry, position) != LAYER_NONE;
}

/** A value of an entry, zero past the last one. */
vec4 layer_value(uint entry, uint index)
{
    if (index >= layer_header.z) {
        return vec4(0.0);
    }
    uint references = (layer_header.y + 3u) / 4u;
    return uintBitsToFloat(layer_words[layer_entry_base(entry) + references + index]);
}

/**
 * The image of an entry at uv, with gradients taken by the caller outside any
 * branch. An absent image samples as one.
 */
vec4 layer_sample(uint entry, uint position, vec2 uv, vec2 dx, vec2 dy)
{
    uint reference = layer_reference(entry, position);
    if (reference == LAYER_NONE) {
        return vec4(1.0);
    }
    vec3 at = vec3(uv, float(reference & 0xFFFFFFu));
    switch (reference >> 24u) {
    case 0u:
        return textureGrad(layer_array0, at, dx, dy);
    case 1u:
        return textureGrad(layer_array1, at, dx, dy);
    case 2u:
        return textureGrad(layer_array2, at, dx, dy);
    case 3u:
        return textureGrad(layer_array3, at, dx, dy);
    case 4u:
        return textureGrad(layer_array4, at, dx, dy);
    case 5u:
        return textureGrad(layer_array5, at, dx, dy);
    case 6u:
        return textureGrad(layer_array6, at, dx, dy);
    default:
        return textureGrad(layer_array7, at, dx, dy);
    }
}

#endif
