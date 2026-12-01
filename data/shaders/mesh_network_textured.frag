#version 460
#extension GL_EXT_nonuniform_qualifier : enable

#include "include/mill_shape.glsl"
#include "include/slot_texture.glsl"
#include "include/radiometry_tone.glsl"

/** Alpha below this discards. Zero for a material that blends. */
layout(constant_id = 15) const float ALPHA_CUTOFF = 0.5;

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec3 in_normal;
layout(location = 3) flat in uint in_slot;

layout(set = 0, binding = 3) uniform sampler2D diffuseTex[];

layout(location = 0) out vec4 out_color;

void main()
{
    float coverage = mill_coverage(in_uv);
    if (coverage <= 0.0)
        discard;

    if (mill_is_wire(in_uv)) {
        out_color = vec4(surface_shown_color(in_color), coverage);
        return;
    }

    if (slot_untextured(diffuseTex[in_slot])) {
        out_color = vec4(surface_shown_color(in_color), 1.0);
        return;
    }

    vec4 sampled = texture(diffuseTex[in_slot], mill_surface_uv(in_uv));
    if (sampled.a < ALPHA_CUTOFF)
        discard;

    out_color = vec4(surface_shown_color(sampled.rgb), sampled.a);
}
