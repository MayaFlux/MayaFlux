#ifndef MF_LAYER_SURFACE_GLSL
#define MF_LAYER_SURFACE_GLSL

/**
 * The surface of an imported material, as IO::Detail::make_layer_table lays it
 * out. A table with another number of images or values is a caller's own, and
 * its colour is left as sampled.
 */

#include "layer_table.glsl"

#define SURFACE_IMAGE_COUNT 6u
#define SURFACE_VALUE_COUNT 15u

#define SURFACE_ALPHA_MASK 1u
#define SURFACE_ALPHA_BLEND 2u

bool layer_holds_surface()
{
    uvec4 header = layer_records().layer_header;
    return header.y == SURFACE_IMAGE_COUNT && header.z == SURFACE_VALUE_COUNT;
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

#endif
