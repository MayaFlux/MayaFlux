#version 460

#include "include/view_eye.glsl"

layout(set = 0, binding = 0) uniform RenderTransformBlock {
    mat4 view;
    mat4 projection;
    mat4 geometry;
} transform;

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec2 inTexCoord;

layout(location = 0) out vec2 fragTexCoord;
layout(location = 1) out vec3 out_placed_pos;
layout(location = 8) flat out vec4 out_eye;

void main()
{
    vec4 placed_pos = transform.geometry * vec4(inPosition, 1.0);
    gl_Position = transform.projection * transform.view * placed_pos;
    fragTexCoord = inTexCoord;
    out_placed_pos = placed_pos.xyz;
    out_eye = view_eye(transform.view, transform.projection);
}
