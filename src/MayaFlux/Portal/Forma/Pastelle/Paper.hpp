#pragma once

#include "Ground.hpp"
#include "Palette.hpp"

#include <random>

/**
 * @file Paper.hpp
 * @brief A ground of handmade paper: mottling bent on itself, veins, fibres, flecks and grain.
 */

namespace MayaFlux::Portal::Forma::Pastelle {

/**
 * @struct Paper
 * @brief The paper ground and how busy it is. Colours are linear, as a Palette holds them.
 *
 * Lengths are in pixels. A strength of zero leaves that part out.
 *
 * @code
 * const auto look = Pastelle::make_palette();
 * const auto id = Pastelle::ground(surface, Pastelle::Paper {
 *     .base = look.ground, .shade = look.mottle, .thread = look.edge, .fibres = 0.9F });
 * @endcode
 */
struct Paper {
    static constexpr const char* k_shader = "pastelle_paper.frag.spv";

    glm::vec4 base { make_palette().ground };
    glm::vec4 shade { make_palette().mottle }; ///< What the mottling strays towards
    glm::vec4 thread { make_palette().control }; ///< Veins, fibres and flecks. Keep it near base under text

    float mottle { 240.0F }; ///< Size of the largest mottle
    uint32_t detail { 5 }; ///< Octaves of mottle, 1 to 8, each half the size of the last
    float warp { 1.4F }; ///< How far the noise bends itself, in mottles
    float veins { 0.55F }; ///< Strength of the thin branching lines
    float fibres { 0.7F }; ///< Strength of the strands
    float fibre_length { 46.0F };
    float fibre_width { 2.4F };
    float flecks { 0.5F }; ///< Strength of the specks
    float grain { 0.006F }; ///< How far single pixels stray, in sRGB
    std::optional<float> seed; ///< Another each time when unset

    /** @brief As pastelle_paper.frag declares them. */
    struct Constants {
        glm::vec4 base; ///< sRGB
        glm::vec4 shade;
        glm::vec4 thread;
        glm::vec4 body; ///< mottle, warp, veins, detail
        glm::vec4 strands; ///< fibres, fibre length, fibre width, flecks
        glm::vec4 rest; ///< grain, seed
    };

    [[nodiscard]] Constants constants() const
    {
        const auto encoded = [](const glm::vec4& color) {
            return glm::vec4(Kinesis::linear_to_srgb(glm::vec3(color)), 1.0F);
        };
        float chosen = seed.value_or(0.0F);
        if (!seed) {
            std::random_device entropy;
            chosen = std::uniform_real_distribution<float>(0.0F, 289.0F)(entropy);
        }
        return {
            .base = encoded(base),
            .shade = encoded(shade),
            .thread = encoded(thread),
            .body = { mottle, warp, veins, static_cast<float>(detail) },
            .strands = { fibres, fibre_length, fibre_width, flecks },
            .rest = { grain, chosen, 0.0F, 0.0F },
        };
    }
};

} // namespace MayaFlux::Portal::Forma::Pastelle
