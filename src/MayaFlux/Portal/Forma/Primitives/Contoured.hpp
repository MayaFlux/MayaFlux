#pragma once

#include "Geometry.hpp"

#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"

/**
 * @file Contoured.hpp
 * @brief A Form drawn from a closed ring: any shape, with any drawings along its boundary.
 *
 * Rounded panels, borders, lit edges and soft shadows are not settings. They
 * are drawings over a ring, given in the order they are painted:
 *
 * @code
 * const glm::vec2 pixel = 2.F / glm::vec2(surface.extent());
 * auto panel = contoured<bool>(
 *     [=](const bool&) { return Kinesis::rounded_rect_ring(box, 8.F * pixel, 8); },
 *     {
 *         banded(0.F, 16.F, [](glm::vec2, float t) { return glm::vec4(0.F, 0.F, 0.F, 0.4F * (1.F - t)); }, { 0.F, -5.F }),
 *         filled({ 0.14F, 0.15F, 0.19F, 1.F }),
 *         banded(-1.5F, 0.F, [](glm::vec2 n, float) { return glm::vec4(0.8F, 0.85F, 1.F, std::max(n.y, 0.F)); }),
 *     },
 *     pixel);
 * @endcode
 *
 * Distances and shifts are in multiples of the unit given, one pixel above.
 */

namespace MayaFlux::Portal::Forma::Geometry {

/** @brief One drawing over a ring: appends triangles for it. */
using RingDraw = std::function<void(std::span<const glm::vec2> ring, glm::vec2 unit, std::vector<Kakshya::Vertex>& out)>;

/**
 * @brief The inside of the ring in one color.
 * @param shift Moves the drawing without moving the ring.
 */
[[nodiscard]] MAYAFLUX_API RingDraw filled(glm::vec4 color, glm::vec2 shift = {});

/**
 * @brief A band along the ring, between two distances from it.
 *
 * Colors are taken at the ring's points and blend along each edge. A point's
 * normal halves the turn there, so a sharp corner shades between its two sides;
 * a ring with more points where it turns shades them apart.
 *
 * @param from  Distance of one side, negative inward.
 * @param to    Distance of the other.
 * @param shade Color at a boundary point, given its outward normal and 0 on the
 *              from side or 1 on the to side.
 * @param shift Moves the drawing without moving the ring.
 */
[[nodiscard]] MAYAFLUX_API RingDraw banded(float from, float to,
    std::function<glm::vec4(glm::vec2 normal, float side)> shade, glm::vec2 shift = {});

/**
 * @brief Run the drawings over a ring into an element: its vertices, bounds and hit region.
 *
 * Only the inside of the ring answers the pointer, whatever is drawn around it.
 */
MAYAFLUX_API void draw_contour(std::span<const glm::vec2> ring, std::span<const RingDraw> draws,
    glm::vec2 unit, std::vector<uint8_t>& out, Element& element);

/**
 * @brief A TRIANGLE_LIST Form that draws a ring of its state.
 *
 * @param ring  The boundary for a state. Any simple polygon.
 * @param draws Painted in order, each over the ones before.
 * @param unit  Length on each axis that counts as 1 in the drawings.
 */
template <typename S>
[[nodiscard]] Form<S> contoured(
    std::function<std::vector<glm::vec2>(const S&)> ring,
    std::vector<RingDraw> draws,
    glm::vec2 unit = glm::vec2(1.F))
{
    const size_t points = ring ? ring(S {}).size() : 0;
    const size_t capacity = std::max<size_t>(4096, draws.size() * points * 6 * sizeof(Kakshya::MeshVertex));

    GeometryFn<S> geometry = [ring = std::move(ring), draws = std::move(draws), unit](
                                 S state, std::vector<uint8_t>& out, Element& element) {
        draw_contour(ring(state), draws, unit, out, element);
    };
    return { std::move(geometry), Graphics::PrimitiveTopology::TRIANGLE_LIST, capacity };
}

} // namespace MayaFlux::Portal::Forma::Geometry
