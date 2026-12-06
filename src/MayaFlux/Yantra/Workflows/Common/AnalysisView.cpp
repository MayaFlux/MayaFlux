#include "AnalysisView.hpp"

#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Text/Icons.hpp"

namespace MayaFlux::Yantra::Common {

namespace Forma = Portal::Forma;

AnalysisView::AnalysisView(Forma::Surface surface, std::vector<std::pair<std::string, std::string>> offered,
    std::function<std::shared_ptr<AudioSource>()> source, Events events,
    std::string heading, std::function<bool(size_t)> lit)
    : m_surface(std::move(surface))
    , m_offered(std::move(offered))
    , m_source(std::move(source))
    , m_events(std::move(events))
    , m_heading(std::move(heading))
    , m_lit(std::move(lit))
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
    if (m_lit) {
        out += "|";
        for (size_t i = 0; i < m_offered.size(); ++i) {
            out += m_lit(i) ? '1' : '0';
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
    m_add.reset();
    m_clear.reset();
    m_laid.clear();
    m_built = false;
}

void AnalysisView::follow()
{
    if (m_built && (m_dirty || signature() != m_laid)) {
        layout();
    }
}

bool AnalysisView::opened(std::string_view analyzer) const
{
    return std::ranges::find(m_open, analyzer) != m_open.end();
}

void AnalysisView::layout()
{
    m_dirty = false;
    for (const uint32_t id : m_elements) {
        Forma::destroy(m_surface, id);
    }
    m_elements.clear();
    m_methods.clear();
    m_analyzers.clear();
    m_close.reset();
    m_add.reset();
    m_clear.reset();

    const auto source = m_source();
    const auto metrics = AudioPlayer::Metrics::of(m_surface);
    AudioPlayer::dress(m_surface, m_elements,
        { .min = { m_box.min.x - metrics.pad.x, m_box.min.y - metrics.pad.y }, .max = { m_box.max.x + metrics.pad.x, m_box.max.y + metrics.pad.y } },
        palette().ground, 6.0F);
    const auto& look = palette();
    const float step = metrics.row + metrics.gap.y;

    const std::string cross = Portal::Text::icon_or(Portal::Text::Icon::Close, "x");
    const float square = metrics.width_of(cross);
    float names_end = m_box.max.x - square - metrics.gap.x;
    if (m_events.add) {
        const float wide = metrics.width_of("add");
        m_add = Kinesis::AABB2D { .min = { names_end - wide, m_box.max.y - metrics.row }, .max = { names_end, m_box.max.y } };
        AudioPlayer::button(m_surface, metrics, m_elements, *m_add, "add", [weak = weak_from_this()] {
            if (const auto self = weak.lock(); self && self->m_events.add) {
                self->m_events.add();
            }
        });
        names_end = m_add->min.x - metrics.gap.x;
    }
    if (m_events.clear) {
        const float wide = metrics.width_of("clear");
        m_clear = Kinesis::AABB2D { .min = { names_end - wide, m_box.max.y - metrics.row }, .max = { names_end, m_box.max.y } };
        AudioPlayer::button(m_surface, metrics, m_elements, *m_clear, "clear", [weak = weak_from_this()] {
            if (const auto self = weak.lock(); self && self->m_events.clear) {
                self->m_events.clear();
            }
        });
        names_end = m_clear->min.x - metrics.gap.x;
    }
    AudioPlayer::label(m_surface, metrics, m_elements,
        { .min = { m_box.min.x, m_box.max.y - metrics.row }, .max = { names_end, m_box.max.y } }, m_heading, look.heading);
    m_close = Kinesis::AABB2D { .min = { m_box.max.x - square, m_box.max.y - metrics.row }, .max = m_box.max };
    AudioPlayer::button(m_surface, metrics, m_elements, *m_close, cross, [weak = weak_from_this()] {
        if (const auto self = weak.lock(); self && self->m_events.close) {
            self->m_events.close();
        }
    });
    const float heading = step;

    const auto drawn_at = [&](size_t index) {
        return m_lit
            ? m_lit(index)
            : source && std::ranges::any_of(source->curves, [&](const auto& curves) {
                  return curves->name == std::format("{} {}", m_offered[index].first, m_offered[index].second);
              });
    };

    size_t lines = 0;
    for (size_t i = 0; i < m_offered.size(); ++i) {
        const bool first_of = i == 0 || m_offered[i].first != m_offered[i - 1].first;
        lines += first_of ? 1 : 0;
        lines += opened(m_offered[i].first) ? 1 : 0;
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
        const std::string& analyzer = m_offered[i].first;
        const bool open = opened(analyzer);
        if (i == 0 || analyzer != m_offered[i - 1].first) {
            bool any = false;
            for (size_t j = i; j < m_offered.size() && m_offered[j].first == analyzer; ++j) {
                any = any || drawn_at(j);
            }
            const auto box = next(true);
            const std::string caption = analyzer + " "
                + Portal::Text::icon_or(open ? Portal::Text::Icon::ChevronUp : Portal::Text::Icon::ChevronDown, open ? "^" : "v");
            AudioPlayer::button(m_surface, metrics, m_elements, box, caption,
                [weak = weak_from_this(), analyzer] {
                    if (const auto self = weak.lock()) {
                        const auto found = std::ranges::find(self->m_open, analyzer);
                        if (found == self->m_open.end()) {
                            self->m_open.push_back(analyzer);
                        } else {
                            self->m_open.erase(found);
                        }
                        self->m_dirty = true;
                    }
                },
                open ? glm::mix(look.control, look.branch, 0.3F) : (any ? look.chosen_edge : look.edge));
            m_analyzers.emplace_back(analyzer, box);
        }
        if (!open) {
            continue;
        }
        const auto box = next(false);
        AudioPlayer::button(m_surface, metrics, m_elements, box, m_offered[i].second,
            [weak = weak_from_this(), i] {
                if (const auto self = weak.lock(); self && self->m_events.toggle) {
                    self->m_events.toggle(i);
                }
            },
            drawn_at(i) ? look.chosen_edge : look.control);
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
