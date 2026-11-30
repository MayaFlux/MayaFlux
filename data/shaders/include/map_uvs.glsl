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

/** The first and second further sets a surface names, then the third. */
layout(location = 9) out vec4 out_map_uv0;
layout(location = 10) out vec4 out_map_uv1;

vec2 map_uv_at(uint set, uint vertex, vec2 uv)
{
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
    vec4 named = layer_value(entry, 22u);
    out_map_uv0 = vec4(map_uv_at(uint(named.x), vertex, uv), map_uv_at(uint(named.y), vertex, uv));
    out_map_uv1 = vec4(map_uv_at(uint(named.z), vertex, uv), 0.0, 0.0);
}

#endif
