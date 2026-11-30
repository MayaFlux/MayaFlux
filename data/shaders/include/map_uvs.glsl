#ifndef MF_MAP_UVS_GLSL
#define MF_MAP_UVS_GLSL

/**
 * The coordinates each map of an imported material is sampled at, for a layered
 * vertex shader: the vertex's own, or those of the further UV set the entry names.
 * Include it ahead of the shader's own declarations.
 */

#include "layer_table.glsl"
#include "mill_config.glsl"

/** As Buffers::LayerTable::pack_extra_uvs lays it out. */
layout(set = 0, binding = 23, std430) readonly buffer ExtraUvs {
    uvec4 extra_uv_header;
    vec2 extra_uv_values[];
};

/** The source vertex of each milled vertex. Read only while milling. */
layout(set = 0, binding = 24, std430) readonly buffer MillSources {
    uint mill_source[];
};

/** Positions 0 and 1, 2 and 3, 4 and 5. */
layout(location = 9) out vec4 out_map_uv0;
layout(location = 10) out vec4 out_map_uv1;
layout(location = 11) out vec4 out_map_uv2;

vec2 map_uv_at(uint entry, uint position, uint vertex, vec2 uv)
{
    uint set = uint(layer_value(entry, 4u + 2u * position).w) / 4u;
    uint sets = extra_uv_header.x;
    if (set == 0u || set > sets || vertex >= extra_uv_header.y) {
        return uv;
    }
    return extra_uv_values[vertex * sets + set - 1u];
}

void write_map_uvs(uint entry, vec2 uv)
{
    uint vertex = uint(gl_VertexIndex);
    if (MILL_ACTIVE) {
        vertex = mill_source[gl_VertexIndex];
    }
    out_map_uv0 = vec4(map_uv_at(entry, 0u, vertex, uv), map_uv_at(entry, 1u, vertex, uv));
    out_map_uv1 = vec4(map_uv_at(entry, 2u, vertex, uv), map_uv_at(entry, 3u, vertex, uv));
    out_map_uv2 = vec4(map_uv_at(entry, 4u, vertex, uv), map_uv_at(entry, 5u, vertex, uv));
}

#endif
