#pragma once

#include "MayaFlux/Kinesis/ColorSpace.hpp"

/**
 * @file Palette.hpp
 * @brief Colours by what they are for, made from a few chosen ones.
 *
 * Forma windows present in sRGB, so a colour handed to a vertex or to text is
 * linear. Write colours as they should look and let tone() decode them.
 */

namespace MayaFlux::Portal::Forma::Pastelle {

/** @brief An sRGB colour as 0xRRGGBB, linear and with this opacity. */
[[nodiscard]] inline glm::vec4 tone(uint32_t hex, float alpha = 1.0F)
{
    const glm::vec3 encoded {
        static_cast<float>((hex >> 16U) & 0xFFU) / 255.0F,
        static_cast<float>((hex >> 8U) & 0xFFU) / 255.0F,
        static_cast<float>(hex & 0xFFU) / 255.0F
    };
    return { Kinesis::srgb_to_linear(encoded), alpha };
}

/**
 * @struct PaletteSeed
 * @brief The colours a palette is made from, each sRGB as 0xRRGGBB.
 *
 * The defaults are neutral ink and warm paper: sage headings, blue for what is
 * chosen, ochre for branches.
 */
struct PaletteSeed {
    uint32_t ground { 0x090908 };
    uint32_t text { 0xEEEBE3 };
    uint32_t heading { 0x9FC4A9 };
    uint32_t chosen { 0x74B2EC };
    uint32_t branch { 0xD3A968 };
};

/**
 * @struct Palette
 * @brief Colours by role. All linear.
 */
struct Palette {
    glm::vec4 ground; ///< Under everything
    glm::vec4 mottle; ///< What a textured ground strays towards
    glm::vec4 well; ///< Where a value is held
    glm::vec4 control; ///< Something to press
    glm::vec4 edge; ///< Hairlines
    glm::vec4 text;
    glm::vec4 faded; ///< Secondary text
    glm::vec4 heading; ///< Headings, and a line followed
    glm::vec4 chosen; ///< What was picked or is lit
    glm::vec4 chosen_wash; ///< Behind it
    glm::vec4 chosen_edge;
    glm::vec4 on_chosen; ///< Text over chosen
    glm::vec4 branch; ///< A line that leaves another
};

/**
 * @brief A palette from a seed.
 *
 * The seed's own colours are kept. The rest are mixed between them as they look,
 * so a light ground under dark text works as a dark one under light: a well sits
 * beyond the ground away from the text, controls and hairlines step towards the
 * text, and text over the chosen colour is whichever of black or white leaning
 * stands apart from it.
 *
 * @code
 * const auto look = Pastelle::make_palette({ .chosen = 0xE0707A });
 * @endcode
 */
[[nodiscard]] inline Palette make_palette(const PaletteSeed& seed = {})
{
    const auto encoded = [](uint32_t hex) {
        return glm::vec3 {
            static_cast<float>((hex >> 16U) & 0xFFU),
            static_cast<float>((hex >> 8U) & 0xFFU),
            static_cast<float>(hex & 0xFFU)
        }
        / 255.0F;
    };
    const glm::vec3 ground = encoded(seed.ground);
    const glm::vec3 text = encoded(seed.text);
    const glm::vec3 chosen = encoded(seed.chosen);

    const auto between = [](glm::vec3 from, glm::vec3 to, float share) {
        return glm::vec4(Kinesis::srgb_to_linear(glm::clamp(from + (to - from) * share, 0.0F, 1.0F)), 1.0F);
    };
    const bool bright = glm::dot(chosen, glm::vec3(0.2126F, 0.7152F, 0.0722F)) > 0.45F;

    return {
        .ground = tone(seed.ground),
        .mottle = between(ground, text, 0.022F),
        .well = between(ground, text, -0.03F),
        .control = between(ground, text, 0.09F),
        .edge = between(ground, text, 0.17F),
        .text = tone(seed.text),
        .faded = between(text, ground, 0.43F),
        .heading = tone(seed.heading),
        .chosen = tone(seed.chosen),
        .chosen_wash = between(ground, chosen, 0.16F),
        .chosen_edge = between(ground, chosen, 0.42F),
        .on_chosen = between(chosen, glm::vec3(bright ? 0.0F : 1.0F), 0.9F),
        .branch = tone(seed.branch),
    };
}

} // namespace MayaFlux::Portal::Forma::Pastelle
