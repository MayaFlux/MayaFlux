#pragma once

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"

/**
 * @file Shapes.hpp
 * @brief Small still drawings placed on a surface, and the points of a branch.
 *
 * Each placed one takes no input until set interactive on the layer and is taken
 * away with Surface::destroy. All but images go into the surface's shared buffer
 * and draw in the order placed.
 */

namespace MayaFlux::Core {
class VKImage;
}

namespace MayaFlux::Portal::Forma {
class Surface;
}

namespace MayaFlux::Portal::Forma::Pastelle {

/** @brief A rounded box, its corners in pixels, with a hairline just inside its edge. */
[[nodiscard]] MAYAFLUX_API uint32_t framed(Surface& surface, const Kinesis::AABB2D& box,
    const glm::vec4& face, const glm::vec4& edge, float radius);

/** @brief A disc of a radius in pixels. */
[[nodiscard]] MAYAFLUX_API uint32_t disc(Surface& surface, glm::vec2 at, float radius, const glm::vec4& color);

/**
 * @brief A glyph of the default atlas on its own, centred in a box: an icon.
 *
 * For one added with Text::GlyphAtlas::add_glyph(), or any character the font
 * holds. It is scaled to the box, so make it near the size it will show at.
 *
 * @param share Half the glyph's longer side against the box's height.
 * @return Its element, or nothing when there is no atlas or no such glyph.
 */
[[nodiscard]] MAYAFLUX_API std::optional<uint32_t> place_glyph(Surface& surface, const Kinesis::AABB2D& box,
    uint32_t codepoint, const glm::vec4& tint, float share = 0.34F);

/**
 * @brief A texture in full colour, centred in a box and keeping its proportions.
 *
 * It has a buffer of its own, which draws over the shared one.
 *
 * @param tint Multiplies the image. White shows it as it is.
 * @param share Half the image's longer side against the box's height.
 * @throws std::invalid_argument When there is no image.
 */
[[nodiscard]] MAYAFLUX_API uint32_t place_image(Surface& surface, const Kinesis::AABB2D& box,
    const std::shared_ptr<Core::VKImage>& image, const glm::vec4& tint, float share = 0.5F);

/**
 * @brief The points of a line that goes down from one lane and across into another,
 *        as a branch leaves a trunk. @p steps segments, so steps + 1 points.
 */
[[nodiscard]] MAYAFLUX_API std::vector<glm::vec2> branch_path(glm::vec2 from, glm::vec2 to, size_t steps = 8);

} // namespace MayaFlux::Portal::Forma::Pastelle
