#ifndef VOLUME_PRESSURE_JACOBI_GLSL
#define VOLUME_PRESSURE_JACOBI_GLSL

#include "volume_common.glsl"
#include "volume_solid.glsl"

layout(local_size_x = 8, local_size_y = 8, local_size_z = 4) in;

layout(set = 0, binding = 0, std430) readonly buffer DivergenceIn {
    float divergence_in[];
};
layout(set = 0, binding = 1, std430) buffer PressureA {
    float pressure_a[];
};
layout(set = 0, binding = 2, std430) buffer PressureB {
    float pressure_b[];
};

layout(push_constant) uniform PC {
    uint width;
    uint height;
    uint depth;
    uint parity;
    float cell_size_x;
    float cell_size_y;
    float cell_size_z;
    float pad0;
} pc;

float read_pressure(uint i)
{
    return pc.parity == 0u ? pressure_a[i] : pressure_b[i];
}

void main()
{
    uvec3 gid = gl_GlobalInvocationID;
    uvec3 dims = uvec3(pc.width, pc.height, pc.depth);

    if (!volume_in_bounds(gid, dims)) {
        return;
    }

    ivec3 c = ivec3(gid);
    uint index = volume_index(gid, dims);

    float ix2 = 1.0 / (pc.cell_size_x * pc.cell_size_x);
    float iy2 = 1.0 / (pc.cell_size_y * pc.cell_size_y);
    float iz2 = 1.0 / (pc.cell_size_z * pc.cell_size_z);

    float sum = ix2 * (read_pressure(volume_open_neighbour(c + ivec3(1, 0, 0), index, dims))
                + read_pressure(volume_open_neighbour(c - ivec3(1, 0, 0), index, dims)))
            + iy2 * (read_pressure(volume_open_neighbour(c + ivec3(0, 1, 0), index, dims))
                    + read_pressure(volume_open_neighbour(c - ivec3(0, 1, 0), index, dims)))
            + iz2 * (read_pressure(volume_open_neighbour(c + ivec3(0, 0, 1), index, dims))
                    + read_pressure(volume_open_neighbour(c - ivec3(0, 0, 1), index, dims)));

    float denom = 2.0 * (ix2 + iy2 + iz2);
    float result = volume_solid(index) ? 0.0 : (sum - divergence_in[index]) / denom;

    if (pc.parity == 0u) {
        pressure_b[index] = result;
    } else {
        pressure_a[index] = result;
    }
}

#endif
