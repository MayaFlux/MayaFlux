#ifndef VOLUME_SOLENOIDAL_GLSL
#define VOLUME_SOLENOIDAL_GLSL

#include "volume_common.glsl"
#include "volume_solid.glsl"

layout(local_size_x = 8, local_size_y = 8, local_size_z = 4) in;

layout(set = 0, binding = 0, std430) readonly buffer PressureIn {
    float pressure_in[];
};
layout(set = 0, binding = 1, std430) readonly buffer VelocityIn {
    vec4 velocity_in[];
};
layout(set = 0, binding = 2, std430) writeonly buffer VelocityOut {
    vec4 velocity_out[];
};

layout(push_constant) uniform PC {
    uint width;
    uint height;
    uint depth;
    uint pad0;
    float cell_size_x;
    float cell_size_y;
    float cell_size_z;
    float pad1;
} pc;

void main()
{
    uvec3 gid = gl_GlobalInvocationID;
    uvec3 dims = uvec3(pc.width, pc.height, pc.depth);

    if (!volume_in_bounds(gid, dims)) {
        return;
    }

    ivec3 c = ivec3(gid);
    uint index = volume_index(gid, dims);

    float x_pos = pressure_in[volume_open_neighbour(c + ivec3(1, 0, 0), index, dims)];
    float x_neg = pressure_in[volume_open_neighbour(c - ivec3(1, 0, 0), index, dims)];
    float y_pos = pressure_in[volume_open_neighbour(c + ivec3(0, 1, 0), index, dims)];
    float y_neg = pressure_in[volume_open_neighbour(c - ivec3(0, 1, 0), index, dims)];
    float z_pos = pressure_in[volume_open_neighbour(c + ivec3(0, 0, 1), index, dims)];
    float z_neg = pressure_in[volume_open_neighbour(c - ivec3(0, 0, 1), index, dims)];

    vec3 gradient = vec3(
            (x_pos - x_neg) / (2.0 * pc.cell_size_x),
            (y_pos - y_neg) / (2.0 * pc.cell_size_y),
            (z_pos - z_neg) / (2.0 * pc.cell_size_z));

    vec4 v = velocity_in[index];
    velocity_out[index] = vec4(volume_solid(index) ? vec3(0.0) : v.xyz - gradient, v.w);
}

#endif
