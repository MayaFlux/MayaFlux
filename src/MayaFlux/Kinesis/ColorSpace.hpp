#pragma once

#include <glm/glm.hpp>

namespace MayaFlux::Kinesis {

/**
 * @brief Convert hue, saturation and value to red, green and blue.
 *
 * All components are in [0, 1]. Hue wraps, so 1 is the same colour as 0;
 * saturation and value are clamped.
 *
 * @param hsv Hue in x, saturation in y, value in z.
 * @return    Red in x, green in y, blue in z.
 */
[[nodiscard]] inline glm::vec3 hsv_to_rgb(glm::vec3 hsv) noexcept
{
    const float hue = hsv.x - std::floor(hsv.x);
    const float saturation = std::clamp(hsv.y, 0.F, 1.F);
    const float value = std::clamp(hsv.z, 0.F, 1.F);
    const float sector = hue * 6.F;

    const auto channel = [&](float offset) {
        const float k = std::fmod(offset + sector, 6.F);
        return value - value * saturation * std::clamp(std::min(k, 4.F - k), 0.F, 1.F);
    };

    return { channel(5.F), channel(3.F), channel(1.F) };
}

/**
 * @brief Convert red, green and blue to hue, saturation and value.
 *
 * Inverse of hsv_to_rgb. Hue is 0 for greys, where it is undefined.
 *
 * @param rgb Red in x, green in y, blue in z, each in [0, 1].
 * @return    Hue in x, saturation in y, value in z, each in [0, 1].
 */
[[nodiscard]] inline glm::vec3 rgb_to_hsv(glm::vec3 rgb) noexcept
{
    const float cmax = std::max({ rgb.x, rgb.y, rgb.z });
    const float cmin = std::min({ rgb.x, rgb.y, rgb.z });
    const float delta = cmax - cmin;

    float hue = 0.F;
    if (delta > 0.F) {
        if (cmax == rgb.x) {
            hue = std::fmod((rgb.y - rgb.z) / delta, 6.F);
        } else if (cmax == rgb.y) {
            hue = (rgb.z - rgb.x) / delta + 2.F;
        } else {
            hue = (rgb.x - rgb.y) / delta + 4.F;
        }
        hue /= 6.F;
        if (hue < 0.F)
            hue += 1.F;
    }

    return { hue, cmax > 0.F ? delta / cmax : 0.F, cmax };
}

/**
 * @brief Decode sRGB encoded components to linear.
 */
[[nodiscard]] inline glm::vec3 srgb_to_linear(glm::vec3 encoded) noexcept
{
    const auto channel = [](float c) {
        return c <= 0.04045F ? c / 12.92F : std::pow((c + 0.055F) / 1.055F, 2.4F);
    };
    return { channel(encoded.x), channel(encoded.y), channel(encoded.z) };
}

/**
 * @brief Encode linear components as sRGB.
 */
[[nodiscard]] inline glm::vec3 linear_to_srgb(glm::vec3 linear) noexcept
{
    const auto channel = [](float c) {
        return c <= 0.0031308F ? c * 12.92F : 1.055F * std::pow(c, 1.0F / 2.4F) - 0.055F;
    };
    return { channel(linear.x), channel(linear.y), channel(linear.z) };
}

/**
 * @brief Decode 8-bit sRGB samples to linear light, in bulk.
 *
 * Samples are interleaved with @p channels per pixel (1 to 4). For two and four
 * channel layouts the last sample is alpha: it is scaled to [0, 1], not decoded.
 * Other layouts have no alpha. Lookup table, exact.
 *
 * @param source   Encoded samples; size must be a multiple of @p channels.
 * @param linear   Destination of the same size; may alias @p source.
 * @param channels Samples per pixel.
 */
MAYAFLUX_API void srgb_decode_u8(
    std::span<const uint8_t> source, std::span<float> linear, uint32_t channels);

/**
 * @brief Decode 16-bit sRGB samples to linear light, in bulk.
 *
 * Same layout rules as srgb_decode_u8(). Lookup table over all 65536 codes,
 * exact. Alpha is scaled by 1/65535.
 *
 * @param source   Encoded samples; size must be a multiple of @p channels.
 * @param linear   Destination of the same size.
 * @param channels Samples per pixel.
 */
MAYAFLUX_API void srgb_decode_u16(
    std::span<const uint16_t> source, std::span<float> linear, uint32_t channels);

/**
 * @brief Decode float sRGB samples to linear light, in bulk.
 *
 * Same layout rules as srgb_decode_u8(). Alpha is copied. Values in (0.04045, 1]
 * are interpolated over 4096 segments, within 3e-8 of the exact curve. Values
 * at or below 0.04045 use the exact linear segment; values above 1 and NaN use
 * the exact power curve.
 *
 * @param source   Encoded samples; size must be a multiple of @p channels.
 * @param linear   Destination of the same size; may alias @p source.
 * @param channels Samples per pixel.
 */
MAYAFLUX_API void srgb_decode_f32(
    std::span<const float> source, std::span<float> linear, uint32_t channels);

} // namespace MayaFlux::Kinesis
