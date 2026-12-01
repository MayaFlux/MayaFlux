#version 460
#extension GL_GOOGLE_include_directive : enable

#include "include/layer_surface.glsl"

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 4) flat in uint in_entry;
layout(location = 5) flat in float in_scalar;

layout(location = 0) out vec4 out_color;

void main()
{
    vec2 dx = dFdx(in_uv);
    vec2 dy = dFdy(in_uv);

    vec4 sampled = layer_surface_sample(in_entry, 0u, in_uv, dx, dy) * vec4(in_color, 1.0);
    out_color = layer_surface_color(in_entry, sampled, 0.5);
    if (!layer_surface_unlit(in_entry)) {
        out_color.rgb += layer_surface_emission(in_entry, in_uv, dx, dy) * in_scalar;
    }
    out_color.rgb = surface_shown_color(out_color.rgb);
}
