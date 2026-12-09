#pragma once

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Palette.hpp"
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
 * @brief Boxes, lines of text and icons placed on a surface, in the colours of palette().
 *
 * Each call that places something is given the list of ids it adds to, so that its
 * caller can take it all off with Surface::destroy().
 */
namespace View {

    /** @brief Sizes on a surface, from its extent and the default font. */
    struct MAYAFLUX_API Metrics {
        glm::vec2 pixel { 0.0F };
        glm::vec2 margin { 0.0F };
        glm::vec2 pad { 0.0F };
        glm::vec2 gap { 0.0F };
        float row { 0.06F };
        float line { 0.05F };

        [[nodiscard]] static Metrics of(const Portal::Forma::Surface& surface);

        /** @brief The width a button holding this text takes. */
        [[nodiscard]] float width_of(const std::string& content) const;
    };

    /** @brief A line of text on a surface. */
    struct Label {
        Portal::Forma::Element element;
        uint32_t id {};
    };

    /** @brief A filled rounded box that takes no input. @return Its id, also added to @p owned. */
    MAYAFLUX_API uint32_t dress(Portal::Forma::Surface& surface, std::vector<uint32_t>& owned,
        const Kinesis::AABB2D& box, const glm::vec4& color, float radius);

    /** @brief One line of text centred up and down within a box and set in from its left. */
    MAYAFLUX_API Label label(Portal::Forma::Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
        const Kinesis::AABB2D& box, const std::string& content, const glm::vec4& color = palette().text);

    MAYAFLUX_API void relabel(Portal::Forma::Surface& surface, const Metrics& metrics, Label& text,
        const Kinesis::AABB2D& box, const std::string& content);

    /**
     * @brief @p text broken at its spaces by Portal::Text::fit_lines() into lines that each fit @p width as Metrics::width_of measures it, at most
     *        @p most of them, the last ending ".." where the text was cut short.
     */
    [[nodiscard]] MAYAFLUX_API std::vector<std::string> wrapped(const Metrics& metrics, const std::string& text, float width, size_t most);

    /**
     * @brief Which rows of a list are shaded so that its rows can be told apart: the second, fourth and so on of each
     *        run of rows that are values. A row that is not a value, such as a heading, ends a run.
     * @param value Whether each row is a value.
     * @return Whether each row is shaded, the same length.
     */
    [[nodiscard]] MAYAFLUX_API std::vector<bool> shaded_rows(const std::vector<bool>& value);

    /** @brief A box with text that calls @p act on a left press. */
    MAYAFLUX_API Label button(Portal::Forma::Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
        const Kinesis::AABB2D& box, const std::string& content, std::function<void()> act,
        const glm::vec4& color = palette().control);

    /**
     * @brief A filled icon centred in a box, as tall as most of it. It takes no input.
     * @return Its id, also added to @p owned.
     */
    MAYAFLUX_API uint32_t glyph(Portal::Forma::Surface& surface, std::vector<uint32_t>& owned,
        const Kinesis::AABB2D& box, std::span<const glm::vec2> shape);

    /**
     * @class Tip
     * @brief A few lines of text in a framed box beside whatever is hovered, which takes no input.
     *
     * show() it when the pointer enters something and hide() it when it leaves. It is placed after what it covers, so
     * it is drawn over it. It is not kept while a view lays itself out again: hide() it from every layout and when the
     * view is cleared.
     *
     * @code
     * View::Tip tip;
     * tip.show(surface, metrics, row_box, view_box, "What this row does.");
     * tip.hide(surface);
     * @endcode
     */
    class MAYAFLUX_API Tip {
    public:
        /**
         * @param beside What is hovered. The box stands below it, or above it where there is no room below.
         * @param within Where the box may stand.
         * @param text What to say; wrapped to a width of its own.
         */
        void show(Portal::Forma::Surface& surface, const Metrics& metrics, const Kinesis::AABB2D& beside,
            const Kinesis::AABB2D& within, const std::string& text);

        void hide(Portal::Forma::Surface& surface);

    private:
        std::vector<uint32_t> m_ids;
    };

    /**
     * @class Scrollbar
     * @brief A bar along a track that shows how far down something is scrolled and how much of it shows, and scrolls it when pressed or dragged.
     *
     * A press or drag on the track puts the middle of the bar where the pointer is. The wheel over it scrolls a list by a row.
     * It stays on the surface while a view lays itself out again, so a drag is not lost when the layout is made anew:
     * place() it from every layout, after the elements of the view, and remove() it when the view is cleared. A view
     * that has nothing to scroll hides it.
     *
     * @code
     * View::Scrollbar bar;
     * bar.place(surface, track, first, count, fit, [](size_t row) { });
     * @endcode
     */
    class MAYAFLUX_API Scrollbar {
    public:
        /**
         * @param track Where the bar travels.
         * @param shown How far down it is and how much of the whole shows, each from 0 to 1.
         * @param moved Called with where along the track the pointer is, 0 at the top and 1 at the bottom.
         */
        void place(Portal::Forma::Surface& surface, const Kinesis::AABB2D& track, glm::vec2 shown,
            std::function<void(float)> moved);

        /**
         * @brief As above for a list of @p count rows of which @p fit show from row @p first. Hidden when all of them fit.
         * @param moved Called with the row to show first.
         */
        void place(Portal::Forma::Surface& surface, const Kinesis::AABB2D& track, size_t first, size_t count, size_t fit,
            std::function<void(size_t)> moved);

        void hide(Portal::Forma::Surface& surface);

        /** @brief Take it off the surface. It can be placed again. */
        void remove(Portal::Forma::Surface& surface);

    private:
        struct Held;
        std::shared_ptr<Held> m_held;
    };

} // namespace View

} // namespace MayaFlux::Yantra::Common
