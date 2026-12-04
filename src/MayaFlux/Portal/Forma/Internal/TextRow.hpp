#pragma once

#include "MayaFlux/Portal/Forma/Element.hpp"
#include "MayaFlux/Portal/Text/InkPress.hpp"

namespace MayaFlux::Buffers {
class FormaBuffer;
}

namespace MayaFlux::Portal::Forma {

class Surface;

}

namespace MayaFlux::Portal::Forma::internal {

[[nodiscard]] glm::vec4 row_idle_color();

[[nodiscard]] glm::vec4 row_hover_color();

/**
 * @brief Caption drawn for a row labelled @p label.
 */
[[nodiscard]] std::string row_caption(std::string_view label);

/**
 * @brief White text over @p background, laid out at @p dims pixels.
 */
[[nodiscard]] Text::PressParams row_press_params(glm::uvec2 dims, glm::vec4 background);

/**
 * @brief Register a clickable text row on @p surface.
 *
 * Draws @p label over the idle background and adds the element to the
 * surface's layer. The row is a slice of @p batch when one is given, otherwise
 * of the surface's shared buffer.
 *
 * @param surface Surface to register on.
 * @param label   Row text.
 * @param bounds  NDC region of the row.
 * @param dims    Pixel size to lay the text out at.
 * @param batch   Text-capable buffer to draw into as a slice, or empty for
 *                the surface's shared buffer.
 * @return Element id on the layer, and the row element for later set_text().
 */
[[nodiscard]] MAYAFLUX_API std::pair<uint32_t, std::shared_ptr<Element>> add_text_row(
    Surface& surface,
    std::string_view label,
    Kinesis::AABB2D bounds,
    glm::uvec2 dims,
    const std::shared_ptr<Buffers::FormaBuffer>& batch = {});

/**
 * @brief Set a row's text over a background, at the size it is laid out at.
 */
void paint_text_row(Element& row, std::string_view text, glm::vec4 background);

/**
 * @brief Highlight a row's background while the cursor is over it.
 */
void hover_text_row(
    Surface& surface,
    uint32_t id,
    const std::shared_ptr<Element>& row,
    std::string_view label);

} // namespace MayaFlux::Portal::Forma::internal
