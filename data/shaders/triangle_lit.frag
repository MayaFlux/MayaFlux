#version 460

#include "include/lighting_influence.glsl"

#include "include/mill_shape.glsl"

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec3 in_placed_pos;

layout(location = 7) in vec3 in_normal;
layout(location = 8) flat in vec4 in_eye;

layout(location = 0) out vec4 out_color;

void main()
{
    float coverage = mill_coverage(in_uv);
    if (coverage <= 0.0) {
        discard;
    }

    float alpha = coverage;
    if (mill_is_ribbon(in_uv)) {
        float edge_softness = 0.1;
        float dist_from_center = abs(mill_surface_uv(in_uv).y - 0.5) * 2.0;
        alpha = 1.0 - smoothstep(1.0 - edge_softness, 1.0, dist_from_center);
    }

    vec3 normal = mill_is_shaped(in_uv) ? vec3(0.0) : in_normal;
    out_color = vec4(influence_shade(in_color, in_placed_pos, normal, in_eye), alpha);
}
