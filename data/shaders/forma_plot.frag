#version 460

#include "include/glyph_coverage.glsl"
#include "include/mill_shape.glsl"
#include "include/radiometry_tone.glsl"
#include "include/series_pull.glsl"

layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec3 in_placed_pos;
layout(location = 3) in float in_weight;
layout(location = 4) in float in_opacity;
layout(location = 6) flat in vec4 in_series;

layout(set = 0, binding = 1) uniform sampler2D textures[8];

layout(constant_id = 2) const float CLIP_MIN_X = 0.0;
layout(constant_id = 3) const float CLIP_MIN_Y = 0.0;
layout(constant_id = 4) const float CLIP_MAX_X = 0.0;
layout(constant_id = 5) const float CLIP_MAX_Y = 0.0;
layout(constant_id = 6) const float ALPHA_CUTOFF = 0.0;

layout(location = 0) out vec4 out_color;

/// @brief Red channel of text slot @p slot. The slot differs between the
///        primitives of one draw, so each is read through a constant index,
///        and at level zero since an atlas has no other.
float glyph_texel(int slot, vec2 uv)
{
    switch (slot) {
    case 1:
        return textureLod(textures[1], uv, 0.0).r;
    case 2:
        return textureLod(textures[2], uv, 0.0).r;
    case 3:
        return textureLod(textures[3], uv, 0.0).r;
    default:
        return textureLod(textures[0], uv, 0.0).r;
    }
}

/// @brief The tangent.w of a vertex that draws a picture. Series use -1 and rasters -2.
///        tangent.x is then the picture's index, 0 to 3, which is texture slot 4 + index.
const float PICTURE_CODE = -3.0;

/// @brief RGBA of picture @p index at @p uv. Read through a constant index, as the glyph
///        slots are, and at level zero.
vec4 picture_texel(int index, vec2 uv)
{
    switch (index) {
    case 1:
        return textureLod(textures[5], uv, 0.0);
    case 2:
        return textureLod(textures[6], uv, 0.0);
    case 3:
        return textureLod(textures[7], uv, 0.0);
    default:
        return textureLod(textures[4], uv, 0.0);
    }
}

void main()
{
    bool clipped = CLIP_MAX_X > CLIP_MIN_X
        && (in_placed_pos.x < CLIP_MIN_X || in_placed_pos.x > CLIP_MAX_X
            || in_placed_pos.y < CLIP_MIN_Y || in_placed_pos.y > CLIP_MAX_Y);

    // Glyph weights carry their own opacity, so the vertex colour's counts only elsewhere.
    float coverage = mill_coverage(in_uv);
    if (clipped || coverage <= 0.0) {
        discard;
    }

    if (series_pulls() && in_series.w == -2.0) {
        out_color = vec4(srgb_to_linear(series_raster_color(in_series, in_uv)), 1.0);
        return;
    }

    if (in_series.w == PICTURE_CODE) {
        vec4 shown = picture_texel(int(in_series.x + 0.5), mill_surface_uv(in_uv));
        float opacity = shown.a * coverage * in_opacity;
        if (opacity < ALPHA_CUTOFF) {
            discard;
        }
        out_color = vec4(surface_shown_color(in_color * shown.rgb), opacity);
        return;
    }

    if (!mill_is_wire(in_uv) && glyph_is_coverage(in_weight)) {
        float glyph = glyph_texel(glyph_slot(in_weight), mill_surface_uv(in_uv)) * glyph_alpha(in_weight);
        if (glyph * coverage < ALPHA_CUTOFF) {
            discard;
        }
        out_color = vec4(surface_shown_color(in_color), glyph * coverage);
        return;
    }

    coverage *= in_opacity;
    if (coverage < ALPHA_CUTOFF) {
        discard;
    }

    out_color = vec4(surface_shown_color(in_color), coverage);
}
