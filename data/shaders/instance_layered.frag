#version 460
#extension GL_GOOGLE_include_directive : enable

#include "include/layer_table.glsl"

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 4) flat in uint in_entry;

layout(location = 0) out vec4 out_color;

void main()
{
    vec2 dx = dFdx(in_uv);
    vec2 dy = dFdy(in_uv);

    vec4 sampled = layer_sample(in_entry, 0u, in_uv, dx, dy) * vec4(in_color, 1.0);
    if (sampled.a < 0.5) {
        discard;
    }
    out_color = sampled;
}
