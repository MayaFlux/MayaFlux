#ifndef MF_LAYER_SURFACE_LIT_GLSL
#define MF_LAYER_SURFACE_LIT_GLSL

/**
 * The lit surface of an imported material. Include lighting_influence.glsl, or
 * a header that does, ahead of this.
 */

#include "layer_surface.glsl"
#include "mill_config.glsl"

/** What a fragment of a surface gives the lighting. */
struct SurfaceFragment {
    SurfaceResponse response;
    vec3 normal;
    vec3 emissive;
    float occlusion;
};

/**
 * The tangent space vector a normal map holds at uv. A map of two channels, which
 * the position's channel names, has its third rebuilt.
 */
vec3 layer_surface_normal_vector(uint entry, vec2 uv, vec2 dx, vec2 dy)
{
    vec3 held = layer_surface_sample(entry, SURFACE_NORMAL, uv, dx, dy).xyz;
    uint layout_kind = layer_holds_surface()
        ? uint(layer_value(entry, 4u + 2u * SURFACE_NORMAL).w) % 4u
        : 0u;
    vec3 mapped = held * 2.0 - 1.0;
    if (layout_kind != 0u) {
        vec2 across = layout_kind == 2u ? held.xy : mapped.xy;
        mapped = vec3(across, sqrt(max(1.0 - dot(across, across), 0.0)));
    }
    if (layer_holds_surface()) {
        mapped.xy *= layer_value(entry, SURFACE_SHADING).x;
    }
    return mapped;
}

/**
 * The normal a normal map gives. tangent.w makes cross(normal, tangent) the
 * direction of increasing v, which runs down the image, so the map's green,
 * which points up it, is taken against it. Stored tangents belong to the first
 * UV set, so a map on another takes its frame from the screen derivatives at at.
 * Either frame follows the map's UV matrix.
 */
vec3 layer_surface_normal(uint entry, vec2 uv, vec2 dx, vec2 dy, vec3 normal, vec4 tangent, vec3 at)
{
    if (MILL_ACTIVE || !layer_present(entry, SURFACE_NORMAL)) {
        return normal;
    }
    float normal_sq = dot(normal, normal);
    if (!(normal_sq > 1e-8)) {
        return normal;
    }
    vec3 n = normal * inversesqrt(normal_sq);
    mat2 linear = layer_holds_surface()
        ? layer_surface_uv_matrix(layer_value(entry, 3u + 2u * SURFACE_NORMAL))
        : mat2(1.0);
    if (layer_surface_set(entry, SURFACE_NORMAL) > 0u) {
        vec2 set_uv = layer_surface_map_uv(SURFACE_NORMAL);
        vec3 px = dFdx(at);
        vec3 py = dFdy(at);
        vec2 tx = linear * dFdx(set_uv);
        vec2 ty = linear * dFdy(set_uv);
        float turn = dot(cross(px, py), n) < 0.0 ? -1.0 : 1.0;
        vec3 across_y = cross(py, n);
        vec3 across_x = cross(n, px);
        vec3 toward_u = turn * (across_y * tx.x + across_x * ty.x);
        vec3 toward_v = turn * (across_y * tx.y + across_x * ty.y);
        float longest = max(dot(toward_u, toward_u), dot(toward_v, toward_v));
        if (!(longest > 0.0)) {
            return n;
        }
        float scale = inversesqrt(longest);
        vec3 held = layer_surface_normal_vector(entry, uv, dx, dy);
        return normalize((toward_u * held.x - toward_v * held.y) * scale + n * held.z);
    }
    vec3 along = tangent.xyz - n * dot(n, tangent.xyz);
    float along_sq = dot(along, along);
    if (!(along_sq > 1e-8)) {
        return n;
    }
    along *= inversesqrt(along_sq);
    vec3 down = cross(n, along) * (tangent.w < 0.0 ? -1.0 : 1.0);
    if (abs(determinant(linear)) > 1e-8) {
        mat2 back = inverse(linear);
        vec3 toward_u = along * back[0].x + down * back[0].y;
        vec3 toward_v = along * back[1].x + down * back[1].y;
        along = normalize(toward_u);
        down = normalize(toward_v);
    }

    vec3 mapped = layer_surface_normal_vector(entry, uv, dx, dy);
    return normalize(along * mapped.x - down * mapped.y + n * mapped.z);
}

/** A factor times the channel its position names, or fallback where the entry states none. */
float layer_surface_scalar(
    uint entry, uint position, float factor, vec2 uv, vec2 dx, vec2 dy, float fallback)
{
    if (factor < 0.0) {
        return fallback;
    }
    if (!layer_present(entry, position)) {
        return factor;
    }
    uint channel = uint(layer_value(entry, 4u + 2u * position).w) % 4u;
    return factor * layer_surface_sample(entry, position, uv, dx, dy)[channel];
}

/**
 * A normal turned toward the viewer where a double sided entry shows its back.
 * geometric is the surface's own normal, which decides the side.
 */
vec3 layer_surface_face(uint entry, vec3 normal, vec3 geometric, vec3 at, vec4 eye)
{
    vec3 across = cross(dFdx(at), dFdy(at));
    if (layer_value(entry, 2u).w < 0.5) {
        return normal;
    }
    if (dot(across, eye.xyz - at * eye.w) < 0.0) {
        across = -across;
    }
    return dot(geometric, across) < 0.0 ? -normal : normal;
}

/**
 * The fragment of an entry over a base colour and geometric normal. A caller's
 * own table gives the renderer's surface, the normal as it is and no emission.
 */
SurfaceFragment layer_surface_fragment(
    uint entry, vec3 base_color, vec2 uv, vec2 dx, vec2 dy, vec3 normal, vec4 tangent, vec3 at, vec4 eye)
{
    SurfaceFragment fragment = SurfaceFragment(
        SurfaceResponse(base_color, SURFACE_ROUGHNESS, SURFACE_METALLIC, SURFACE_DIFFUSE_ROUGHNESS, 0.04),
        normal, vec3(0.0), 1.0);
    if (!layer_holds_surface()) {
        return fragment;
    }

    vec4 held = layer_value(entry, 2u);
    fragment.response.metallic = layer_surface_scalar(
        entry, SURFACE_METALNESS, held.x, uv, dx, dy, SURFACE_METALLIC);
    fragment.response.roughness = layer_surface_scalar(
        entry, SURFACE_ROUGHNESS_MAP, held.y, uv, dx, dy, SURFACE_ROUGHNESS);
    fragment.normal = layer_surface_face(
        entry, layer_surface_normal(entry, uv, dx, dy, normal, tangent, at), normal, at, eye);
    fragment.emissive = layer_surface_emission(entry, uv, dx, dy);
    if (layer_present(entry, SURFACE_OCCLUSION)) {
        fragment.occlusion = mix(1.0, layer_surface_sample(entry, SURFACE_OCCLUSION, uv, dx, dy).r,
            layer_value(entry, SURFACE_SHADING).y);
    }
    return fragment;
}

#endif
