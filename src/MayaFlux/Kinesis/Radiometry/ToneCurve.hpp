#pragma once

#include <glm/glm.hpp>

namespace MayaFlux::Kinesis {

/** @brief Scale linear colour by a number of stops. */
[[nodiscard]] inline glm::vec3 scale_by_stops(const glm::vec3& color, float stops) noexcept
{
    return color * std::exp2(stops);
}

/**
 * @brief Reinhard's curve with a white point, per channel.
 * @param color Linear, non negative.
 * @param white Value that maps to one. Above zero.
 */
[[nodiscard]] inline glm::vec3 reinhard_extended(const glm::vec3& color, float white = 4.0F) noexcept
{
    return color * (glm::vec3(1.0F) + color / (white * white)) / (glm::vec3(1.0F) + color);
}

/**
 * @brief Khronos PBR Neutral: base colours below the shoulder keep their value.
 * @param color Linear Rec. 709, non negative.
 * @return Linear Rec. 709 in [0, 1].
 */
[[nodiscard]] inline glm::vec3 pbr_neutral(glm::vec3 color) noexcept
{
    constexpr float start = 0.8F - 0.04F;
    constexpr float desaturation = 0.15F;

    const float low = std::min({ color.x, color.y, color.z });
    color -= low < 0.08F ? low - 6.25F * low * low : 0.04F;

    const float peak = std::max({ color.x, color.y, color.z });
    if (peak < start) {
        return color;
    }

    constexpr float d = 1.0F - start;
    const float new_peak = 1.0F - d * d / (peak + d - start);
    color *= new_peak / peak;

    const float g = 1.0F - 1.0F / (desaturation * (peak - new_peak) + 1.0F);
    return glm::mix(color, glm::vec3(new_peak), g);
}

/**
 * @brief The linear colour pbr_neutral() maps to a given one.
 * @param mapped Linear Rec. 709. Components above 0.9 are held there, since the
 *               source of a colour nearer one is so bright that no tint shows on
 *               it. A saturated colour with no source takes the brightest colour of
 *               the same ratios that has one.
 * @return Linear Rec. 709, non negative.
 */
[[nodiscard]] inline glm::vec3 inverse_pbr_neutral(const glm::vec3& mapped) noexcept
{
    constexpr float start = 0.8F - 0.04F;
    constexpr float desaturation = 0.15F;
    constexpr float limit = 0.9F;

    glm::vec3 color = glm::clamp(mapped, glm::vec3(0.0F), glm::vec3(limit));

    float new_peak = std::max({ color.x, color.y, color.z });
    if (new_peak >= start) {
        constexpr float d = 1.0F - start;
        const float least = std::min({ color.x, color.y, color.z }) / new_peak;
        if (least < 1.0F) {
            const float spread = 2.0F * d + least / (desaturation * (1.0F - least));
            const float reach = 0.5F * (spread + std::sqrt(std::max(spread * spread - 4.0F * d * d, 0.0F)));
            const float highest = 1.0F - d * d / reach;
            if (highest < new_peak) {
                color *= highest / new_peak;
                new_peak = highest;
            }
        }
        const float peak = d * d / (1.0F - new_peak) - d + start;
        const float g = 1.0F - 1.0F / (desaturation * (peak - new_peak) + 1.0F);
        color = glm::max((color - glm::vec3(new_peak * g)) / (1.0F - g), glm::vec3(0.0F)) * (peak / new_peak);
    }

    const float low = std::min({ color.x, color.y, color.z });
    const float held = low < 0.04F ? std::sqrt(low / 6.25F) : low + 0.04F;
    return color + (held - low);
}

} // namespace MayaFlux::Kinesis
