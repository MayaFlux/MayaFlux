#version 460
#extension GL_GOOGLE_include_directive : enable

#include "include/map_uvs.glsl"
#include "include/mill_billboard.glsl"

/**
 * Points and lines instanced over a layer table. The vertex's own coordinates
 * are the last set published, since the mill replaces the attribute.
 */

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
layout(location = 2) in float in_size;
layout(location = 3) in vec2 in_uv;
layout(location = 4) in vec3 in_normal;
layout(location = 5) in vec4 in_tangent;

layout(location = 0) out vec3 out_color;
layout(location = 1) out vec2 out_map_uv;
layout(location = 2) out vec2 out_mill_uv;
layout(location = 4) flat out uint out_entry;
layout(location = 5) flat out float out_scalar;

void main()
{
    mat4 instance_transform = transforms[gl_InstanceIndex];
    InstancePayload payload = payloads[gl_InstanceIndex];
    mat4 placed_transform = vt.geometry * instance_transform;
    gl_Position = vt.projection * vt.view * (placed_transform * vec4(in_position, 1.0));
    if (MILL_BILLBOARD) {
        gl_Position = mill_billboard_clip(vt.view, vt.projection,
            placed_transform, in_position, in_tangent, in_uv, mill_is_ribbon(in_uv));
    }
    gl_PointSize = in_size * payload.scalar;
    out_color = in_color * payload.tint;
    uint vertex = uint(gl_VertexIndex);
    if (MILL_ACTIVE) {
        vertex = mill_source[gl_VertexIndex];
    }
    vec2 own = map_uv_at(extra_uv_header.x, vertex, in_uv);
    out_map_uv = own;
    out_mill_uv = in_uv;
    out_entry = payload.texture;
    out_scalar = payload.scalar;
    write_map_uvs(payload.texture, own);
}
