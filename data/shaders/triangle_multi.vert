#version 460

#include "include/view_eye.glsl"
#include "include/series_pull.glsl"

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec4 in_color;
layout(location = 2) in float in_weight;
layout(location = 3) in vec2 in_uv;
layout(location = 4) in vec3 in_normal;
layout(location = 5) in vec4 in_tangent;

layout(set = 0, binding = 0) uniform RenderTransformBlock {
    mat4 view;
    mat4 projection;
    mat4 geometry;
} pc;

layout(location = 0) out vec3 out_color;
layout(location = 1) out vec2 out_uv;
layout(location = 2) out vec3 out_placed_pos;
layout(location = 3) out float out_weight;
layout(location = 4) out float out_opacity;
layout(location = 7) out vec3 out_normal;
layout(location = 6) flat out vec4 out_series;
layout(location = 8) flat out vec4 out_eye;

void main()
{
    const bool pulled = series_pulls() && in_tangent.w == -1.0;
    const vec3 source_position = pulled ? series_vertex_position(in_tangent) : in_position;
    vec4 placed_pos = pc.geometry * vec4(source_position, 1.0);
    gl_Position = pc.projection * pc.view * placed_pos;
    out_color = in_color.rgb;
    out_opacity = in_color.a;
    out_uv = in_uv;
    out_series = in_tangent;
    out_placed_pos = placed_pos.xyz;
    out_weight = in_weight;
    out_normal = transpose(inverse(mat3(pc.geometry))) * in_normal;
    out_eye = view_eye(pc.view, pc.projection);
}
