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
 * The normal a normal map gives. tangent.w makes cross(normal, tangent) the
 * direction of increasing v, which runs down the image, so the map's green,
 * which points up it, is taken against it.
 */
vec3 layer_surface_normal(uint entry, vec2 uv, vec2 dx, vec2 dy, vec3 normal, vec4 tangent)
{
    if (MILL_ACTIVE || !layer_present(entry, SURFACE_NORMAL)) {
        return normal;
    }
    float normal_sq = dot(normal, normal);
    if (!(normal_sq > 1e-8)) {
        return normal;
    }
    vec3 n = normal * inversesqrt(normal_sq);
    vec3 along = tangent.xyz - n * dot(n, tangent.xyz);
    float along_sq = dot(along, along);
    if (!(along_sq > 1e-8)) {
        return n;
    }
    along *= inversesqrt(along_sq);
    vec3 down = cross(n, along) * (tangent.w < 0.0 ? -1.0 : 1.0);

    vec3 mapped = layer_surface_sample(entry, SURFACE_NORMAL, uv, dx, dy).xyz * 2.0 - 1.0;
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
    uint channel = uint(layer_value(entry, 4u + 2u * position).w);
    return factor * layer_surface_sample(entry, position, uv, dx, dy)[channel];
}

/**
 * The fragment of an entry over a base colour and geometric normal. A caller's
 * own table gives the renderer's surface, the normal as it is and no emission.
 */
SurfaceFragment layer_surface_fragment(
    uint entry, vec3 base_color, vec2 uv, vec2 dx, vec2 dy, vec3 normal, vec4 tangent)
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
    fragment.normal = layer_surface_normal(entry, uv, dx, dy, normal, tangent);
    fragment.emissive = layer_value(entry, 1u).rgb;
    if (layer_present(entry, SURFACE_EMISSIVE)) {
        fragment.emissive *= layer_surface_sample(entry, SURFACE_EMISSIVE, uv, dx, dy).rgb;
    }
    if (layer_present(entry, SURFACE_OCCLUSION)) {
        fragment.occlusion = layer_surface_sample(entry, SURFACE_OCCLUSION, uv, dx, dy).r;
    }
    return fragment;
}

#endif
