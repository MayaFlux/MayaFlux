#version 460
#extension GL_GOOGLE_include_directive : enable

#include "include/lighting_influence.glsl"

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec3 in_normal;
layout(location = 3) in vec3 in_placed_pos;

layout(set = 0, binding = 2) uniform sampler2D diffuseTex;

layout(location = 8) flat in vec4 in_eye;

layout(location = 0) out vec4 out_color;

void main()
{
    vec4 tex = texture(diffuseTex, in_uv);

    vec3 base = surface_texture_color(tex.rgb);
    out_color = vec4(influence_shade(base, in_placed_pos, in_normal, in_eye), tex.a);
}
