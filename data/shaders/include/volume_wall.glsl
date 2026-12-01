#ifndef VOLUME_WALL_GLSL
#define VOLUME_WALL_GLSL

#include "volume_common.glsl"
#include "volume_solid.glsl"

layout(local_size_x = 8, local_size_y = 8, local_size_z = 4) in;

layout(set = 0, binding = 0, std430) readonly buffer VelocityIn {
    vec4 velocity_in[];
};
layout(set = 0, binding = 1, std430) writeonly buffer VelocityOut {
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

    uint index = volume_index(gid, dims);
    vec4 v = velocity_in[index];

#ifdef MF_VOLUME_SOLID
    bool faces = pc.pad0 != 0u;
#else
    bool faces = true;
#endif

    if (faces && (gid.x == 0u || gid.x == dims.x - 1u)) {
        v.x = 0.0;
    }
    if (faces && (gid.y == 0u || gid.y == dims.y - 1u)) {
        v.y = 0.0;
    }
    if (faces && (gid.z == 0u || gid.z == dims.z - 1u)) {
        v.z = 0.0;
    }

#ifdef MF_VOLUME_SOLID
    if (volume_solid(index)) {
        v.xyz = vec3(0.0);
    } else {
        ivec3 c = ivec3(gid);
        for (int axis = 0; axis < 3; ++axis) {
            ivec3 along = ivec3(0);
            along[axis] = 1;
            if (volume_solid(volume_index_clamped(c + along, dims))
                || volume_solid(volume_index_clamped(c - along, dims))) {
                v[axis] = 0.0;
            }
        }
    }
#endif

    velocity_out[index] = v;
}

#endif
