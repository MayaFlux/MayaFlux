#version 460
#extension GL_GOOGLE_include_directive : enable

#define MF_SURFACE_LAYERS
#include "include/lighting_influence.glsl"
#include "include/layer_surface_lit.glsl"
#include "include/mill_marker.glsl"

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec3 in_normal;
layout(location = 3) in vec3 in_placed_pos;
layout(location = 4) flat in uint in_entry;

layout(location = 5) flat in float in_scalar;
layout(location = 6) in vec4 in_tangent;
layout(location = 8) flat in vec4 in_eye;

layout(location = 0) out vec4 out_color;

void main()
{
    vec2 dx = dFdx(in_uv);
    vec2 dy = dFdy(in_uv);

    surface_whole_triangle = !mill_is_shaped(in_uv);

    vec4 base = layer_surface_sample(in_entry, 0u, in_uv, dx, dy) * vec4(in_color, 1.0);
    if (layer_surface_skipped(in_entry)) {
        discard;
    }
    base = layer_surface_color(in_entry, base, 0.0);
    if (layer_surface_unlit(in_entry)) {
        out_color = vec4(surface_shown_color(base.rgb), base.a);
        return;
    }

    SurfaceFragment surface = layer_surface_fragment(in_entry, base.rgb, in_uv, dx, dy, in_normal, in_tangent, in_placed_pos, in_eye);
    surface.emissive *= in_scalar;
    surface.emissive += layer_surface_transmitted(in_entry, in_uv, dx, dy, in_placed_pos, in_eye, surface);
    out_color = vec4(influence_shade_surface(surface.response, in_placed_pos, surface.normal, in_eye,
                         surface.emissive, surface.occlusion),
        base.a);
}
