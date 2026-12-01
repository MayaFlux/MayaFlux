#version 460
#extension GL_GOOGLE_include_directive : enable

#define MF_SURFACE_LAYERS
#include "include/lighting_influence.glsl"

#include "include/mill_shape.glsl"
#include "include/layer_surface_lit.glsl"

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec3 in_placed_pos;

layout(set = 0, binding = 14, std430) readonly buffer SlotEntries {
    uint slot_entry[];
};

layout(location = 5) flat in uint in_group;

layout(location = 6) in vec4 in_tangent;
layout(location = 7) in vec3 in_normal;
layout(location = 8) flat in vec4 in_eye;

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
        vec3 wire = layer_surface_unlit((in_group != 0u ? in_group - 1u : slot_entry[0]))
            ? surface_shown_color(in_color)
            : influence_shade(in_color, in_placed_pos, vec3(0.0), in_eye);
        out_color = vec4(wire, coverage);
        return;
    }

    surface_whole_triangle = !mill_is_shaped(in_uv);

    uint entry = in_group != 0u ? in_group - 1u : slot_entry[0];
    vec4 base = vec4(in_color, coverage);
    if (layer_present(entry, 0u)) {
        base = layer_surface_sample(entry, 0u, sample_uv, dx, dy) * vec4(in_color, 1.0);
    }
    if (layer_surface_skipped(entry)) {
        discard;
    }
    base = layer_surface_color(entry, base, 0.0);
    if (layer_surface_unlit(entry)) {
        out_color = vec4(surface_shown_color(base.rgb), base.a);
        return;
    }

    SurfaceFragment surface = layer_surface_fragment(
        entry, base.rgb, sample_uv, dx, dy, in_normal, in_tangent, in_placed_pos, in_eye);
    surface.emissive += layer_surface_transmitted(entry, sample_uv, dx, dy, in_placed_pos, in_eye, surface);
    out_color = vec4(influence_shade_surface(surface.response, in_placed_pos, surface.normal, in_eye,
                         surface.emissive, surface.occlusion),
        base.a);
}
