#ifndef MF_RADIOMETRY_LAYERS_GLSL
#define MF_RADIOMETRY_LAYERS_GLSL

/**
 * The layers a surface may carry over the metallic and roughness model, as glTF's
 * material extensions name them. A shader that defines MF_SURFACE_LAYERS sets
 * surface_layers for the fragment it shades; every member left as declared adds
 * nothing.
 */

#include "radiometry_fresnel.glsl"
#include "radiometry_microfacet.glsl"

/** Which layers a renderer evaluates, by the bits below. */
layout(constant_id = 16) const uint SURFACE_FEATURES = 0u;

#define SURFACE_FEATURE_REFLECTANCE 1u
#define SURFACE_FEATURE_COAT 2u
#define SURFACE_FEATURE_SHEEN 4u
#define SURFACE_FEATURE_ANISOTROPY 8u
#define SURFACE_FEATURE_FILM 16u
#define SURFACE_FEATURE_TRANSMISSION 32u

struct SurfaceLayers {
    /** Reflectance at normal incidence of both parts together, and at grazing incidence. */
    vec3 f0;
    float f90;
    float coat;
    float coat_roughness;
    vec3 coat_normal;
    vec3 sheen;
    float sheen_roughness;
    /** Stretch of the highlight along the unit direction along, with across perpendicular to it. */
    float anisotropy;
    vec3 along;
    vec3 across;
    /** Share of the light the surface passes on instead of reflecting it diffusely. */
    float transmission;
};

SurfaceLayers surface_layers = SurfaceLayers(
    vec3(0.04), 1.0, 0.0, 0.0, vec3(0.0), vec3(0.0), 0.0, 0.0, vec3(0.0), vec3(0.0), 0.0);

/** Charlie distribution of the fibres of a sheen. */
float sheen_density(float cos_half, float roughness)
{
    float inverted = 1.0 / max(roughness * roughness, 1e-3);
    float sin_half_sq = max(1.0 - cos_half * cos_half, 0.0078125);
    return (2.0 + inverted) * pow(sin_half_sq, 0.5 * inverted) / (2.0 * MF_PI);
}

/** A fit of the Charlie sheen's directional albedo (Estevez and Kulla). */
float sheen_albedo(float cos_view, float roughness)
{
    float r2 = roughness * roughness;
    float a = roughness < 0.25 ? -339.2 * r2 + 161.4 * roughness - 25.9 : -8.48 * r2 + 14.3 * roughness - 9.95;
    float b = roughness < 0.25 ? 44.0 * r2 - 23.7 * roughness + 3.26 : 1.97 * r2 - 3.27 * roughness + 0.72;
    float fit = exp(a * cos_view + b) + (roughness < 0.25 ? 0.0 : 0.1 * (roughness - 0.25));
    return clamp(fit / MF_PI, 0.0, 1.0);
}

/** Anisotropic GGX distribution times height correlated visibility. */
float anisotropic_lobe(vec3 normal, vec3 view, vec3 source, vec3 halfway, vec3 along, vec3 across,
    float alpha_along, float alpha_across)
{
    vec3 h = vec3(dot(along, halfway), dot(across, halfway), dot(normal, halfway));
    float product = alpha_along * alpha_across;
    vec3 f = vec3(alpha_across * h.x, alpha_along * h.y, product * h.z);
    float w = product / max(dot(f, f), 1e-12);
    float density = product * w * w / MF_PI;

    float cos_view = max(dot(normal, view), 0.0);
    float cos_source = max(dot(normal, source), 0.0);
    float seen = cos_source
        * length(vec3(alpha_along * dot(along, view), alpha_across * dot(across, view), cos_view));
    float lit = cos_view
        * length(vec3(alpha_along * dot(along, source), alpha_across * dot(across, source), cos_source));
    return density * 0.5 / max(seen + lit, 1e-6);
}

/** The share of the base left after the layers over it have taken theirs toward view. */
float layers_beneath(vec3 normal, vec3 view)
{
    float left = 1.0;
    if ((SURFACE_FEATURES & SURFACE_FEATURE_SHEEN) != 0u) {
        float strongest = max(surface_layers.sheen.r, max(surface_layers.sheen.g, surface_layers.sheen.b));
        left *= 1.0 - strongest * sheen_albedo(max(dot(normal, view), 0.0), surface_layers.sheen_roughness);
    }
    if ((SURFACE_FEATURES & SURFACE_FEATURE_COAT) != 0u && surface_layers.coat > 0.0) {
        float cos_view = max(dot(surface_layers.coat_normal, view), 0.0);
        left *= 1.0 - surface_layers.coat * schlick_fresnel(vec3(0.04), cos_view).r;
    }
    return left;
}

/**
 * A base reflectance with the sheen and coat over it, per unit cosine of the
 * source on the base normal.
 */
vec3 layered_reflectance(vec3 base, vec3 normal, vec3 view, vec3 source, float widening)
{
    vec3 total = base * layers_beneath(normal, view);
    float cos_source = dot(normal, source);
    float cos_view = dot(normal, view);
    if (!(cos_source > 0.0) || !(cos_view > 0.0)) {
        return total;
    }
    if ((SURFACE_FEATURES & SURFACE_FEATURE_SHEEN) != 0u) {
        vec3 halfway = normalize(view + source);
        float visibility = 1.0 / max(4.0 * (cos_source + cos_view - cos_source * cos_view), 1e-4);
        total += surface_layers.sheen
            * (sheen_density(max(dot(normal, halfway), 0.0), surface_layers.sheen_roughness) * visibility);
    }
    if ((SURFACE_FEATURES & SURFACE_FEATURE_COAT) != 0u && surface_layers.coat > 0.0) {
        vec3 n = surface_layers.coat_normal;
        float coat_source = dot(n, source);
        float coat_view = dot(n, view);
        if (coat_source > 0.0 && coat_view > 0.0) {
            vec3 halfway = normalize(view + source);
            float alpha = min(roughness_to_alpha(surface_layers.coat_roughness) * widening, 1.0);
            float lobe = ggx_density(dot(n, halfway), alpha) * ggx_visibility(coat_view, coat_source, alpha);
            float reflected = schlick_fresnel(vec3(0.04), max(dot(view, halfway), 0.0)).r;
            total += vec3(surface_layers.coat * lobe * reflected * coat_source / cos_source);
        }
    }
    return total;
}

vec3 film_ior_of(vec3 f0)
{
    vec3 root = sqrt(clamp(f0, vec3(0.0), vec3(0.9999)));
    return (vec3(1.0) + root) / (vec3(1.0) - root);
}

vec3 film_f0_between(vec3 far, float near)
{
    vec3 ratio = (far - near) / (far + near);
    return ratio * ratio;
}

vec3 film_sensitivity(float path, vec3 shift)
{
    const mat3 k_rec709 = mat3(3.2404542, -0.9692660, 0.0556434, -1.5371385, 1.8760108, -0.2040259,
        -0.4985314, 0.0415560, 1.0572252);
    float phase = 2.0 * MF_PI * path * 1.0e-9;
    vec3 value = vec3(5.4856e-13, 4.4201e-13, 5.2481e-13);
    vec3 position = vec3(1.6810e+06, 1.7953e+06, 2.2084e+06);
    vec3 variance = vec3(4.3278e+09, 9.3046e+09, 6.6121e+09);
    vec3 xyz = value * sqrt(2.0 * MF_PI * variance) * cos(position * phase + shift)
        * exp(-phase * phase * variance);
    xyz.x += 9.7470e-14 * sqrt(2.0 * MF_PI * 4.5282e+09) * cos(2.2399e+06 * phase + shift.x)
        * exp(-4.5282e+09 * phase * phase);
    return k_rec709 * (xyz / 1.0685e-7);
}

/**
 * Reflectance of a thin film of a thickness in nanometres over a base of
 * reflectance base_f0, seen from air (Belcour and Barla).
 */
vec3 thin_film_fresnel(float film_ior, float cos_view, float thickness, vec3 base_f0)
{
    float ior = mix(1.0, film_ior, smoothstep(0.0, 0.03, thickness));
    float cos_film_sq = 1.0 - (1.0 - cos_view * cos_view) / (ior * ior);
    if (cos_film_sq < 0.0) {
        return vec3(1.0);
    }
    float cos_film = sqrt(cos_film_sq);

    vec3 outer = schlick_fresnel(film_f0_between(vec3(ior), 1.0), cos_view);
    vec3 through = vec3(1.0) - outer;
    vec3 base_ior = film_ior_of(base_f0);
    vec3 inner = schlick_fresnel(film_f0_between(base_ior, ior), cos_film);

    float outer_phase = ior < 1.0 ? MF_PI : 0.0;
    vec3 inner_phase = mix(vec3(0.0), vec3(MF_PI), lessThan(base_ior, vec3(ior)));
    float path = 2.0 * ior * thickness * cos_film;
    vec3 phase = vec3(MF_PI - outer_phase) + inner_phase;

    vec3 both = clamp(outer * inner, vec3(1e-5), vec3(0.9999));
    vec3 amplitude = sqrt(both);
    vec3 repeated = through * through * inner / (vec3(1.0) - both);
    vec3 total = outer + repeated;
    vec3 term = repeated - through;
    for (int order = 1; order <= 2; ++order) {
        term *= amplitude;
        total += term * 2.0 * film_sensitivity(float(order) * path, float(order) * phase);
    }
    return clamp(total, vec3(0.0), vec3(1.0));
}

#endif
