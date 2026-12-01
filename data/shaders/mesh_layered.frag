#version 460
#extension GL_GOOGLE_include_directive : enable

#include "include/mill_shape.glsl"
#include "include/layer_surface.glsl"

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;

layout(set = 0, binding = 14, std430) readonly buffer SlotEntries {
    uint slot_entry[];
};

layout(location = 5) flat in uint in_group;

layout(location = 0) out vec4 out_color;

void main()
{
    vec2 sample_uv = mill_surface_uv(in_uv);
    if (mill_is_point(in_uv)) {
        sample_uv = mill_point_coord(in_uv);
    }
    vec2 dx = dFdx(sample_uv);
    vec2 dy = dFdy(sample_uv);

    float coverage = mill_coverage(in_uv);
    if (coverage <= 0.0) {
        discard;
    }

    if (mill_is_wire(in_uv)) {
        out_color = vec4(surface_shown_color(in_color), coverage);
        return;
    }

    uint entry = in_group != 0u ? in_group - 1u : slot_entry[0];
    vec4 sampled = vec4(in_color, 1.0);
    if (layer_present(entry, 0u)) {
        sampled = layer_surface_sample(entry, 0u, sample_uv, dx, dy) * vec4(in_color, 1.0);
    }
    out_color = layer_surface_color(entry, sampled, 0.5);
    if (!layer_surface_unlit(entry)) {
        out_color.rgb += layer_surface_emission(entry, sample_uv, dx, dy);
    }
    out_color.rgb = surface_shown_color(out_color.rgb);
}
