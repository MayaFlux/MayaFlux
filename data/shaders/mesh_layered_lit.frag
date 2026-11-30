#version 460
#extension GL_GOOGLE_include_directive : enable

#include "include/lighting_influence.glsl"

#include "include/mill_shape.glsl"
#include "include/layer_surface_lit.glsl"

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec3 in_world_pos;

layout(set = 0, binding = 14, std430) readonly buffer SlotEntries {
    uint slot_entry[];
};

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

    uint entry = slot_entry[0];
    vec4 base = vec4(in_color, coverage);
    if (!mill_is_wire(in_uv)) {
        if (layer_present(entry, 0u)) {
            base = layer_surface_sample(entry, 0u, sample_uv, dx, dy);
            if (MILL_ACTIVE) {
                base.rgb *= in_color;
                if (!mill_is_point(in_uv)) {
                    float edge_softness = 0.1;
                    float dist_from_center = abs(in_uv.y - 0.5) * 2.0;
                    base.a *= 1.0 - smoothstep(1.0 - edge_softness, 1.0, dist_from_center);
                }
            }
        }
        base = MILL_ACTIVE ? layer_surface_factor(entry, base) : layer_surface_color(entry, base, 0.0);
    }

    if (MILL_ACTIVE || mill_is_wire(in_uv)) {
        vec3 normal = MILL_ACTIVE ? vec3(0.0) : in_normal;
        out_color = vec4(influence_shade(base.rgb, in_world_pos, normal, in_eye), base.a);
        return;
    }
    SurfaceFragment surface = layer_surface_fragment(
        entry, base.rgb, sample_uv, dx, dy, in_normal, in_tangent);
    out_color = vec4(influence_shade_surface(surface.response, in_world_pos, surface.normal, in_eye,
                         surface.emissive, surface.occlusion),
        base.a);
}
