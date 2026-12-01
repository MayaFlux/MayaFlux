#include "view_eye.glsl"
#include "mill_billboard.glsl"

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
    uint joint_count;
    uint target_count;
    uint vertex_count;
};

layout(std430, set = 0, binding = 8) readonly buffer InstancePayloads {
    InstancePayload payloads[];
};

/**
 * How the joints blend, linear, as dual quaternions or both, then where each
 * vertex's influences start, with one more for where the last end, then a joint
 * and the bits of its weight for each influence, then for both the bits of each
 * vertex's share of the second. For both, an instance's palette holds the
 * matrices and then the same joints packed.
 */
layout(std430, set = 0, binding = 9) readonly buffer SkinInfluences {
    uint skin_words[];
};

layout(std430, set = 0, binding = 10) readonly buffer MorphDeltas {
    float deltas[];
};

layout(std430, set = 0, binding = 11) readonly buffer SkinPalettes {
    mat4 palettes[];
};

layout(std430, set = 0, binding = 12) readonly buffer MorphWeights {
    float morph_weights[];
};

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_color;
layout(location = 2) in float in_weight;
layout(location = 3) in vec2 in_uv;
layout(location = 4) in vec3 in_normal;
layout(location = 5) in vec4 in_tangent;
#ifdef MF_MAP_UVS
/** One more than the material of the vertex's group, zero where the instance's entry draws it. */
layout(location = 6) in uint in_group;
#endif

layout(location = 0) out vec3 out_color;
layout(location = 1) out vec2 out_uv;
layout(location = 2) out vec3 out_normal;
layout(location = 3) out vec3 out_placed_pos;
layout(location = 4) flat out uint out_texture;
layout(location = 5) flat out float out_scalar;
layout(location = 6) out vec4 out_tangent;

#ifndef MF_MAP_UVS_GLSL
/** The source vertex of each milled vertex. Read only while milling. */
layout(set = 0, binding = 24, std430) readonly buffer MillSources {
    uint mill_source[];
};
#endif

/** A matrix summing the matrices of a vertex's joints, with the identity for the weight left over. */
mat4 skin_linear(uint first_word, uint begin, uint end, uint palette_base)
{
    mat4 skin = mat4(0.0);
    float total = 0.0;
    for (uint i = begin; i < end; ++i) {
        float weight = uintBitsToFloat(skin_words[first_word + 2u * i + 1u]);
        skin += weight * palettes[palette_base + skin_words[first_word + 2u * i]];
        total += weight;
    }
    return skin + (1.0 - total) * mat4(1.0);
}

/**
 * The same blend of joints packed as Kinesis::rotation_stretch_factors packs
 * them: their stretches summed, then their rotations and translations as dual
 * quaternions.
 */
mat4 skin_dual_quaternion(uint first_word, uint begin, uint end, uint palette_base)
{
    mat3 stretch = mat3(0.0);
    vec4 real = vec4(0.0);
    vec4 dual = vec4(0.0);
    float total = 0.0;
    for (uint i = begin; i < end; ++i) {
        float weight = uintBitsToFloat(skin_words[first_word + 2u * i + 1u]);
        mat4 joint = palettes[palette_base + skin_words[first_word + 2u * i]];
        stretch += weight * mat3(joint);
        vec3 t = vec3(joint[0].w, joint[1].w, joint[2].w);
        vec4 q = joint[3];
        vec4 half_turn = 0.5 * vec4(t * q.w + cross(t, q.xyz), -dot(t, q.xyz));
        float turned = dot(real, q) < 0.0 ? -weight : weight;
        real += turned * q;
        dual += turned * half_turn;
        total += weight;
    }
    float leftover = 1.0 - total;
    stretch += leftover * mat3(1.0);
    real.w += real.w < 0.0 ? -leftover : leftover;

    float length_squared = dot(real, real);
    float inverse_length = length_squared > 0.0 ? inversesqrt(length_squared) : 1.0;
    vec4 r = real * inverse_length;
    vec4 d = dual * inverse_length;
    vec3 translation = 2.0 * (r.w * d.xyz - d.w * r.xyz + cross(r.xyz, d.xyz));

    mat3 rotation = mat3(
        1.0 - 2.0 * (r.y * r.y + r.z * r.z), 2.0 * (r.x * r.y + r.z * r.w), 2.0 * (r.x * r.z - r.y * r.w),
        2.0 * (r.x * r.y - r.z * r.w), 1.0 - 2.0 * (r.x * r.x + r.z * r.z), 2.0 * (r.y * r.z + r.x * r.w),
        2.0 * (r.x * r.z + r.y * r.w), 2.0 * (r.y * r.z - r.x * r.w), 1.0 - 2.0 * (r.x * r.x + r.y * r.y));
    mat4 blended = mat4(rotation * stretch);
    blended[3] = vec4(translation, 1.0);
    return blended;
}

vec3 delta_at(uint base)
{
    return vec3(deltas[base], deltas[base + 1], deltas[base + 2]);
}
layout(location = 8) flat out vec4 out_eye;

void main()
{
    InstancePayload payload = payloads[gl_InstanceIndex];

    vec3 position = in_position;
    vec3 normal = in_normal;
    vec3 tangent = in_tangent.xyz;

    uint vertex = uint(gl_VertexIndex);
    if (MILL_ACTIVE) {
        vertex = mill_source[gl_VertexIndex];
    }

    for (uint t = 0; t < payload.target_count; ++t) {
        float weight = morph_weights[gl_InstanceIndex * payload.target_count + t];
        uint base = (t * payload.vertex_count + vertex) * 9;
        position += weight * delta_at(base);
        normal += weight * delta_at(base + 3);
    }

    if (payload.joint_count > 0) {
        uint first_word = payload.vertex_count + 2u;
        uint begin = skin_words[1u + vertex];
        uint end = skin_words[2u + vertex];
        bool mixed = skin_words[0] == 2u;
        uint palette_base = gl_InstanceIndex * payload.joint_count * (mixed ? 2u : 1u);
        mat4 skin;
        if (mixed) {
            uint share_word = first_word + 2u * skin_words[1u + payload.vertex_count] + vertex;
            mat4 summed = skin_linear(first_word, begin, end, palette_base);
            mat4 turned = skin_dual_quaternion(first_word, begin, end, palette_base + payload.joint_count);
            skin = summed + (turned - summed) * uintBitsToFloat(skin_words[share_word]);
        } else {
            skin = skin_words[0] != 0u
                ? skin_dual_quaternion(first_word, begin, end, palette_base)
                : skin_linear(first_word, begin, end, palette_base);
        }
        position = (skin * vec4(position, 1.0)).xyz;
        mat3 linear = mat3(skin);
        normal = mat3(cross(linear[1], linear[2]), cross(linear[2], linear[0]), cross(linear[0], linear[1])) * normal;
        if (!(MILL_BILLBOARD && mill_is_point(in_uv))) {
            tangent = linear * tangent;
        }
    }

    mat4 placed_transform = vt.geometry * transforms[gl_InstanceIndex];
    mat3 normal_mat = transpose(inverse(mat3(placed_transform)));
    vec4 placed_pos = placed_transform * vec4(position, 1.0);
    gl_Position = vt.projection * vt.view * placed_pos;
    if (MILL_BILLBOARD) {
        gl_Position = mill_billboard_clip(vt.view, vt.projection,
            placed_transform, position, in_tangent, in_uv, false);
    }
    out_color = in_color * payload.tint;
    out_texture = payload.texture;
    out_scalar = payload.scalar;
    out_uv = in_uv;
    out_normal = normalize(normal_mat * normal);
    out_placed_pos = placed_pos.xyz;
    out_tangent = vec4(mat3(placed_transform) * tangent,
        in_tangent.w * sign(determinant(mat3(placed_transform))));
    out_eye = view_eye(vt.view, vt.projection);
#ifdef MF_MAP_UVS
    out_texture = in_group != 0u ? in_group - 1u : payload.texture;
    write_map_uvs(out_texture, in_uv);
#endif
}
