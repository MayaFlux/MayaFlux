#include "mill_config.glsl"

#include "view_eye.glsl"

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
layout(location = 7) in float in_slot_low;
layout(location = 8) in float in_slot_high;

layout(set = 0, binding = 0) uniform RenderTransformBlock {
    mat4 view;
    mat4 projection;
    mat4 geometry;
} pc;

layout(set = 0, binding = 1) readonly buffer ModelMatrices {
    mat4 model[];
} models;

layout(set = 0, binding = 2) readonly buffer SlotIndices {
    uint slot_index[];
} slots;

layout(location = 0) out vec3 out_color;
layout(location = 1) out vec2 out_uv;
layout(location = 2) out vec3 out_normal;
layout(location = 3) flat out uint out_slot;
layout(location = 4) out vec3 out_placed_pos;
layout(location = 6) out vec4 out_tangent;
layout(location = 8) flat out vec4 out_eye;

#ifdef MF_MAP_UVS
layout(set = 0, binding = 14, std430) readonly buffer SlotEntries {
    uint slot_entry[];
};
#endif

void main()
{
    uint slot = MILL_ACTIVE
        ? (uint(in_slot_low + 0.5) | (uint(in_slot_high + 0.5) << 16u))
        : slots.slot_index[gl_VertexIndex];
    mat4 slot_transform = models.model[slot];
    mat4 placed_transform = pc.geometry * slot_transform;
    mat3 normal_mat = transpose(inverse(mat3(placed_transform)));

    vec4 placed = placed_transform * vec4(in_position, 1.0);
    gl_Position = pc.projection * pc.view * placed;
    out_color = in_color;
    out_uv = in_uv;
    out_normal = normalize(normal_mat * in_normal);
    out_tangent = vec4(mat3(placed_transform) * in_tangent.xyz,
        in_tangent.w * sign(determinant(mat3(placed_transform))));
    out_slot = slot;
    out_placed_pos = placed.xyz;
    out_eye = view_eye(pc.view, pc.projection);
#ifdef MF_MAP_UVS
    out_group = in_group;
    write_map_uvs(in_group != 0u ? in_group - 1u : slot_entry[slot], in_uv);
#endif
}
