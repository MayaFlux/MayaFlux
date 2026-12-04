#pragma once

#include "Mapped.hpp"

#include "MayaFlux/Kinesis/Morphology.hpp"
#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Kinesis/Spatial/HitRegion.hpp"
#include "MayaFlux/Portal/Forma/Element.hpp"
#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"

namespace MayaFlux::Portal::Forma {

/**
 * @brief The spatial fields of an Element as one value: Kinesis::HitRegion2D.
 *
 * Any factory may produce one, rectangular or not. bounds must circumscribe
 * contains, because Layer rejects outside bounds before asking contains.
 */
using Containment = Kinesis::HitRegion2D;

/**
 * @brief Write a hit region onto an element.
 * @note clip is written only when the region carries one, so a clip set by a
 * container such as Scrollable survives.
 */
inline void apply_containment(Element& element, const Containment& hit)
{
    element.with_containment(hit);
}

/**
 * @brief A geometry function that draws a value and claims a fixed containment.
 *
 * @tparam T State type the draw callable reads.
 * @param draw Writes the vertex bytes for a value.
 * @param region Written onto the element on every draw.
 */
template <typename T>
[[nodiscard]] GeometryFn<T> geometry_with_containment(
    std::function<void(const T&, std::vector<uint8_t>&)> draw, Containment region)
{
    return [draw = std::move(draw), region = std::move(region)](
               T value, std::vector<uint8_t>& out, Element& element) {
        draw(value, out);
        apply_containment(element, region);
    };
}

/** @brief The rectangle itself as bounds, with no containment test. */
[[nodiscard]] inline Containment rect_containment(Kinesis::AABB2D region)
{
    return Containment { .bounds = region };
}

/**
 * @brief Hit region derived from placed vertex positions.
 *
 * Triangle topologies hit inside any non-degenerate triangle. Other
 * topologies get the circumscribing box as bounds only. In both cases the box
 * of all positions is the bounds.
 *
 * @param positions Placed positions in NDC.
 * @param topology Primitive topology the positions are drawn with.
 */
[[nodiscard]] inline Containment containment_of(
    std::span<const glm::vec2> positions, Graphics::PrimitiveTopology topology)
{
    Containment hit;
    if (positions.empty())
        return hit;
    hit.bounds = Kinesis::aabb(positions);

    using Topology = Graphics::PrimitiveTopology;
    if (positions.size() < 3)
        return hit;
    if (topology == Topology::TRIANGLE_LIST)
        hit.contains = Kinesis::triangle_list_bounds(positions);
    else if (topology == Topology::TRIANGLE_STRIP)
        hit.contains = Kinesis::triangle_strip_bounds(positions);
    else if (topology == Topology::TRIANGLE_FAN)
        hit.contains = Kinesis::triangle_fan_bounds(positions);
    return hit;
}

} // namespace MayaFlux::Portal::Forma
