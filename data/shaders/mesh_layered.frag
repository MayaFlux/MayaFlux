#version 460
#extension GL_GOOGLE_include_directive : enable

#include "include/mill_shape.glsl"
#include "include/layer_surface.glsl"

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;

layout(set = 0, binding = 14, std430) readonly buffer SlotEntries {
    uint slot_entry[];
};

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
        out_color = vec4(in_color, coverage);
        return;
    }

    uint entry = slot_entry[0];
    vec4 sampled = vec4(MILL_ACTIVE ? vec3(1.0) : in_color, 1.0);
    if (layer_present(entry, 0u)) {
        sampled = layer_surface_sample(entry, 0u, sample_uv, dx, dy);
    }

    if (MILL_ACTIVE) {
        sampled = layer_surface_factor(entry, sampled);
        float alpha = sampled.a;
        if (!mill_is_point(in_uv)) {
            float edge_softness = 0.1;
            float dist_from_center = abs(in_uv.y - 0.5) * 2.0;
            alpha *= 1.0 - smoothstep(1.0 - edge_softness, 1.0, dist_from_center);
        }
        out_color = vec4(in_color * sampled.rgb, alpha);
        return;
    }

    out_color = layer_surface_color(entry, sampled, 0.5);
}
