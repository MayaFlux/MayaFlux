#version 460
#extension GL_GOOGLE_include_directive : enable

#include "include/layer_surface.glsl"
#include "include/mill_shape.glsl"

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_map_uv;
layout(location = 2) in vec2 in_mill_uv;
layout(location = 4) flat in uint in_entry;
layout(location = 5) flat in float in_scalar;

layout(location = 0) out vec4 out_color;

void main()
{
    float coverage = mill_coverage(in_mill_uv);
    if (!MILL_ACTIVE) {
        coverage = length(gl_PointCoord - vec2(0.5)) <= 0.5 ? 1.0 : 0.0;
    }
    if (mill_is_ribbon(in_mill_uv)) {
        float edge_softness = 0.1;
        float dist_from_center = abs(mill_surface_uv(in_mill_uv).y - 0.5) * 2.0;
        coverage = 1.0 - smoothstep(1.0 - edge_softness, 1.0, dist_from_center);
    }

    vec2 dx = dFdx(in_map_uv);
    vec2 dy = dFdy(in_map_uv);

    vec4 base = vec4(in_color, 1.0);
    if (layer_present(in_entry, 0u)) {
        base *= layer_surface_sample(in_entry, 0u, in_map_uv, dx, dy);
    }
    float opacity = layer_surface_opacity(in_entry, in_map_uv, dx, dy);
    if (coverage <= 0.0 || opacity <= 0.0) {
        discard;
    }
    out_color = layer_surface_color(in_entry, base, 0.0);
    if (!layer_surface_unlit(in_entry)) {
        out_color.rgb += layer_surface_emission(in_entry, in_map_uv, dx, dy) * in_scalar;
    }
    out_color.rgb = surface_shown_color(out_color.rgb);
    out_color.a *= coverage;
}
