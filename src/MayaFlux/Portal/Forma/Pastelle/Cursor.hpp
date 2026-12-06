#pragma once

#include "MayaFlux/Portal/Text/Icons.hpp"

#include "MayaFlux/Core/GlobalGraphicsInfo.hpp"

/**
 * @file Cursor.hpp
 * @brief Pictures for the window cursor, made from outlines.
 */

namespace MayaFlux::Portal::Forma::Pastelle {

/**
 * @brief A cursor picture drawn from outlines, with an edge so it shows on any ground.
 *
 * The outlines are closed polygons in a square from -1 to 1, y up, filled by nonzero
 * winding as Text::glyph_from_outlines() fills them, so any outline will do, those of
 * Text/GlyphShapes.hpp included. The shape is made smaller inside the picture to leave
 * room for the edge. Needs Portal::Text running.
 *
 * @code
 * auto cursor = Pastelle::cursor_image({ outline }, { -0.6F, 0.9F });
 * surface.set_cursor(cursor);
 * @endcode
 *
 * @param outlines Parts of the shape.
 * @param hotspot  Where the pointer is, in the outlines' own square. It need not lie on them.
 * @param size     Side in logical pixels, 8 to 128.
 * @param scale    Pixels to a logical pixel, 1 to 4. The picture is size * scale pixels a side
 *                 and carries the scale, so a window that shows it at a doubled display makes it
 *                 the size asked for.
 * @param fill     Colour of the shape, straight alpha.
 * @param edge     Colour of the edge, straight alpha, about one 16th of the side wide.
 * @throws std::invalid_argument When an outline is not valid for Text::glyph_from_outlines(), the
 *         hotspot is outside the square, or size or scale is out of range.
 * @throws std::runtime_error When Portal::Text is not running.
 */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<const Core::CursorImage> cursor_image(
    std::initializer_list<std::span<const glm::vec2>> outlines,
    glm::vec2 hotspot,
    uint32_t size = 32,
    uint32_t scale = 1,
    const glm::vec4& fill = { 1.0F, 1.0F, 1.0F, 1.0F },
    const glm::vec4& edge = { 0.0F, 0.0F, 0.0F, 1.0F });

/**
 * @brief A cursor picture from an icon of the icon font, with an edge so it shows on any ground.
 *
 * Null, which is the system arrow when given to Surface::set_cursor(), where there is no icon font
 * (Portal::Text::load_icon_font()). The icon is drawn the largest that the margin of the edge allows.
 * Parameters are those of the outline overload.
 */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<const Core::CursorImage> cursor_image(
    Text::Icon which,
    glm::vec2 hotspot,
    uint32_t size = 32,
    uint32_t scale = 1,
    const glm::vec4& fill = { 1.0F, 1.0F, 1.0F, 1.0F },
    const glm::vec4& edge = { 0.0F, 0.0F, 0.0F, 1.0F });

} // namespace MayaFlux::Portal::Forma::Pastelle
