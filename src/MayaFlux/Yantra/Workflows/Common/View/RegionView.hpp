#pragma once

#include "View.hpp"
#include "MayaFlux/Kakshya/Region/RegionGroup.hpp"
#include "MayaFlux/Kakshya/Region/RegionSegment.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Mapped.hpp"

/**
 * @file RegionView.hpp
 * @brief The regions of one group, or the spans of a list of segments, as boxes along a stretch of frames.
 */

namespace MayaFlux::Yantra::Common {

/**
 * @class RegionView
 * @brief One RegionGroup, or one list of segments, in a box of a surface, placed by their frames.
 *
 * Regions that overlap lie in different rows, each with its label where there is
 * room. Segments lie in one row whatever their overlap, each over the span it
 * covers, a later one over an earlier, in the colour @p tint gives its span, or
 * the colour of regions without one. It takes no input: whoever holds it asks
 * at() what a press fell on and says which one to draw as taken. What it shows is
 * read when drawn, so build it again when rows() changes. A region without
 * coordinates is not shown.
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

    /** @brief The colour of the frames [first, end). */
    using Tint = std::function<glm::vec3(uint64_t, uint64_t)>;

    RegionView(Portal::Forma::Surface surface, std::shared_ptr<std::vector<Kakshya::RegionSegment>> segments, Tint tint = {});

    /** @brief The group shown, or null when it shows segments. */
    [[nodiscard]] const std::shared_ptr<Kakshya::RegionGroup>& group() const { return m_group; }

    /** @brief The segments shown, or null when it shows a group. */
    [[nodiscard]] const std::shared_ptr<std::vector<Kakshya::RegionSegment>>& segments() const { return m_segments; }

    /** @brief The rows the regions of a group need, at least one. */
    [[nodiscard]] static size_t rows(const Kakshya::RegionGroup& group);

    /** @brief The rows a list of segments takes: one. */
    [[nodiscard]] static size_t rows(const std::vector<Kakshya::RegionSegment>& segments);

    void build(const View::Metrics& metrics, const Kinesis::AABB2D& box);

    /** @brief Draw what lies in a stretch, with the region at an index lit. */
    void draw(const Stretch& shown, std::optional<size_t> taken);

    /** @brief The index of the region or segment at a point while a stretch is shown. */
    [[nodiscard]] std::optional<size_t> at(glm::vec2 point, const Stretch& shown) const;

    void clear();

private:
    [[nodiscard]] float x_of(uint64_t frame, const Stretch& shown) const;

    Portal::Forma::Surface m_surface;
    std::shared_ptr<Kakshya::RegionGroup> m_group;
    std::shared_ptr<std::vector<Kakshya::RegionSegment>> m_segments;
    Tint m_tint;

    /** Call @p body with the regions shown: the group's own, or what each segment covers. */
    template <typename Body>
    decltype(auto) with_shown(Body&& body) const;

    [[nodiscard]] size_t count() const;
    View::Metrics m_metrics;
    Kinesis::AABB2D m_box {};
    Portal::Forma::Mapped<std::vector<float>> m_boxes;
    std::vector<View::Label> m_names;
    std::vector<uint32_t> m_elements;
};

} // namespace MayaFlux::Yantra::Common
