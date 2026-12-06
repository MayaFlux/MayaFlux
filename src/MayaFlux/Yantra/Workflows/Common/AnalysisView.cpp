#include "AnalysisView.hpp"

#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Text/Icons.hpp"

namespace MayaFlux::Yantra::Common {

namespace Forma = Portal::Forma;

AnalysisView::AnalysisView(Forma::Surface surface, std::vector<std::pair<std::string, std::string>> offered,
    std::function<std::shared_ptr<AudioSource>()> source, Events events)
    : m_surface(std::move(surface))
    , m_offered(std::move(offered))
    , m_source(std::move(source))
    , m_events(std::move(events))
{
}

std::string AnalysisView::signature() const
{
    const auto source = m_source();
    std::string out = std::format("{}", static_cast<const void*>(source.get()));
    if (source) {
        for (const auto& curves : source->curves) {
            out += "|" + curves->name;
        }
    }
    return out;
}

void AnalysisView::build(const Kinesis::AABB2D& box)
{
    m_box = box;
    m_built = true;
    layout();
}

void AnalysisView::clear()
{
    for (const uint32_t id : m_elements) {
        Forma::destroy(m_surface, id);
    }
    m_elements.clear();
    m_methods.clear();
    m_analyzers.clear();
    m_close.reset();
    m_laid.clear();
    m_built = false;
}

void AnalysisView::follow()
{
    if (m_built && signature() != m_laid) {
        layout();
    }
}

void AnalysisView::layout()
{
    for (const uint32_t id : m_elements) {
        Forma::destroy(m_surface, id);
    }
    m_elements.clear();
    m_methods.clear();
    m_analyzers.clear();
    m_close.reset();

    const auto source = m_source();
    const auto metrics = AudioPlayer::Metrics::of(m_surface);
    AudioPlayer::dress(m_surface, m_elements,
        { .min = { m_box.min.x - metrics.pad.x, m_box.min.y - metrics.pad.y }, .max = { m_box.max.x + metrics.pad.x, m_box.max.y + metrics.pad.y } },
        palette().ground, 6.0F);
    const auto& look = palette();
    const float step = metrics.row + metrics.gap.y;

    const std::string cross = Portal::Text::icon_or(Portal::Text::Icon::Close, "x");
    const float square = metrics.width_of(cross);
    AudioPlayer::label(m_surface, metrics, m_elements,
        { .min = { m_box.min.x, m_box.max.y - metrics.row }, .max = { m_box.max.x - square - metrics.gap.x, m_box.max.y } }, "analysis", look.heading);
    m_close = Kinesis::AABB2D { .min = { m_box.max.x - square, m_box.max.y - metrics.row }, .max = m_box.max };
    AudioPlayer::button(m_surface, metrics, m_elements, *m_close, cross, [weak = weak_from_this()] {
        if (const auto self = weak.lock(); self && self->m_events.close) {
            self->m_events.close();
        }
    });
    const float heading = step;

    size_t lines = m_offered.size();
    for (size_t i = 0; i < m_offered.size(); ++i) {
        lines += i == 0 || m_offered[i].first != m_offered[i - 1].first ? 1 : 0;
    }
    const size_t fit = std::max<size_t>(static_cast<size_t>((m_box.max.y - m_box.min.y - heading) / step), 1);
    const size_t room = std::max<size_t>(fit, 2) - 1;
    const size_t columns = std::max<size_t>((lines + room - 1) / room, 1);
    const float wide = (m_box.max.x - m_box.min.x - metrics.gap.x * static_cast<float>(columns - 1)) / static_cast<float>(columns);

    size_t column = 0;
    size_t used = 0;
    const auto next = [&](bool header) {
        if (used >= fit || (header && used + 2 > fit)) {
            ++column;
            used = 0;
        }
        const float left = m_box.min.x + static_cast<float>(column) * (wide + metrics.gap.x);
        const float top = m_box.max.y - heading - static_cast<float>(used) * step;
        ++used;
        return Kinesis::AABB2D { .min = { left, top - metrics.row }, .max = { left + wide, top } };
    };

    for (size_t i = 0; i < m_offered.size(); ++i) {
        if (i == 0 || m_offered[i].first != m_offered[i - 1].first) {
            const auto box = next(true);
            AudioPlayer::label(m_surface, metrics, m_elements, box, m_offered[i].first, look.heading);
            m_analyzers.emplace_back(m_offered[i].first, box);
        }
        const auto box = next(false);
        const std::string name = std::format("{} {}", m_offered[i].first, m_offered[i].second);
        const bool drawn = source && std::ranges::any_of(source->curves, [&](const auto& curves) { return curves->name == name; });
        AudioPlayer::button(m_surface, metrics, m_elements, box, m_offered[i].second,
            [weak = weak_from_this(), i] {
                if (const auto self = weak.lock(); self && self->m_events.toggle) {
                    self->m_events.toggle(i);
                }
            },
            drawn ? look.chosen_edge : look.control);
        m_methods.emplace_back(i, box);
    }
    m_laid = signature();
}

std::optional<Kinesis::AABB2D> AnalysisView::area(size_t method) const
{
    for (const auto& [index, box] : m_methods) {
        if (index == method) {
            return box;
        }
    }
    return std::nullopt;
}

std::optional<Kinesis::AABB2D> AnalysisView::area(std::string_view analyzer) const
{
    for (const auto& [name, box] : m_analyzers) {
        if (name == analyzer) {
            return box;
        }
    }
    return std::nullopt;
}

} // namespace MayaFlux::Yantra::Common
