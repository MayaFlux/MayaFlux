#pragma once

#include <glm/vec2.hpp>

/**
 * @file GlyphShapes.hpp
 * @brief Icon outlines, each a simple polygon in a square from -1 to 1, y up.
 *
 * Rasterize with glyph_from_outlines() for a glyph, or draw them as polygons.
 * An icon of two parts is two outlines.
 */

namespace MayaFlux::Portal::Text {

inline constexpr std::array<glm::vec2, 3> k_play_shape { { { -0.6F, -0.85F }, { 0.8F, 0.0F }, { -0.6F, 0.85F } } };
inline constexpr std::array<glm::vec2, 4> k_stop_shape { { { -0.65F, -0.65F }, { 0.65F, -0.65F }, { 0.65F, 0.65F }, { -0.65F, 0.65F } } };
inline constexpr std::array<glm::vec2, 3> k_up_shape { { { -0.8F, -0.5F }, { 0.8F, -0.5F }, { 0.0F, 0.7F } } };
inline constexpr std::array<glm::vec2, 3> k_down_shape { { { -0.8F, 0.5F }, { 0.0F, -0.7F }, { 0.8F, 0.5F } } };
/** @brief The two parts of the restart icon, a bar and a triangle against it. */
inline constexpr std::array<glm::vec2, 4> k_bar_shape { { { -0.75F, -0.75F }, { -0.45F, -0.75F }, { -0.45F, 0.75F }, { -0.75F, 0.75F } } };
inline constexpr std::array<glm::vec2, 3> k_back_shape { { { 0.75F, -0.75F }, { 0.75F, 0.75F }, { -0.45F, 0.0F } } };
/** @brief The two triangles of the reverse icon. */
inline constexpr std::array<glm::vec2, 3> k_rewind_left_shape { { { 0.0F, -0.7F }, { 0.0F, 0.7F }, { -0.9F, 0.0F } } };
inline constexpr std::array<glm::vec2, 3> k_rewind_right_shape { { { 0.9F, -0.7F }, { 0.9F, 0.7F }, { 0.0F, 0.0F } } };

/** @brief A folder with its tab. */
inline constexpr std::array<glm::vec2, 6> k_folder_shape { {
    { -0.9F, -0.7F },
    { 0.9F, -0.7F },
    { 0.9F, 0.45F },
    { 0.0F, 0.45F },
    { -0.25F, 0.75F },
    { -0.9F, 0.75F },
} };

/** @brief The two parts of the refresh icon: three quarters of a ring, and the head at its start. */
inline constexpr std::array<glm::vec2, 26> k_turn_shape { {
    { 0.000F, 0.800F },
    { -0.306F, 0.739F },
    { -0.566F, 0.566F },
    { -0.739F, 0.306F },
    { -0.800F, 0.000F },
    { -0.739F, -0.306F },
    { -0.566F, -0.566F },
    { -0.306F, -0.739F },
    { 0.000F, -0.800F },
    { 0.306F, -0.739F },
    { 0.566F, -0.566F },
    { 0.739F, -0.306F },
    { 0.800F, 0.000F },
    { 0.520F, 0.000F },
    { 0.480F, -0.199F },
    { 0.368F, -0.368F },
    { 0.199F, -0.480F },
    { 0.000F, -0.520F },
    { -0.199F, -0.480F },
    { -0.368F, -0.368F },
    { -0.480F, -0.199F },
    { -0.520F, 0.000F },
    { -0.480F, 0.199F },
    { -0.368F, 0.368F },
    { -0.199F, 0.480F },
    { 0.000F, 0.520F },
} };
inline constexpr std::array<glm::vec2, 3> k_turn_head_shape { { { 0.0F, 1.0F }, { 0.45F, 0.66F }, { 0.0F, 0.32F } } };

} // namespace MayaFlux::Portal::Text
