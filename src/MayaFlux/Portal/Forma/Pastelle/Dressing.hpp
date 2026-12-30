#pragma once

#include "Palette.hpp"

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Portal/Forma/Element.hpp"

/**
 * @file Dressing.hpp
 * @brief Sizes on a surface, and boxes, lines of text and icons placed on it in the colours given.
 *
 * Each call that places something is given the list of ids it adds to, so that its caller can take it all
 * off with Surface::destroy(). Everything goes into the surface's shared buffer and draws in the order placed.
 */

namespace MayaFlux::Portal::Forma {
class Surface;
}

namespace MayaFlux::Portal::Forma::Pastelle {

/** @brief Sizes on a surface, from its extent and the default font. */
struct MAYAFLUX_API Metrics {
    glm::vec2 pixel { 0.0F };
    glm::vec2 margin { 0.0F };
    glm::vec2 pad { 0.0F };
    glm::vec2 gap { 0.0F };
    float row { 0.06F };
    float line { 0.05F };

    [[nodiscard]] static Metrics of(const Surface& surface);

    /** @brief The width a button holding this text takes. */
    [[nodiscard]] float width_of(const std::string& content) const;
};

/** @brief A line of text on a surface. */
struct Label {
    Element element;
    uint32_t id {};
};

/**
 * @brief A filled rounded box that takes no input.
 * @param radius Of its corners, in pixels.
 * @return Its id, also added to @p owned.
 */
MAYAFLUX_API uint32_t dress(Surface& surface, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, const glm::vec4& color, float radius);

/** @brief One line of text centred up and down within a box and set in from its left, cut to fit it. */
MAYAFLUX_API Label label(Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, const std::string& content, const glm::vec4& color);

/** @brief Change what a label says and where it stands. */
MAYAFLUX_API void relabel(Surface& surface, const Metrics& metrics, Label& text,
    const Kinesis::AABB2D& box, const std::string& content, const glm::vec4& color);

/**
 * @brief @p text broken at its spaces by Portal::Text::fit_lines() into lines that each fit @p width as Metrics::width_of measures it, at most
 *        @p most of them, the last ending ".." where the text was cut short.
 */
[[nodiscard]] MAYAFLUX_API std::vector<std::string> wrapped(const Metrics& metrics, const std::string& text, float width, size_t most);

/** @brief A box with text that calls @p act on a left press. */
MAYAFLUX_API Label button(Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, const std::string& content, std::function<void()> act,
    const glm::vec4& face, const glm::vec4& color);

/**
 * @brief A filled icon centred in a box, as tall as most of it. It takes no input.
 * @param shape Its outline, such as those of Portal::Text::GlyphShapes.hpp.
 * @return Its id, also added to @p owned.
 */
MAYAFLUX_API uint32_t glyph(Surface& surface, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, std::span<const glm::vec2> shape, const glm::vec4& color);

/**
 * @class Tip
 * @brief A few lines of text in a framed box beside whatever is hovered, which takes no input.
 *
 * show() it when the pointer enters something and hide() it when it leaves. It is placed after what it covers, so
 * it is drawn over it. It is not kept while a view lays itself out again: hide() it from every layout and when the
 * view is cleared.
 *
 * @code
 * Pastelle::Tip tip;
 * tip.show(surface, metrics, row_box, view_box, "What this row does.");
 * tip.hide(surface);
 * @endcode
 */
class MAYAFLUX_API Tip {
public:
    /** @brief In the colours of make_palette(). */
    Tip() = default;

    explicit Tip(const Palette& look)
        : m_look(look)
    {
    }

    /**
     * @param beside What is hovered. The box stands below it, or above it where there is no room below.
     * @param within Where the box may stand.
     * @param text What to say; wrapped to a width of its own.
     */
    void show(Surface& surface, const Metrics& metrics, const Kinesis::AABB2D& beside,
        const Kinesis::AABB2D& within, const std::string& text);

    void hide(Surface& surface);

private:
    std::vector<uint32_t> m_ids;
    std::optional<Palette> m_look;
};

} // namespace MayaFlux::Portal::Forma::Pastelle
