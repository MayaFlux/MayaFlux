#version 460

#include "include/glyph_coverage.glsl"
#include "include/mill_shape.glsl"
#include "include/radiometry_tone.glsl"

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec3 in_placed_pos;
layout(location = 3) in float in_weight;
layout(location = 4) in float in_opacity;

layout(set = 0, binding = 1) uniform sampler2D textures[8];

layout(location = 0) out vec4 out_color;

void main()
{
    float coverage = mill_coverage(in_uv);
    if (coverage <= 0.0) {
        discard;
    }

    if (mill_is_wire(in_uv)) {
        out_color = vec4(surface_shown_color(in_color), coverage);
        return;
    }

    vec2 sample_uv = mill_surface_uv(in_uv);
    if (mill_is_point(in_uv)) {
        sample_uv = mill_point_coord(in_uv);
    }

    if (glyph_is_coverage(in_weight)) {
        float glyph_coverage = texture(textures[glyph_slot(in_weight)], sample_uv).r * glyph_alpha(in_weight);
        out_color = vec4(surface_shown_color(in_color), glyph_coverage * coverage);
        return;
    }

    int idx = int(in_weight + 0.5);
    if (idx <= 0) {
        out_color = vec4(surface_shown_color(in_color), coverage * in_opacity);
    } else {
        vec4 tex = texture(textures[idx - 1], sample_uv);
        out_color = vec4(surface_shown_color(in_color * tex.rgb), tex.a * coverage * in_opacity);
    }
}
