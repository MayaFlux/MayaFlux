#include "view_eye.glsl"
#include "series_pull.glsl"

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_color;
layout(location = 2) in float in_weight;
layout(location = 3) in vec2 in_uv;
layout(location = 4) in vec3 in_normal;
layout(location = 5) in vec4 in_tangent;
#ifdef MF_MAP_UVS
/** One more than the material of the vertex's group, zero where the slot's own entry draws it. */
layout(location = 6) in uint in_group;
layout(location = 5) flat out uint out_group;
#endif

layout(set = 0, binding = 0) uniform RenderTransformBlock {
    mat4 view;
    mat4 projection;
    mat4 geometry;
} pc;

layout(constant_id = 7) const float DEPTH_OFFSET = 0.0;

layout(location = 0) out vec3 out_color;
layout(location = 1) out vec2 out_uv;
layout(location = 2) out vec3 out_placed_pos;
layout(location = 6) out vec4 out_tangent;
layout(location = 7) out vec3 out_normal;
layout(location = 8) flat out vec4 out_eye;

#ifdef MF_MAP_UVS
layout(set = 0, binding = 14, std430) readonly buffer SlotEntries {
    uint slot_entry[];
};
#endif

void main()
{
    const bool pulled = series_pulls() && in_tangent.w == -1.0;
    const vec3 source_position = pulled ? series_vertex_position(in_tangent) : in_position;
    vec4 placed_pos = pc.geometry * vec4(source_position, 1.0);
    gl_Position = pc.projection * pc.view * placed_pos;
    gl_Position.z += DEPTH_OFFSET * gl_Position.w;
    out_color = in_color;
    out_uv = in_uv;
    out_placed_pos = placed_pos.xyz;
    out_normal = transpose(inverse(mat3(pc.geometry))) * in_normal;
    out_tangent = vec4(mat3(pc.geometry) * in_tangent.xyz,
        in_tangent.w * sign(determinant(mat3(pc.geometry))));
    out_eye = view_eye(pc.view, pc.projection);
#ifdef MF_MAP_UVS
    out_group = in_group;
    write_map_uvs(in_group != 0u ? in_group - 1u : slot_entry[0], in_uv);
#endif
}
