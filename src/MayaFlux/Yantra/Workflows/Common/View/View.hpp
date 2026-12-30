#pragma once

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Dressing.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Palette.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Scrollbar.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"
#include "MayaFlux/Portal/Text/GlyphShapes.hpp"
#include "MayaFlux/Portal/Text/Icons.hpp"

/**
 * @file View.hpp
 * @brief What the views draw with: sizes on a surface, boxes, lines of text and icons.
 */

namespace MayaFlux::Yantra::Common {

/** @brief Positions [first, end) along whatever a view lays out in order, such as the frames of a stream. */
using Stretch = std::pair<uint64_t, uint64_t>;

/** @brief The colours of the views. What is plotted keeps colours of its own. */
[[nodiscard]] inline const Portal::Forma::Pastelle::Palette& palette()
{
    static const Portal::Forma::Pastelle::Palette made = Portal::Forma::Pastelle::make_palette();
    return made;
}

using Portal::Text::k_back_shape;
using Portal::Text::k_bar_shape;
using Portal::Text::k_down_shape;
using Portal::Text::k_play_shape;
using Portal::Text::k_rewind_left_shape;
using Portal::Text::k_rewind_right_shape;
using Portal::Text::k_stop_shape;
using Portal::Text::k_up_shape;

/**
 * @brief What Portal::Forma::Pastelle places on a surface, in the colours of palette() unless given others.
 *
 * Each call that places something is given the list of ids it adds to, so that its
 * caller can take it all off with Surface::destroy().
 */
namespace View {

    using Portal::Forma::Scrollbar;
    using Portal::Forma::Pastelle::dress;
    using Portal::Forma::Pastelle::Label;
    using Portal::Forma::Pastelle::Metrics;
    using Portal::Forma::Pastelle::Tip;
    using Portal::Forma::Pastelle::wrapped;

    /** @brief One line of text centred up and down within a box and set in from its left. */
    inline Label label(Portal::Forma::Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
        const Kinesis::AABB2D& box, const std::string& content, const glm::vec4& color = palette().text)
    {
        return Portal::Forma::Pastelle::label(surface, metrics, owned, box, content, color);
    }

    inline void relabel(Portal::Forma::Surface& surface, const Metrics& metrics, Label& text,
        const Kinesis::AABB2D& box, const std::string& content)
    {
        Portal::Forma::Pastelle::relabel(surface, metrics, text, box, content, { 0.88F, 0.88F, 0.9F, 1.0F });
    }

    /** @brief A box with text that calls @p act on a left press. */
    inline Label button(Portal::Forma::Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
        const Kinesis::AABB2D& box, const std::string& content, std::function<void()> act,
        const glm::vec4& color = palette().control)
    {
        return Portal::Forma::Pastelle::button(surface, metrics, owned, box, content, std::move(act), color, palette().text);
    }

    /**
     * @brief A filled icon centred in a box, as tall as most of it. It takes no input.
     * @return Its id, also added to @p owned.
     */
    inline uint32_t glyph(Portal::Forma::Surface& surface, std::vector<uint32_t>& owned,
        const Kinesis::AABB2D& box, std::span<const glm::vec2> shape)
    {
        return Portal::Forma::Pastelle::glyph(surface, owned, box, shape, palette().text);
    }

    /**
     * @brief Which rows of a list are shaded so that its rows can be told apart: the second, fourth and so on of each
     *        run of rows that are values. A row that is not a value, such as a heading, ends a run.
     * @param value Whether each row is a value.
     * @return Whether each row is shaded, the same length.
     */
    [[nodiscard]] MAYAFLUX_API std::vector<bool> shaded_rows(const std::vector<bool>& value);

} // namespace View

} // namespace MayaFlux::Yantra::Common
