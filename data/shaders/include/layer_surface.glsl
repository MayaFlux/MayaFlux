#ifndef MF_LAYER_SURFACE_GLSL
#define MF_LAYER_SURFACE_GLSL

/**
 * The surface of an imported material, as IO::Detail::make_layer_table lays it
 * out. A table with another number of images or values is a caller's own, and
 * its colour is left as sampled.
 */

#include "layer_table.glsl"

/** The coordinates of each map, from include/map_uvs.glsl. */
layout(location = 9) in vec4 in_map_uv0;
layout(location = 10) in vec4 in_map_uv1;
layout(location = 11) in vec4 in_map_uv2;

#define SURFACE_IMAGE_COUNT 6u
#define SURFACE_VALUE_COUNT 16u
/** The normal scale, occlusion strength and whether unlit. */
#define SURFACE_SHADING 15u

#define SURFACE_ALPHA_MASK 1u
#define SURFACE_ALPHA_BLEND 2u

bool layer_holds_surface()
{
    uvec4 header = layer_records().layer_header;
    return header.y == SURFACE_IMAGE_COUNT && header.z == SURFACE_VALUE_COUNT;
}

#define SURFACE_BASE 0u
#define SURFACE_NORMAL 1u
#define SURFACE_METALNESS 2u
#define SURFACE_ROUGHNESS_MAP 3u
#define SURFACE_EMISSIVE 4u
#define SURFACE_OCCLUSION 5u

#define SURFACE_WRAP_REPEAT 0u
#define SURFACE_WRAP_CLAMP 1u
#define SURFACE_WRAP_MIRROR 2u
#define SURFACE_WRAP_DECAL 3u

/** A coordinate under a wrap mode, kept half a texel inside where the image does not repeat. */
float layer_surface_wrap(float at, uint mode, float half_texel)
{
    if (mode == SURFACE_WRAP_MIRROR) {
        at = 1.0 - abs(mod(at, 2.0) - 1.0);
    } else if (mode != SURFACE_WRAP_CLAMP && mode != SURFACE_WRAP_DECAL) {
        return at;
    }
    return clamp(at, half_texel, 1.0 - half_texel);
}

/**
 * Half a texel of the coarsest level the gradients dx and dy read, along an axis
 * of the array a position's image is in.
 */
float layer_surface_half_texel(uint entry, uint position, int axis, vec2 dx, vec2 dy)
{
    uint array = layer_reference(entry, position) >> 24u;
    ivec3 size = ivec3(1);
    switch (array) {
    case 0u:
        size = textureSize(layer_array0, 0);
        break;
    case 1u:
        size = textureSize(layer_array1, 0);
        break;
    case 2u:
        size = textureSize(layer_array2, 0);
        break;
    case 3u:
        size = textureSize(layer_array3, 0);
        break;
    case 4u:
        size = textureSize(layer_array4, 0);
        break;
    case 5u:
        size = textureSize(layer_array5, 0);
        break;
    case 6u:
        size = textureSize(layer_array6, 0);
        break;
    default:
        size = textureSize(layer_array7, 0);
        break;
    }
    vec2 extent = vec2(size.xy);
    float footprint = max(length(dx * extent), length(dy * extent));
    float texel = exp2(ceil(log2(max(footprint, 1.0))));
    return 0.5 * min(texel, float(size[axis])) / float(size[axis]);
}

/** The further UV set a position of an asset's entry names, zero for the first. */
uint layer_surface_set(uint entry, uint position)
{
    return uint(layer_value(entry, 4u + 2u * position).w) / 4u;
}

mat2 layer_surface_uv_matrix(vec4 columns)
{
    return mat2(columns.xy, columns.zw);
}

vec2 layer_surface_map_uv(uint position)
{
    vec4 pair = position < 2u ? in_map_uv0 : (position < 4u ? in_map_uv1 : in_map_uv2);
    return position % 2u == 0u ? pair.xy : pair.zw;
}

/**
 * The image of an entry's position at uv, or at the further UV set it names, under that position's UV transform and
 * wrap modes. An absent image, and the outside of a decal, sample as one. A
 * caller's own table is sampled as layer_sample() does.
 */
vec4 layer_surface_sample(uint entry, uint position, vec2 uv, vec2 dx, vec2 dy)
{
    if (!layer_holds_surface() || !layer_present(entry, position)) {
        return layer_sample(entry, position, uv, dx, dy);
    }

    vec4 columns = layer_value(entry, 3u + 2u * position);
    vec4 sampling = layer_value(entry, 4u + 2u * position);
    if (layer_surface_set(entry, position) > 0u) {
        uv = layer_surface_map_uv(position);
        dx = dFdx(uv);
        dy = dFdy(uv);
    }

    mat2 linear = layer_surface_uv_matrix(columns);
    vec2 at = linear * uv + sampling.xy;
    uint wraps = uint(sampling.z);
    uvec2 mode = uvec2(wraps % 4u, wraps / 4u);
    bool outside_u = mode.x == SURFACE_WRAP_DECAL && (at.x < 0.0 || at.x > 1.0);
    bool outside_v = mode.y == SURFACE_WRAP_DECAL && (at.y < 0.0 || at.y > 1.0);
    if (outside_u || outside_v) {
        return vec4(1.0);
    }
    vec2 gx = linear * dx;
    vec2 gy = linear * dy;
    at.x = layer_surface_wrap(at.x, mode.x, layer_surface_half_texel(entry, position, 0, gx, gy));
    at.y = layer_surface_wrap(at.y, mode.y, layer_surface_half_texel(entry, position, 1, gx, gy));

    return layer_sample(entry, position, at, gx, gy);
}

/** A colour times the entry's base colour factor. */
vec4 layer_surface_factor(uint entry, vec4 color)
{
    return layer_holds_surface() ? color * layer_value(entry, 0u) : color;
}

/**
 * A colour with the entry's base colour factor and alpha mode applied. Discards
 * below the entry's cutoff when masked, and below plain_cutoff for a caller's
 * own table.
 */
vec4 layer_surface_color(uint entry, vec4 color, float plain_cutoff)
{
    if (!layer_holds_surface()) {
        if (color.a < plain_cutoff) {
            discard;
        }
        return color;
    }

    vec4 surface = color * layer_value(entry, 0u);
    uint mode = uint(layer_value(entry, 2u).z);
    if (mode == SURFACE_ALPHA_BLEND) {
        return surface;
    }
    if (mode == SURFACE_ALPHA_MASK && surface.a < layer_value(entry, 1u).w) {
        discard;
    }
    return vec4(surface.rgb, 1.0);
}

/** Whether an entry's surface shows its colour as it is, under any light. */
bool layer_surface_unlit(uint entry)
{
    return layer_holds_surface() && layer_value(entry, SURFACE_SHADING).z > 0.5;
}

/** The light an entry's surface gives off at uv, none for a caller's own table. */
vec3 layer_surface_emission(uint entry, vec2 uv, vec2 dx, vec2 dy)
{
    if (!layer_holds_surface()) {
        return vec3(0.0);
    }
    vec3 emission = layer_value(entry, 1u).rgb;
    if (layer_present(entry, SURFACE_EMISSIVE)) {
        emission *= layer_surface_sample(entry, SURFACE_EMISSIVE, uv, dx, dy).rgb;
    }
    return emission;
}

/**
 * The share of light an entry's surface stops at uv: all or none for an opaque
 * or masked one, its alpha for a blending one. Never discards.
 */
float layer_surface_opacity(uint entry, vec2 uv, vec2 dx, vec2 dy)
{
    if (!layer_holds_surface()) {
        return 1.0;
    }

    float alpha = layer_present(entry, 0u) ? layer_surface_sample(entry, 0u, uv, dx, dy).a : 1.0;
    alpha *= layer_value(entry, 0u).a;
    uint mode = uint(layer_value(entry, 2u).z);
    if (mode == SURFACE_ALPHA_BLEND) {
        return alpha >= 0.99 ? 1.0 : alpha;
    }
    return mode == SURFACE_ALPHA_MASK && alpha < layer_value(entry, 1u).w ? 0.0 : 1.0;
}

/**
 * Whether a texel of a shadow map keeps a fragment of an entry's surface. A
 * blending surface keeps that share of its texels, so a filtered lookup finds it
 * casting a shadow as strong as it is opaque. surface tells overlapping surfaces
 * apart, so that each keeps texels of its own.
 */
bool layer_surface_casts(uint entry, vec2 uv, vec2 dx, vec2 dy, vec2 fragment, uint surface)
{
    vec2 at = fragment + 5.588238 * float(surface);
    float threshold = fract(52.9829189 * fract(dot(at, vec2(0.06711056, 0.00583715))));
    return layer_surface_opacity(entry, uv, dx, dy) > threshold;
}

#endif
