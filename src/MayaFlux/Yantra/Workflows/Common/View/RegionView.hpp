#pragma once

#include "View.hpp"
#include "MayaFlux/Kakshya/Region/RegionGroup.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Mapped.hpp"

/**
 * @file RegionView.hpp
 * @brief The regions of one group as boxes along a stretch of frames.
 */

namespace MayaFlux::Yantra::Common {

/**
 * @class RegionView
 * @brief One RegionGroup in a box of a surface, its regions placed by their frames.
 *
 * Regions that overlap lie in different rows, each with its label where there is
 * room. It takes no input: whoever holds it asks at() what a press fell on and
 * says which region to draw as taken. The group is read when drawn, so build it
 * again when rows() changes. A region without coordinates is not shown.
 *
 * @code
 * RegionView lane(surface, group);
 * lane.build(View::Metrics::of(surface), box);
 * lane.draw({ 0, frames }, std::nullopt);
 * @endcode
 */
class MAYAFLUX_API RegionView {
public:
    RegionView(Portal::Forma::Surface surface, std::shared_ptr<Kakshya::RegionGroup> group);

    [[nodiscard]] const std::shared_ptr<Kakshya::RegionGroup>& group() const { return m_group; }

    /** @brief The rows the regions of a group need, at least one. */
    [[nodiscard]] static size_t rows(const Kakshya::RegionGroup& group);

    void build(const View::Metrics& metrics, const Kinesis::AABB2D& box);

    /** @brief Draw what lies in a stretch, with the region at an index lit. */
    void draw(const Stretch& shown, std::optional<size_t> taken);

    /** @brief The index of the region at a point while a stretch is shown. */
    [[nodiscard]] std::optional<size_t> at(glm::vec2 point, const Stretch& shown) const;

    void clear();

private:
    [[nodiscard]] float x_of(uint64_t frame, const Stretch& shown) const;

    Portal::Forma::Surface m_surface;
    std::shared_ptr<Kakshya::RegionGroup> m_group;
    View::Metrics m_metrics;
    Kinesis::AABB2D m_box {};
    Portal::Forma::Mapped<std::vector<float>> m_boxes;
    std::vector<View::Label> m_names;
    std::vector<uint32_t> m_elements;
};

} // namespace MayaFlux::Yantra::Common
