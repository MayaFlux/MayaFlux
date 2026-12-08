#include "RegionView.hpp"

#include "MayaFlux/Kinesis/Discrete/IntervalScan.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Primitives/FormFactory.hpp"
#include "MayaFlux/Yantra/Data/RegionCarrier.hpp"

namespace MayaFlux::Yantra::Common {

namespace Forma = Portal::Forma;

namespace {

    constexpr size_t k_names = 32;

    bool placed(const Kakshya::Region& region)
    {
        return !region.start_coordinates.empty() && !region.end_coordinates.empty();
    }

    /** The row of each region by its index. One without coordinates takes none and is given 0. */
    std::vector<size_t> rows_by_region(std::span<const Kakshya::Region> regions)
    {
        std::vector<std::pair<uint64_t, uint64_t>> spans;
        std::vector<size_t> of;
        for (size_t i = 0; i < regions.size(); ++i) {
            const auto& region = regions[i];
            if (placed(region)) {
                spans.emplace_back(region.start_coordinates[0], region.end_coordinates[0]);
                of.push_back(i);
            }
        }
        const auto stacked = Kinesis::Discrete::stack_intervals(spans);
        std::vector<size_t> out(regions.size(), 0);
        for (size_t i = 0; i < stacked.size(); ++i) {
            out[of[i]] = stacked[i];
        }
        return out;
    }

    size_t rows_of(std::span<const Kakshya::Region> regions)
    {
        const auto row_of = rows_by_region(regions);
        return row_of.empty() ? 1 : std::ranges::max(row_of) + 1;
    }

}

RegionView::RegionView(Forma::Surface surface, std::shared_ptr<Kakshya::RegionGroup> group)
    : m_surface(std::move(surface))
    , m_group(std::move(group))
{
}

RegionView::RegionView(Forma::Surface surface, std::shared_ptr<std::vector<Kakshya::RegionSegment>> segments, Tint tint)
    : m_surface(std::move(surface))
    , m_segments(std::move(segments))
    , m_tint(std::move(tint))
{
}

template <typename Body>
decltype(auto) RegionView::with_shown(Body&& body) const
{
    if (m_segments) {
        return with_covered(*m_segments, std::forward<Body>(body));
    }
    if (m_group) {
        return with_covered(*m_group, std::forward<Body>(body));
    }
    return std::forward<Body>(body)(std::span<const Kakshya::Region> {});
}

size_t RegionView::count() const
{
    return m_segments ? m_segments->size() : (m_group ? m_group->regions.size() : 0);
}

size_t RegionView::rows(const Kakshya::RegionGroup& group)
{
    return with_covered(group, [](std::span<const Kakshya::Region> regions) { return rows_of(regions); });
}

size_t RegionView::rows(const std::vector<Kakshya::RegionSegment>& /*segments*/)
{
    return 1;
}

void RegionView::build(const View::Metrics& metrics, const Kinesis::AABB2D& box)
{
    clear();
    m_metrics = metrics;
    m_box = box;
    m_boxes = Forma::create_element<std::vector<float>>(m_surface, Forma::Geometry::tinted_boxes(m_metrics.pixel, m_segments ? 0.0F : 3.0F),
        std::vector<float> {}, Portal::Graphics::PrimitiveTopology::TRIANGLE_LIST);
    m_surface.layer().set_interactive(m_boxes.element.id, false);
    m_elements.push_back(m_boxes.element.id);
    if (m_segments) {
        return;
    }
    for (size_t i = 0; i < std::min(k_names, count()); ++i) {
        m_names.push_back(View::label(m_surface, m_metrics, m_elements, m_box, " "));
    }
}

float RegionView::x_of(uint64_t frame, const Stretch& shown) const
{
    const double span = std::max(static_cast<double>(shown.second - shown.first), 1.0);
    const double along = (static_cast<double>(frame) - static_cast<double>(shown.first)) / span;
    return m_box.min.x + static_cast<float>(std::clamp(along, 0.0, 1.0)) * m_box.width();
}

void RegionView::draw(const Stretch& shown, std::optional<size_t> taken)
{
    if (m_elements.empty()) {
        return;
    }
    with_shown([&](std::span<const Kakshya::Region> regions) {
        const auto row_of = m_segments ? std::vector<size_t>(regions.size(), 0) : rows_by_region(regions);
        const size_t count = m_segments ? 1 : rows_of(regions);
        const float tall = m_box.height() / static_cast<float>(count);
        const float between = count > 1 ? m_metrics.pixel.y : 0.0F;

        std::vector<float> boxes;
        size_t named = 0;
        for (size_t i = 0; i < regions.size(); ++i) {
            const auto& region = regions[i];
            if (!placed(region) || region.end_coordinates[0] + 1 <= shown.first || region.start_coordinates[0] >= shown.second) {
                continue;
            }
            const float from = x_of(region.start_coordinates[0], shown);
            const float to = std::max(x_of(region.end_coordinates[0] + 1, shown), from + m_metrics.pixel.x);
            const float top = m_box.max.y - tall * static_cast<float>(row_of[i]);
            const float bottom = top - tall + between;
            glm::vec4 color = taken == i ? palette().chosen_edge : palette().chosen_wash;
            if (m_tint && taken != i) {
                color = glm::vec4(m_tint(region.start_coordinates[0], region.end_coordinates[0] + 1), 1.0F);
            }
            boxes.insert(boxes.end(), { from, to, bottom, top, color.r, color.g, color.b });

            std::string text = region.label.value_or("");
            const auto fits = [&](const std::string& shown_text) {
                return m_metrics.width_of(shown_text) - 8.0F * m_metrics.pixel.x < to - from;
            };
            if (!text.empty() && !fits(text)) {
                const auto last = text.find_last_of(' ');
                text = last == std::string::npos ? std::string {} : text.substr(last + 1);
            }
            if (!text.empty() && named < m_names.size() && fits(text)) {
                View::relabel(m_surface, m_metrics, m_names[named], { .min = { from, bottom }, .max = { to, top } }, text);
                m_surface.layer().set_visible(m_names[named].id, true);
                ++named;
            }
        }
        for (; named < m_names.size(); ++named) {
            m_surface.layer().set_visible(m_names[named].id, false);
        }
        m_boxes.state->write(std::move(boxes));
        m_boxes.sync(&m_surface.layer());
    });
}

std::optional<size_t> RegionView::at(glm::vec2 point, const Stretch& shown) const
{
    if (point.x < m_box.min.x || point.x > m_box.max.x || point.y <= m_box.min.y || point.y > m_box.max.y) {
        return std::nullopt;
    }
    return with_shown([&](std::span<const Kakshya::Region> regions) -> std::optional<size_t> {
        const auto row_of = m_segments ? std::vector<size_t>(regions.size(), 0) : rows_by_region(regions);
        const size_t count = m_segments ? 1 : rows_of(regions);
        const float down = (m_box.max.y - point.y) / std::max(m_box.height(), 1.0e-6F);
        const size_t row = std::min(static_cast<size_t>(down * static_cast<float>(count)), count - 1);
        const double along = (point.x - m_box.min.x) / std::max(m_box.width(), 1.0e-6F);
        const uint64_t frame = shown.first + static_cast<uint64_t>(along * static_cast<double>(shown.second - shown.first));

        std::optional<size_t> found;
        for (size_t i = 0; i < regions.size(); ++i) {
            const auto& region = regions[i];
            if (placed(region) && row_of[i] == row && frame >= region.start_coordinates[0] && frame <= region.end_coordinates[0]) {
                found = i;
            }
        }
        return found;
    });
}

void RegionView::clear()
{
    m_surface.destroy(m_elements);
    m_names.clear();
}

} // namespace MayaFlux::Yantra::Common
