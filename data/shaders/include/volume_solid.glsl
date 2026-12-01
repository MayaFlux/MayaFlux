#ifndef VOLUME_SOLID_GLSL
#define VOLUME_SOLID_GLSL

/**
 * Solid cells of a volume, for stages compiled with MF_VOLUME_SOLID. Without
 * it no cell is solid and no binding is declared. Include volume_common.glsl
 * first.
 */

#ifdef MF_VOLUME_SOLID
layout(set = 0, binding = 7, std430) readonly buffer SolidIn {
    float solid_in[];
};

bool volume_solid(uint index)
{
    return solid_in[index] > 0.5;
}
#else
bool volume_solid(uint index)
{
    return false;
}
#endif

/** A neighbour's index, or the centre's where the neighbour is solid. */
uint volume_open_neighbour(ivec3 cell, uint centre, uvec3 dims)
{
    uint index = volume_index_clamped(cell, dims);
    return volume_solid(index) ? centre : index;
}

#ifdef MF_VOLUME_SOLID
/**
 * The furthest point on the way to a traced origin that is reached without
 * entering a solid cell. Points are in cells, a centre at its index plus half.
 */
vec3 volume_reach(vec3 from, vec3 to, uvec3 dims)
{
    vec3 span = abs(to - from);
    int steps = min(int(ceil(max(span.x, max(span.y, span.z)) * 4.0)), 1024);
    vec3 reached = from;
    for (int i = 1; i <= steps; ++i) {
        vec3 at = mix(from, to, float(i) / float(steps));
        if (volume_solid(volume_index_clamped(ivec3(floor(at)), dims))) {
            break;
        }
        reached = at;
    }
    return reached;
}

/** The trilinear weights of the open corners, zero for solid ones, and their sum. */
float volume_open_weights(uint idx[8], vec3 f, out float w[8])
{
    float total = 0.0;
    for (int i = 0; i < 8; ++i) {
        vec3 pick = mix(1.0 - f, f, vec3(i & 1, (i >> 1) & 1, (i >> 2) & 1));
        w[i] = volume_solid(idx[i]) ? 0.0 : pick.x * pick.y * pick.z;
        total += w[i];
    }
    return total;
}
#endif

#endif
