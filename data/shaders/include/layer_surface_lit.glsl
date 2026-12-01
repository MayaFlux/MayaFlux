#ifndef MF_LAYER_SURFACE_LIT_GLSL
#define MF_LAYER_SURFACE_LIT_GLSL

/**
 * The lit surface of an imported material. Include lighting_influence.glsl, or
 * a header that does, ahead of this, defining MF_SURFACE_LAYERS before it for
 * the layers over the surface.
 */

#include "layer_surface.glsl"
#include "mill_config.glsl"

/**
 * Which surfaces a draw keeps: all of them, none passing light through; those
 * that pass none; or those that do, over layerBackdrop.
 */
layout(constant_id = 17) const uint SURFACE_PHASE = 0u;

#define SURFACE_PHASE_WHOLE 0u
#define SURFACE_PHASE_SOLID 1u
#define SURFACE_PHASE_THROUGH 2u

/**
 * Set true by a milled draw's fragment that belongs to a whole triangle, whose
 * normal maps then apply. mill_is_shaped() tells which does not.
 */
bool surface_whole_triangle = false;

/** A copy of what lies behind the surfaces that pass light, with its mip levels. */
layout(set = 0, binding = 30) uniform sampler2D layerBackdrop;

/** Whether the draw's phase leaves out an entry's surface. */
bool layer_surface_skipped(uint entry)
{
    if (SURFACE_PHASE == SURFACE_PHASE_WHOLE) {
        return false;
    }
    bool passes = layer_holds_surface() && layer_value(entry, SURFACE_SHADING).w > 0.0
        && !layer_surface_unlit(entry);
    return passes != (SURFACE_PHASE == SURFACE_PHASE_THROUGH);
}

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
vec3 layer_surface_normal_vector(uint entry, uint position, float scale, vec2 uv, vec2 dx, vec2 dy)
{
    vec3 held = layer_surface_sample(entry, position, uv, dx, dy).xyz;
    uint layout_kind = layer_holds_surface()
        ? uint(layer_value(entry, layer_surface_place(position) + 1u).w) % 4u
        : 0u;
    vec3 mapped = held * 2.0 - 1.0;
    if (layout_kind != 0u) {
        vec2 across = layout_kind == 2u ? held.xy : mapped.xy;
        mapped = vec3(across, sqrt(max(1.0 - dot(across, across), 0.0)));
    }
    mapped.xy *= scale;
    return mapped;
}

/**
 * The normal a normal map gives. tangent.w makes cross(normal, tangent) the
 * direction of increasing v, which runs down the image, so the map's green,
 * which points up it, is taken against it. Stored tangents belong to the first
 * UV set, so a map on another takes its frame from the screen derivatives at at.
 * Either frame follows the map's UV matrix.
 */
vec3 layer_surface_mapped_normal(
    uint entry, uint position, float scale, vec2 uv, vec2 dx, vec2 dy, vec3 normal, vec4 tangent, vec3 at)
{
    if ((MILL_ACTIVE && !surface_whole_triangle) || !layer_present(entry, position)) {
        return normal;
    }
    float normal_sq = dot(normal, normal);
    if (!(normal_sq > 1e-8)) {
        return normal;
    }
    vec3 n = normal * inversesqrt(normal_sq);
    mat2 linear = layer_holds_surface()
        ? layer_surface_uv_matrix(layer_value(entry, layer_surface_place(position)))
        : mat2(1.0);
    uint slot = layer_holds_surface() ? layer_surface_slot(entry, position) : 0u;
    if (slot > 0u) {
        vec2 set_uv = layer_surface_map_uv(slot);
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
        float shortened = inversesqrt(longest);
        vec3 held = layer_surface_normal_vector(entry, position, scale, uv, dx, dy);
        return normalize((toward_u * held.x - toward_v * held.y) * shortened + n * held.z);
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

    vec3 mapped = layer_surface_normal_vector(entry, position, scale, uv, dx, dy);
    return normalize(along * mapped.x - down * mapped.y + n * mapped.z);
}

/** layer_surface_mapped_normal() of the surface's own normal map. */
vec3 layer_surface_normal(uint entry, vec2 uv, vec2 dx, vec2 dy, vec3 normal, vec4 tangent, vec3 at)
{
    float scale = layer_holds_surface() ? layer_value(entry, SURFACE_SHADING).x : 1.0;
    return layer_surface_mapped_normal(
        entry, SURFACE_NORMAL, scale, uv, dx, dy, normal, tangent, at);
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
    uint channel = uint(layer_value(entry, layer_surface_place(position) + 1u).w) % 4u;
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

#ifdef MF_SURFACE_LAYERS
/** The sample of a map, one where the entry has none. */
vec4 layer_surface_map(uint entry, uint position, vec2 uv, vec2 dx, vec2 dy)
{
    return layer_present(entry, position) ? layer_surface_sample(entry, position, uv, dx, dy) : vec4(1.0);
}

/**
 * Set surface_layers for a fragment of an entry, whose shading normal is already
 * decided, and the dielectric reflectance of its response.
 */
void layer_surface_layers(uint entry, vec2 uv, vec2 dx, vec2 dy, vec3 normal, vec4 tangent, vec3 at,
    vec4 eye, inout SurfaceFragment fragment)
{
    vec4 volume = layer_value(entry, SURFACE_VOLUME);
    vec4 specular = layer_value(entry, SURFACE_SPECULAR);
    vec4 coat = layer_value(entry, SURFACE_COAT);
    float shading_sq = dot(fragment.normal, fragment.normal);
    vec3 shading = shading_sq > 1e-8 ? fragment.normal * inversesqrt(shading_sq) : vec3(0.0);
    vec3 view = normalize(eye.xyz - at * eye.w);

    float strength = volume.w * layer_surface_map(entry, SURFACE_SPECULAR_MAP, uv, dx, dy).a;
    vec3 tint = specular.rgb * layer_surface_map(entry, SURFACE_SPECULAR_COLOR_MAP, uv, dx, dy).rgb;
    float ratio = (volume.x - 1.0) / (volume.x + 1.0);
    vec3 dielectric = min(vec3(ratio * ratio) * tint, vec3(1.0)) * strength;
    float metallic = fragment.response.metallic;
    fragment.response.dielectric_f0 = max(dielectric.r, max(dielectric.g, dielectric.b));
    surface_layers.f0 = mix(dielectric, fragment.response.base_color, metallic);
    surface_layers.f90 = mix(strength, 1.0, metallic);

    float film = layer_value(entry, SURFACE_ATTENUATION).w
        * layer_surface_map(entry, SURFACE_FILM_MAP, uv, dx, dy).r;
    if ((SURFACE_FEATURES & SURFACE_FEATURE_FILM) != 0u && film > 0.0) {
        vec4 held = layer_value(entry, SURFACE_FILM);
        float along_range = layer_present(entry, SURFACE_FILM_THICKNESS_MAP)
            ? layer_surface_sample(entry, SURFACE_FILM_THICKNESS_MAP, uv, dx, dy).g
            : 1.0;
        float thickness = mix(held.y, held.z, along_range);
        if (thickness > 0.0) {
            float cos_view = max(dot(shading, view), 0.0);
            surface_layers.f0 = mix(surface_layers.f0,
                thin_film_fresnel(held.x, cos_view, thickness, surface_layers.f0), film);
        }
    }

    surface_layers.transmission = SURFACE_PHASE == SURFACE_PHASE_THROUGH
        ? layer_value(entry, SURFACE_SHADING).w
            * layer_surface_map(entry, SURFACE_TRANSMISSION_MAP, uv, dx, dy).r
        : 0.0;

    if ((SURFACE_FEATURES & SURFACE_FEATURE_COAT) != 0u) {
        surface_layers.coat = specular.w * layer_surface_map(entry, SURFACE_COAT_MAP, uv, dx, dy).r;
        surface_layers.coat_roughness = coat.x
            * layer_surface_map(entry, SURFACE_COAT_ROUGHNESS_MAP, uv, dx, dy).g;
        vec3 coated = layer_surface_mapped_normal(
            entry, SURFACE_COAT_NORMAL_MAP, coat.y, uv, dx, dy, normal, tangent, at);
        coated = layer_surface_face(entry, coated, normal, at, eye);
        float coated_sq = dot(coated, coated);
        surface_layers.coat_normal = coated_sq > 1e-8 ? coated * inversesqrt(coated_sq) : shading;
    }

    if ((SURFACE_FEATURES & SURFACE_FEATURE_SHEEN) != 0u) {
        vec4 sheen = layer_value(entry, SURFACE_SHEEN);
        surface_layers.sheen = sheen.rgb * layer_surface_map(entry, SURFACE_SHEEN_COLOR_MAP, uv, dx, dy).rgb;
        surface_layers.sheen_roughness
            = max(coat.z * layer_surface_map(entry, SURFACE_SHEEN_ROUGHNESS_MAP, uv, dx, dy).a, 0.07);
    }

    if ((SURFACE_FEATURES & SURFACE_FEATURE_ANISOTROPY) != 0u && coat.w > 0.0) {
        float turn = layer_value(entry, SURFACE_SHEEN).w;
        vec2 direction = vec2(1.0, 0.0);
        float amount = coat.w;
        if (layer_present(entry, SURFACE_ANISOTROPY_MAP)) {
            vec3 held = layer_surface_sample(entry, SURFACE_ANISOTROPY_MAP, uv, dx, dy).rgb;
            direction = held.rg * 2.0 - 1.0;
            amount *= held.b;
        }
        direction = mat2(cos(turn), sin(turn), -sin(turn), cos(turn)) * direction;
        vec3 along = tangent.xyz - shading * dot(shading, tangent.xyz);
        if (dot(along, along) > 1e-8 && dot(direction, direction) > 1e-8) {
            along = normalize(along);
            vec3 up = cross(shading, along) * (tangent.w < 0.0 ? 1.0 : -1.0);
            surface_layers.along = normalize(along * direction.x + up * direction.y);
            surface_layers.across = cross(shading, surface_layers.along);
            surface_layers.anisotropy = clamp(amount, 0.0, 1.0);
        }
    }
}
#endif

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
    if (layer_present(entry, SURFACE_LIGHTMAP)) {
        fragment.emissive += base_color * layer_surface_sample(entry, SURFACE_LIGHTMAP, uv, dx, dy).rgb;
    }
#ifdef MF_SURFACE_LAYERS
    if (SURFACE_FEATURES != 0u) {
        layer_surface_layers(entry, uv, dx, dy, normal, tangent, at, eye, fragment);
    }
#endif
    return fragment;
}

#ifdef MF_SURFACE_LAYERS
/**
 * The linear backdrop where a ray through an entry's volume at an index of
 * refraction leaves it, tinted by the distance travelled. across and down are the
 * screen derivatives of the position.
 */
vec3 layer_surface_behind(uint entry, float ior, float thickness, vec3 normal, vec3 view,
    vec3 across, vec3 down, float blur)
{
    vec4 volume = layer_value(entry, SURFACE_VOLUME);
    vec3 bent = refract(-view, normal, 1.0 / max(ior, 1.0)) * thickness;

    vec2 moved = vec2(0.0);
    float aa = dot(across, across);
    float ab = dot(across, down);
    float bb = dot(down, down);
    float spread = aa * bb - ab * ab;
    if (spread > 1e-24) {
        vec2 along = vec2(dot(across, bent), dot(down, bent));
        moved = vec2(bb * along.x - ab * along.y, aa * along.y - ab * along.x) / spread;
    }

    vec2 size = vec2(textureSize(layerBackdrop, 0));
    vec2 sampled_at = clamp((gl_FragCoord.xy + moved) / size, vec2(0.0), vec2(1.0));
    vec3 behind = textureLod(layerBackdrop, sampled_at, log2(size.x) * blur).rgb;

    if (volume.z > 0.0 && thickness > 0.0) {
        vec3 tint = max(layer_value(entry, SURFACE_ATTENUATION).rgb, vec3(1e-4));
        behind *= pow(tint, vec3(length(bent) / volume.z));
    }
    return behind;
}

/**
 * What a fragment passes on of the linear backdrop, to add to its emission. The view
 * bends by the index of refraction over the volume's thickness, apart for red and
 * blue under dispersion, roughness reads a blurrier level, and the volume tints by
 * the distance travelled. Zero for a fragment that passes nothing.
 */
vec3 layer_surface_transmitted(
    uint entry, vec2 uv, vec2 dx, vec2 dy, vec3 at, vec4 eye, SurfaceFragment surface)
{
    vec3 across = dFdx(at);
    vec3 down = dFdy(at);
    if (surface_layers.transmission <= 0.0) {
        return vec3(0.0);
    }
    vec4 volume = layer_value(entry, SURFACE_VOLUME);
    float normal_sq = dot(surface.normal, surface.normal);
    vec3 view = normalize(eye.xyz - at * eye.w);
    vec3 normal = normal_sq > 1e-8 ? surface.normal * inversesqrt(normal_sq) : view;
    float thickness = volume.y * layer_surface_map(entry, SURFACE_THICKNESS_MAP, uv, dx, dy).g;
    float blur = surface.response.roughness * clamp(volume.x * 2.0 - 2.0, 0.0, 1.0);
    vec3 behind = layer_surface_behind(entry, volume.x, thickness, normal, view, across, down, blur);

    float separation = layer_value(entry, SURFACE_FILM).w * 0.025 * (volume.x - 1.0);
    if (separation > 0.0) {
        behind.r = layer_surface_behind(entry, volume.x - separation, thickness, normal, view, across, down, blur).r;
        behind.b = layer_surface_behind(entry, volume.x + separation, thickness, normal, view, across, down, blur).b;
    }
    vec3 reflected = schlick_fresnel(surface_layers.f0, max(dot(normal, view), 0.0));
    return behind * surface.response.base_color * (vec3(1.0) - reflected)
        * (surface_layers.transmission * (1.0 - surface.response.metallic));
}
#endif

#endif
