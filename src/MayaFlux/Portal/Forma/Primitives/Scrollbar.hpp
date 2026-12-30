#pragma once

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"

namespace MayaFlux::Portal::Forma {

class Surface;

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
 * Scrollbar bar;
 * bar.place(surface, track, first, count, fit, [](size_t row) { });
 * @endcode
 */
class MAYAFLUX_API Scrollbar {
public:
    /** @brief In the colours of Pastelle::make_palette(). */
    Scrollbar() = default;

    explicit Scrollbar(const glm::vec4& color)
        : m_color(color)
    {
    }

    /**
     * @param track Where the bar travels.
     * @param shown How far down it is and how much of the whole shows, each from 0 to 1.
     * @param moved Called with where along the track the pointer is, 0 at the top and 1 at the bottom.
     */
    void place(Surface& surface, const Kinesis::AABB2D& track, glm::vec2 shown, std::function<void(float)> moved);

    /**
     * @brief As above for a list of @p count rows of which @p fit show from row @p first. Hidden when all of them fit.
     * @param moved Called with the row to show first.
     */
    void place(Surface& surface, const Kinesis::AABB2D& track, size_t first, size_t count, size_t fit,
        std::function<void(size_t)> moved);

    void hide(Surface& surface);

    /** @brief Take it off the surface. It can be placed again. */
    void remove(Surface& surface);

private:
    struct Held;
    std::shared_ptr<Held> m_held;
    std::optional<glm::vec4> m_color;
};

} // namespace MayaFlux::Portal::Forma
