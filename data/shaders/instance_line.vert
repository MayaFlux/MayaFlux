#version 460

#include "include/mill_billboard.glsl"

#include "include/view_eye.glsl"

layout(set = 0, binding = 0) uniform RenderTransformBlock {
    mat4 view;
    mat4 projection;
    mat4 geometry;
} vt;

layout(set = 0, binding = 1) readonly buffer InstanceTransforms {
    mat4 transforms[];
};

struct InstancePayload {
    vec3 tint;
    float scalar;
    uint texture;
    uint pad0;
    uint pad1;
    uint pad2;
};

layout(std430, set = 0, binding = 8) readonly buffer InstancePayloads {
    InstancePayload payloads[];
};

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_color;
layout(location = 2) in float in_thickness;
layout(location = 3) in vec2 in_uv;
layout(location = 4) in vec3 in_normal;
layout(location = 5) in vec4 in_tangent;

layout(location = 0) out vec3 out_color;
layout(location = 1) out float out_thickness;
layout(location = 2) out vec2 out_uv;
layout(location = 3) out vec3 out_placed_pos;
layout(location = 8) flat out vec4 out_eye;

void main()
{
    mat4 instance_transform = transforms[gl_InstanceIndex];
    InstancePayload payload = payloads[gl_InstanceIndex];
    vec4 placed_pos = vt.geometry * (instance_transform * vec4(in_position, 1.0));
    gl_Position = vt.projection * vt.view * placed_pos;
    if (MILL_BILLBOARD) {
        gl_Position = mill_billboard_clip(vt.view, vt.projection,
            vt.geometry * instance_transform, in_position, in_tangent, in_uv, true);
    }
    out_color = in_color * payload.tint;
    out_thickness = in_thickness * payload.scalar;
    out_uv = in_uv;
    out_placed_pos = placed_pos.xyz;
    out_eye = view_eye(vt.view, vt.projection);
}
