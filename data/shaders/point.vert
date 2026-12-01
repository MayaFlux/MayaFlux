#version 460

#include "include/view_eye.glsl"

layout(set = 0, binding = 0) uniform RenderTransformBlock {
    mat4 view;
    mat4 projection;
    mat4 geometry;
} transform;

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inColor;
layout(location = 2) in float inSize;
layout(location = 3) in vec2 inUV;

layout(location = 0) out vec3 out_color;
layout(location = 1) out vec3 out_position;
layout(location = 2) out vec2 out_uv;
layout(location = 3) out float out_weight;
layout(location = 8) flat out vec4 out_eye;

void main()
{
    vec4 placed_pos = transform.geometry * vec4(inPosition, 1.0);
    gl_Position = transform.projection * transform.view * placed_pos;
    gl_PointSize = inSize;
    out_color = inColor;
    out_position = placed_pos.xyz;
    out_uv = inUV;
    out_weight = inSize;
    out_eye = view_eye(transform.view, transform.projection);
}
