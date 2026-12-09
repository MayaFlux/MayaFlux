#include "GrainStage.hpp"

#include "MayaFlux/Kinesis/Discrete/IntervalScan.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Primitives/FormFactory.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Geometry.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/AudioSourceUtils.hpp"

namespace MayaFlux::Yantra::Granular {

namespace Forma = Portal::Forma;
namespace View = Common::View;
using Common::Stretch;
using Topology = Portal::Graphics::PrimitiveTopology;

namespace {

    constexpr size_t k_ticks = 5;
    constexpr float k_strip_pixels = 30.0F;
    constexpr size_t k_wave_columns = 2048;
    constexpr double k_least_shown = 64.0;
    constexpr size_t k_curved_ribbons = 2500;

    Stretch whole_or(const Stretch& view, uint64_t total)
    {
        return view.second <= view.first || view.second > total ? Stretch { 0, total } : view;
    }

    void zoom_about(Stretch& shown, uint64_t total, double pivot, double steps)
    {
        const auto width = static_cast<double>(shown.second - shown.first);
        const double wider = std::clamp(width * std::pow(0.85, steps), std::min(k_least_shown, static_cast<double>(total)), static_cast<double>(total));
        const double first = std::clamp(static_cast<double>(shown.first) + width * pivot - wider * pivot, 0.0, static_cast<double>(total) - wider);
        shown = { static_cast<uint64_t>(first), static_cast<uint64_t>(first + wider) };
    }

    void pan_by(Stretch& shown, uint64_t total, double fraction)
    {
        const auto width = static_cast<double>(shown.second - shown.first);
        const double first = std::clamp(static_cast<double>(shown.first) + fraction * width, 0.0, static_cast<double>(total) - width);
        shown = { static_cast<uint64_t>(first), static_cast<uint64_t>(first + width) };
    }

    float smooth(float t) { return t * t * (3.0F - 2.0F * t); }

    glm::vec3 toward_white(glm::vec3 color, float share) { return glm::mix(color, glm::vec3(1.0F), share); }

    Forma::Mapped<std::vector<float>> shape(Forma::Surface& surface, std::vector<uint32_t>& owned,
        Forma::GeometryFn<std::vector<float>> geometry, Topology topology)
    {
        auto made = Forma::create_element<std::vector<float>>(surface, std::move(geometry), std::vector<float> {}, topology);
        surface.layer().set_interactive(made.element.id, false);
        owned.push_back(made.element.id);
        return made;
    }

    void put(Forma::Surface& surface, Forma::Mapped<std::vector<float>>& into, std::vector<float> state)
    {
        into.state->write(std::move(state));
        into.sync(&surface.layer());
    }

    void add_box(std::vector<float>& boxes, float left, float right, float low, float high, glm::vec3 color)
    {
        boxes.insert(boxes.end(), { left, right, low, high, color.r, color.g, color.b });
    }

}

glm::vec3 grain_ramp(float unit)
{
    constexpr std::array<glm::vec3, 5> stops { { { 0.10F, 0.12F, 0.50F }, { 0.33F, 0.22F, 0.85F }, { 0.72F, 0.30F, 0.85F }, { 0.96F, 0.50F, 0.72F }, { 1.0F, 0.88F, 0.92F } } };
    const float at = std::clamp(unit, 0.0F, 1.0F) * static_cast<float>(stops.size() - 1);
    const auto below = std::min(static_cast<size_t>(at), stops.size() - 1);
    const auto above = std::min(below + 1, stops.size() - 1);
    return glm::mix(stops[below], stops[above], at - static_cast<float>(below));
}

GrainStage::GrainStage(Forma::Surface surface, std::shared_ptr<Common::AudioSource> source, Voices voices, Scatter scatter,
    Cut cut, Place place)
    : m_surface(std::move(surface))
    , m_source(std::move(source))
    , m_voices(std::move(voices))
    , m_scatter(std::move(scatter))
    , m_cut(std::move(cut))
    , m_place(std::move(place))
{
}

std::optional<Kinesis::AABB2D> GrainStage::area(Part part) const
{
    if (!m_built) {
        return std::nullopt;
    }
    switch (part) {
    case Part::Waveform:
        return m_waveform_box;
    case Part::Cuts:
        return m_cuts_box;
    case Part::Ribbons:
        return m_ribbons_box;
    case Part::Laid:
        return m_laid_box;
    case Part::Outputs:
        return m_outputs_box;
    }
    return std::nullopt;
}

Stretch GrainStage::shown_of_source() const
{
    const uint64_t total = std::max<uint64_t>(m_source->length, 1);
    return m_source_zoomed ? whole_or(m_source_view, total) : Stretch { 0, total };
}

Stretch GrainStage::shown_of_laid() const
{
    const uint64_t total = std::max<uint64_t>(m_laid_frames, 1);
    return m_laid_zoomed ? whole_or(m_laid_view, total) : Stretch { 0, total };
}

void GrainStage::build(const Kinesis::AABB2D& box)
{
    clear();
    m_metrics = View::Metrics::of(m_surface);
    m_box = box;
    const float row = m_metrics.row;
    const float strip = k_strip_pixels * m_metrics.pixel.y;
    const float overview = 0.55F * row;
    const float spare = std::max(box.height() - 2.0F * row - 2.0F * strip - 2.0F * overview, 0.0F);
    const float wave_tall = spare * 0.32F;
    const float ribbon_tall = spare * 0.18F;
    const float outputs_tall = spare * 0.50F;
    const float left = box.min.x;
    const float right = box.max.x;

    m_source_overview_box = { .min = { left, box.max.y - overview }, .max = { right, box.max.y } };
    float y = box.max.y - overview - row;
    const Kinesis::AABB2D source_ruler { .min = { left, y }, .max = { right, box.max.y - overview } };
    m_waveform_box = { .min = { left, y - wave_tall }, .max = { right, y } };
    y -= wave_tall;
    m_cuts_box = { .min = { left, y - strip }, .max = { right, y } };
    y -= strip;
    m_ribbons_box = { .min = { left, y - ribbon_tall }, .max = { right, y } };
    y -= ribbon_tall;
    m_laid_box = { .min = { left, y - strip }, .max = { right, y } };
    y -= strip;
    m_outputs_box = { .min = { left, y - outputs_tall }, .max = { right, y } };
    y -= outputs_tall;
    const Kinesis::AABB2D laid_ruler { .min = { left, y - row }, .max = { right, y } };
    m_laid_overview_box = { .min = { left, y - row - overview }, .max = { right, y - row } };

    m_wave = shape(m_surface, m_elements, Forma::Geometry::tinted_lines(1.0F), Topology::LINE_LIST);

    m_ribbons = shape(m_surface, m_elements,
        [area = m_ribbons_box](const std::vector<float>& value, std::vector<uint8_t>& out, Forma::Element& element) {
            std::vector<Kakshya::LineVertex> lines;
            element.bounds_hint = area;
            lines.reserve(value.size() / 9 * 2);
            for (size_t i = 0; i + 9 <= value.size(); i += 9) {
                const glm::vec4 color(value[i + 4], value[i + 5], value[i + 6], value[i + 7]);
                lines.push_back(Kakshya::LineVertex { .position = glm::vec3(value[i], value[i + 1], 0.0F), .color = color, .thickness = value[i + 8] });
                lines.push_back(Kakshya::LineVertex { .position = glm::vec3(value[i + 2], value[i + 3], 0.0F), .color = color, .thickness = value[i + 8] });
            }
            Forma::Geometry::write_verts(out, lines);
        },
        Topology::LINE_LIST);

    m_boxes = shape(m_surface, m_elements, Forma::Geometry::tinted_boxes(m_metrics.pixel, 0.0F), Topology::TRIANGLE_LIST);
    m_card = shape(m_surface, m_elements, Forma::Geometry::tinted_lines(1.0F), Topology::LINE_LIST);

    const auto ruler = [this](const Kinesis::AABB2D& at, std::vector<View::Label>& into) {
        const float cell = at.width() / static_cast<float>(k_ticks);
        for (size_t i = 0; i < k_ticks; ++i) {
            const Kinesis::AABB2D place { .min = { at.min.x + cell * static_cast<float>(i), at.min.y }, .max = { at.min.x + cell * static_cast<float>(i + 1), at.max.y } };
            into.push_back(View::label(m_surface, m_metrics, m_elements, place, " ", Common::palette().faded));
        }
    };
    ruler(source_ruler, m_source_ruler);
    ruler(laid_ruler, m_laid_ruler);

    listen_overview(m_source_overview_box, true);
    listen_overview(m_laid_overview_box, false);
    listen({ .min = { left, m_cuts_box.min.y }, .max = { right, m_waveform_box.max.y } }, true);
    listen({ .min = { left, m_outputs_box.min.y }, .max = { right, m_laid_box.max.y } }, false);

    m_built = true;
    m_wave_for = {};
    m_columns_for = {};
    draw();
}

void GrainStage::clear()
{
    m_surface.destroy(m_elements);
    m_source_ruler.clear();
    m_laid_ruler.clear();
    m_hover_laid.reset();
    m_hover_cut.reset();
    m_held.reset();
    m_band.reset();
    m_card_box.reset();
    m_built = false;
}

void GrainStage::centre_on(bool source_side, float x)
{
    const auto& track = source_side ? m_source_overview_box : m_laid_overview_box;
    const uint64_t total = std::max<uint64_t>(source_side ? m_source->length : m_laid_frames, 1);
    const Stretch shown = source_side ? shown_of_source() : shown_of_laid();
    const auto width = static_cast<double>(shown.second - shown.first);
    const double at = std::clamp(static_cast<double>((x - track.min.x) / std::max(track.width(), 1.0e-6F)), 0.0, 1.0);
    const double first = std::clamp(at * static_cast<double>(total) - width * 0.5, 0.0, static_cast<double>(total) - width);
    const Stretch moved { static_cast<uint64_t>(first), static_cast<uint64_t>(first + width) };
    if (source_side) {
        m_source_view = moved;
        m_source_zoomed = true;
    } else {
        m_laid_view = moved;
        m_laid_zoomed = true;
    }
    draw();
}

void GrainStage::listen_overview(const Kinesis::AABB2D& box, bool source_side)
{
    const uint32_t id = m_surface.add(Forma::Element {}.with_name(source_side ? "grain_source_overview" : "grain_laid_overview").with_bounds(box)).id();
    m_elements.push_back(id);
    auto& ctx = m_surface.ctx();
    ctx.on_press(id, IO::MouseButtons::Left, [this, source_side](uint32_t, glm::vec2 at) { centre_on(source_side, at.x); });
    ctx.on_drag(id, IO::MouseButtons::Left, [this, source_side](uint32_t, glm::vec2 at) { centre_on(source_side, at.x); });
    ctx.on_scroll(id, [this, box, source_side](uint32_t, glm::vec2 at, double, double dy) {
        const double pivot = std::clamp(static_cast<double>((at.x - box.min.x) / std::max(box.width(), 1.0e-6F)), 0.0, 1.0);
        const uint64_t total = std::max<uint64_t>(source_side ? m_source->length : m_laid_frames, 1);
        Stretch shown = source_side ? shown_of_source() : shown_of_laid();
        const auto width = static_cast<double>(shown.second - shown.first);
        const double within = std::clamp((pivot * static_cast<double>(total) - static_cast<double>(shown.first)) / std::max(width, 1.0), 0.0, 1.0);
        zoom_about(shown, total, within, dy);
        if (source_side) {
            m_source_view = shown;
            m_source_zoomed = true;
        } else {
            m_laid_view = shown;
            m_laid_zoomed = true;
        }
        draw();
    });
}

void GrainStage::listen(const Kinesis::AABB2D& box, bool source_side)
{
    const uint32_t id = m_surface.add(Forma::Element {}.with_name(source_side ? "grain_source" : "grain_laid").with_bounds(box)).id();
    m_elements.push_back(id);
    auto& ctx = m_surface.ctx();

    ctx.on_scroll(id, [this, box, source_side](uint32_t, glm::vec2 at, double, double dy) {
        const double pivot = std::clamp(static_cast<double>((at.x - box.min.x) / std::max(box.width(), 1.0e-6F)), 0.0, 1.0);
        if (source_side) {
            m_source_view = shown_of_source();
            zoom_about(m_source_view, std::max<uint64_t>(m_source->length, 1), pivot, dy);
            m_source_zoomed = true;
        } else {
            m_laid_view = shown_of_laid();
            zoom_about(m_laid_view, std::max<uint64_t>(m_laid_frames, 1), pivot, dy);
            m_laid_zoomed = true;
        }
        draw();
    });
    ctx.on_drag_begin(id, IO::MouseButtons::Middle, [this](uint32_t, glm::vec2 at) { m_held = at.x; });
    ctx.on_drag(id, IO::MouseButtons::Middle, [this, box, source_side](uint32_t, glm::vec2 at) {
        if (!m_held) {
            return;
        }
        const double moved = static_cast<double>((*m_held - at.x) / std::max(box.width(), 1.0e-6F));
        m_held = at.x;
        if (source_side) {
            m_source_view = shown_of_source();
            pan_by(m_source_view, std::max<uint64_t>(m_source->length, 1), moved);
            m_source_zoomed = true;
        } else {
            m_laid_view = shown_of_laid();
            pan_by(m_laid_view, std::max<uint64_t>(m_laid_frames, 1), moved);
            m_laid_zoomed = true;
        }
        draw();
    });
    ctx.on_drag_end(id, IO::MouseButtons::Middle, [this](uint32_t, glm::vec2) { m_held.reset(); });

    ctx.on_move(id, [this, source_side](uint32_t, glm::vec2 at) {
        const std::optional<size_t> before_laid = m_hover_laid;
        const std::optional<size_t> before_cut = m_hover_cut;
        m_hover_laid.reset();
        m_hover_cut.reset();
        if (source_side) {
            if (at.y >= m_cuts_box.min.y && at.y <= m_cuts_box.max.y && !m_last_cut.empty()) {
                const Stretch view = shown_of_source();
                const double across = static_cast<double>((at.x - m_cuts_box.min.x) / std::max(m_cuts_box.width(), 1.0e-6F));
                const auto frame = static_cast<uint64_t>(static_cast<double>(view.first) + across * static_cast<double>(view.second - view.first));
                const float tall = m_cuts_box.height() / static_cast<float>(m_cut_row_count);
                const auto row = static_cast<size_t>(std::max(0.0F, (m_cuts_box.max.y - at.y) / tall));
                for (size_t k = m_last_cut.size(); k-- > 0;) {
                    if (m_cut_rows[k] == row && frame >= m_last_cut[k].first && frame < m_last_cut[k].second) {
                        m_hover_cut = k;
                        break;
                    }
                }
            }
        } else if (!m_last_laid.empty()) {
            const Stretch view = shown_of_laid();
            const double across = static_cast<double>((at.x - m_laid_box.min.x) / std::max(m_laid_box.width(), 1.0e-6F));
            const auto frame = static_cast<uint64_t>(static_cast<double>(view.first) + across * static_cast<double>(view.second - view.first));
            if (at.y >= m_laid_box.min.y && at.y <= m_laid_box.max.y) {
                const float tall = m_laid_box.height() / static_cast<float>(m_laid_row_count);
                const auto row = static_cast<size_t>(std::max(0.0F, (m_laid_box.max.y - at.y) / tall));
                for (size_t i = m_last_laid.size(); i-- > 0;) {
                    const Stretch& span = std::get<0>(m_last_laid[i]);
                    if (m_laid_rows[i] == row && frame >= span.first && frame < span.second) {
                        m_hover_laid = i;
                        break;
                    }
                }
            } else if (!m_loudest.empty() && !m_loudest.front().empty()) {
                const size_t outputs = m_loudest.size();
                const size_t columns = m_loudest.front().size();
                const auto o = std::min(outputs - 1, static_cast<size_t>(std::max(0.0F, (m_outputs_box.max.y - at.y) / m_outputs_box.height()) * static_cast<float>(outputs)));
                const auto c = std::min(columns - 1, static_cast<size_t>(std::max(0.0F, (at.x - m_outputs_box.min.x) / m_outputs_box.width()) * static_cast<float>(columns)));
                if (const size_t index = m_loudest[o][c].second; index != SIZE_MAX) {
                    m_hover_laid = index;
                }
            }
        }
        if (m_hover_laid != before_laid || m_hover_cut != before_cut) {
            draw();
        }
    });
    ctx.on_leave(id, [this](uint32_t) {
        if (m_hover_laid || m_hover_cut) {
            m_hover_laid.reset();
            m_hover_cut.reset();
            draw();
        }
    });
    ctx.on_press(id, IO::MouseButtons::Left, [this, source_side](uint32_t, glm::vec2 at) {
        const bool more = has_flag(m_surface.ctx().modifiers(), IO::Modifiers::Shift);
        if (source_side) {
            if (at.y >= m_waveform_box.min.y) {
                if (sought) {
                    sought(frame_in(m_waveform_box, shown_of_source(), at.x));
                }
            } else if (m_hover_cut) {
                pick(*m_hover_cut, more);
            } else if (!more) {
                pick(std::nullopt, false);
            }
        } else if (m_hover_laid && *m_hover_laid < m_last_laid.size()) {
            const size_t number = std::get<5>(m_last_laid[*m_hover_laid]);
            pick(number, more);
            if (!more && taken) {
                taken(number);
            }
        } else if (!more) {
            pick(std::nullopt, false);
        }
    });
    ctx.on_drag_begin(id, IO::MouseButtons::Left, [this, source_side](uint32_t, glm::vec2 at) {
        const auto& strip = source_side ? m_cuts_box : m_laid_box;
        if (at.y >= strip.min.y && at.y <= strip.max.y) {
            m_band = std::pair { at.x, at.x };
            m_band_source = source_side;
        }
    });
    ctx.on_drag(id, IO::MouseButtons::Left, [this](uint32_t, glm::vec2 at) {
        if (m_band) {
            m_band->second = at.x;
            draw();
        }
    });
    ctx.on_drag_end(id, IO::MouseButtons::Left, [this, source_side](uint32_t, glm::vec2) {
        if (!m_band) {
            return;
        }
        const auto [from, to] = *m_band;
        m_band.reset();
        if (std::abs(to - from) <= 4.0F * m_metrics.pixel.x) {
            draw();
            return;
        }
        const auto& strip = source_side ? m_cuts_box : m_laid_box;
        const Stretch view = source_side ? shown_of_source() : shown_of_laid();
        const uint64_t first = frame_in(strip, view, std::min(from, to));
        const uint64_t last = frame_in(strip, view, std::max(from, to));
        std::vector<size_t> numbers;
        if (source_side) {
            for (size_t k = 0; k < m_last_cut.size(); ++k) {
                if (m_last_cut[k].second > first && m_last_cut[k].first <= last) {
                    numbers.push_back(k);
                }
            }
        } else {
            for (const auto& grain : m_last_laid) {
                const Stretch& span = std::get<0>(grain);
                if (span.second > first && span.first <= last) {
                    numbers.push_back(std::get<5>(grain));
                }
            }
        }
        if (has_flag(m_surface.ctx().modifiers(), IO::Modifiers::Shift)) {
            numbers.insert(numbers.end(), m_selection.begin(), m_selection.end());
        }
        const std::optional<size_t> focus = numbers.empty() ? std::nullopt : std::optional<size_t>(numbers.front());
        assign(std::move(numbers), focus);
    });
}

uint64_t GrainStage::frame_in(const Kinesis::AABB2D& box, const Stretch& view, float x) const
{
    const double across = std::clamp(static_cast<double>((x - box.min.x) / std::max(box.width(), 1.0e-6F)), 0.0, 1.0);
    return static_cast<uint64_t>(static_cast<double>(view.first) + across * static_cast<double>(view.second - view.first));
}

void GrainStage::assign(std::vector<size_t> numbers, std::optional<size_t> focus)
{
    std::ranges::sort(numbers);
    numbers.erase(std::ranges::unique(numbers).begin(), numbers.end());
    const bool changed = numbers != m_selection;
    m_selection = std::move(numbers);
    m_focus = m_selection.empty() ? std::nullopt : focus;
    draw();
    if (changed && selected) {
        selected();
    }
}

void GrainStage::pick(std::optional<size_t> number, bool more)
{
    std::vector<size_t> next = more ? m_selection : std::vector<size_t> {};
    if (number) {
        const auto found = std::ranges::find(next, *number);
        if (found != next.end()) {
            next.erase(found);
        } else {
            next.push_back(*number);
        }
    }
    assign(std::move(next), number);
}

void GrainStage::select(const std::vector<size_t>& numbers)
{
    assign(numbers, numbers.empty() ? std::nullopt : std::optional<size_t>(numbers.back()));
}

void GrainStage::key(bool shown)
{
    m_keyed = shown;
    draw();
}

void GrainStage::relabel_rulers()
{
    const auto spread = [this](std::vector<View::Label>& labels, const Kinesis::AABB2D& box, const Stretch& view) {
        const float cell = box.width() / static_cast<float>(k_ticks);
        const double rate = std::max(m_source->rate, 1.0);
        for (size_t i = 0; i < labels.size(); ++i) {
            const auto at = static_cast<double>(view.first) + static_cast<double>(view.second - view.first) * static_cast<double>(i) / static_cast<double>(k_ticks);
            const Kinesis::AABB2D place { .min = { box.min.x + cell * static_cast<float>(i), box.min.y }, .max = { box.min.x + cell * static_cast<float>(i + 1), box.max.y } };
            View::relabel(m_surface, m_metrics, labels[i], place, std::format("{:.2f} s", at / rate));
        }
    };
    const float row = m_metrics.row;
    const float source_top = m_source_overview_box.min.y;
    const float laid_low = m_laid_overview_box.max.y;
    spread(m_source_ruler, { .min = { m_box.min.x, source_top - row }, .max = { m_box.max.x, source_top } }, shown_of_source());
    spread(m_laid_ruler, { .min = { m_box.min.x, laid_low }, .max = { m_box.max.x, laid_low + row } }, shown_of_laid());
}

void GrainStage::draw_waveform()
{
    const auto& source = *m_source;
    const Stretch view = shown_of_source();
    const size_t columns = std::clamp(static_cast<size_t>(std::max(m_waveform_box.width() / m_metrics.pixel.x, 1.0F)), size_t { 1 }, k_wave_columns);
    const std::tuple<Stretch, size_t, uint64_t, const void*> key { view, columns, source.length, source.stream.get() };
    if (key == m_wave_for) {
        return;
    }
    m_wave_for = key;
    m_wave_state.clear();
    if (!source.stream) {
        put(m_surface, m_wave, {});
        return;
    }
    const auto& lane = m_waveform_box;
    const float peak = std::max(source.peak, 1.0e-6F);
    const auto at_level = [&lane](float level) { return lane.min.y + lane.height() * std::clamp(0.5F + 0.5F * level, 0.0F, 1.0F); };
    std::vector<float> peaks;
    std::vector<float> body;
    peaks.reserve(columns * 7);
    body.reserve(columns * 7);
    std::vector<double> samples;
    const auto width = static_cast<double>(view.second - view.first);
    for (size_t column = 0; column < columns; ++column) {
        const auto from = static_cast<uint64_t>(static_cast<double>(view.first) + width * static_cast<double>(column) / static_cast<double>(columns));
        const auto to = std::max(static_cast<uint64_t>(static_cast<double>(view.first) + width * static_cast<double>(column + 1) / static_cast<double>(columns)), from + 1);
        samples.assign(to - from, 0.0);
        source.stream->get_channel_frames(std::span<double>(samples), 0, from);
        double low = samples.front();
        double high = samples.front();
        double squares = 0.0;
        for (const double sample : samples) {
            low = std::min(low, sample);
            high = std::max(high, sample);
            squares += sample * sample;
        }
        const auto rms = static_cast<float>(std::sqrt(squares / static_cast<double>(samples.size())));
        const float x = lane.min.x + lane.width() * (static_cast<float>(column) + 0.5F) / static_cast<float>(columns);
        const float bottom = at_level(std::clamp(static_cast<float>(low) / peak, -1.0F, 1.0F));
        const float top = at_level(std::clamp(static_cast<float>(high) / peak, -1.0F, 1.0F));
        const float inner = std::min(rms / peak, 1.0F);
        const glm::vec3 tint = Common::tint_of(source, from, to);
        const glm::vec3 faint = tint * 0.5F;
        peaks.insert(peaks.end(), { x, bottom, x, std::max(top, bottom + m_metrics.pixel.y), faint.r, faint.g, faint.b });
        body.insert(body.end(), { x, at_level(-inner), x, at_level(inner), tint.r, tint.g, tint.b });
    }
    peaks.insert(peaks.end(), body.begin(), body.end());
    put(m_surface, m_wave, std::move(peaks));
}

void GrainStage::draw()
{
    if (!m_built) {
        return;
    }
    using Laid = std::tuple<std::vector<Placed>, uint64_t, std::optional<uint64_t>, std::shared_ptr<const std::vector<std::vector<double>>>>;
    auto [laid, frames, loop_at, sound] = m_scatter ? m_scatter() : Laid {};
    auto [cuts, cut_colours] = m_cut ? m_cut() : std::pair<std::vector<Stretch>, std::vector<glm::vec3>> {};
    m_laid_frames = std::max<uint64_t>(frames, 1);
    const uint64_t length = std::max<uint64_t>(m_source->length, 1);
    const Stretch source_view = shown_of_source();
    const Stretch laid_view = shown_of_laid();
    const auto source_width = static_cast<double>(source_view.second - source_view.first);
    const auto laid_width = static_cast<double>(laid_view.second - laid_view.first);

    const auto source_x = [&](uint64_t frame) {
        const auto clamped = std::clamp(frame, source_view.first, source_view.second);
        return m_waveform_box.min.x + m_waveform_box.width() * static_cast<float>(static_cast<double>(clamped - source_view.first) / source_width);
    };
    const auto laid_x = [&](uint64_t frame) {
        const auto clamped = std::clamp(frame, laid_view.first, laid_view.second);
        return m_laid_box.min.x + m_laid_box.width() * static_cast<float>(static_cast<double>(clamped - laid_view.first) / laid_width);
    };
    const auto in_source = [&](const Stretch& span) { return span.second > source_view.first && span.first < source_view.second; };
    const auto in_laid = [&](const Stretch& span) { return span.second > laid_view.first && span.first < laid_view.second; };

    draw_waveform();
    relabel_rulers();

    if (m_hover_laid && *m_hover_laid >= laid.size()) {
        m_hover_laid.reset();
    }
    if (m_hover_cut && *m_hover_cut >= cuts.size()) {
        m_hover_cut.reset();
    }
    std::erase_if(m_selection, [&cuts](size_t number) { return number >= cuts.size(); });
    if (m_focus && !std::ranges::binary_search(m_selection, *m_focus)) {
        m_focus = m_selection.empty() ? std::nullopt : std::optional<size_t>(m_selection.back());
    }

    std::vector<std::pair<uint64_t, uint64_t>> cut_spans;
    cut_spans.reserve(cuts.size());
    for (const auto& cut : cuts) {
        cut_spans.emplace_back(cut.first, std::max(cut.second, cut.first + 1) - 1);
    }
    m_cut_rows = Kinesis::Discrete::stack_intervals(cut_spans);
    m_cut_row_count = m_cut_rows.empty() ? 1 : *std::ranges::max_element(m_cut_rows) + 1;
    std::vector<std::pair<uint64_t, uint64_t>> laid_spans;
    laid_spans.reserve(laid.size());
    for (const auto& grain : laid) {
        const Stretch& span = std::get<0>(grain);
        laid_spans.emplace_back(span.first, std::max(span.second, span.first + 1) - 1);
    }
    m_laid_rows = Kinesis::Discrete::stack_intervals(laid_spans);
    m_laid_row_count = m_laid_rows.empty() ? 1 : *std::ranges::max_element(m_laid_rows) + 1;

    std::vector<bool> used(cuts.size(), false);
    for (const auto& grain : laid) {
        if (const size_t number = std::get<5>(grain); number < used.size()) {
            used[number] = true;
        }
    }
    const auto laid_hot = [&](size_t i) {
        return m_hover_laid == i || (m_hover_cut && std::get<5>(laid[i]) == *m_hover_cut);
    };
    const auto cut_hot = [&](size_t k) {
        return m_hover_cut == k || (m_hover_laid && std::get<5>(laid[*m_hover_laid]) == k);
    };
    const auto chosen = [this](size_t number) { return std::ranges::binary_search(m_selection, number); };

    const float pixel_x = m_metrics.pixel.x;
    const float pixel_y = m_metrics.pixel.y;
    std::vector<float> boxes;
    boxes.reserve((cuts.size() + laid.size() * 2) * 7 + 4096);

    const auto bump = [pixel_x](std::vector<float>& out, float left, float right, float low, float high, glm::vec3 color) {
        const auto count = std::min<size_t>(static_cast<size_t>((right - left) / (2.0F * pixel_x)), 20);
        if (count < 4) {
            add_box(out, left, right, low, high, color);
            return;
        }
        const float step = (right - left) / static_cast<float>(count);
        for (size_t c = 0; c < count; ++c) {
            const float phase = (static_cast<float>(c) + 0.5F) / static_cast<float>(count);
            const float envelope = std::max(0.5F - 0.5F * std::cos(2.0F * glm::pi<float>() * phase), 0.1F);
            add_box(out, left + step * static_cast<float>(c), left + step * static_cast<float>(c + 1), low, low + (high - low) * envelope, color);
        }
    };

    const float cut_tall = m_cuts_box.height() / static_cast<float>(m_cut_row_count);
    const glm::vec3 rest = glm::vec3(Common::palette().faded);
    for (size_t k = 0; k < cuts.size(); ++k) {
        if (!in_source(cuts[k])) {
            continue;
        }
        const float left = source_x(cuts[k].first);
        const float right = std::max(source_x(cuts[k].second), left + pixel_x);
        const float top = m_cuts_box.max.y - cut_tall * static_cast<float>(m_cut_rows[k]);
        const glm::vec3 tint = k < cut_colours.size() ? cut_colours[k] : rest;
        glm::vec3 color = used[k] ? tint : tint * 0.22F;
        if (chosen(k)) {
            color = toward_white(tint, 0.5F);
        }
        if (cut_hot(k)) {
            color = glm::vec3(1.0F);
        }
        bump(boxes, left, right, top - cut_tall + pixel_y, top, color);
    }

    const float laid_tall = m_laid_box.height() / static_cast<float>(m_laid_row_count);
    size_t outputs = sound ? std::max<size_t>(sound->size(), 1) : 1;
    for (const auto& grain : laid) {
        outputs = std::max(outputs, std::get<1>(grain).size());
    }
    for (size_t i = 0; i < laid.size(); ++i) {
        const auto& [span, levels, lit, tint, cut, number] = laid[i];
        if (!in_laid(span)) {
            continue;
        }
        const float left = laid_x(span.first);
        const float right = std::max(laid_x(span.second), left + pixel_x);
        const float top = m_laid_box.max.y - laid_tall * static_cast<float>(m_laid_rows[i]);
        const size_t slices = std::max<size_t>(levels.size(), 1);
        const float slice_tall = (laid_tall - pixel_y) / static_cast<float>(slices);
        for (size_t o = 0; o < slices; ++o) {
            const auto level = static_cast<float>(std::clamp(o < levels.size() ? levels[o] : 0.0, 0.0, 1.0));
            glm::vec3 color = tint * (0.08F + 0.92F * level);
            if (lit) {
                color = glm::min(color * 1.5F + glm::vec3(0.1F), glm::vec3(1.0F));
            }
            if (chosen(number)) {
                color = toward_white(color, 0.45F);
            }
            if (laid_hot(i)) {
                color = toward_white(color, 0.7F);
            }
            const float high = top - slice_tall * static_cast<float>(o);
            bump(boxes, left, right, high - slice_tall, high, color);
        }
    }

    const float band = m_outputs_box.height() / static_cast<float>(outputs);
    const auto columns = static_cast<size_t>(std::max(m_outputs_box.width() / pixel_x, 1.0F));
    const std::tuple<const void*, Stretch, size_t> key { sound.get(), laid_view, columns };
    if (key != m_columns_for) {
        m_columns_for = key;
        m_columns.assign(outputs, std::vector<std::pair<float, float>>(columns, { 0.0F, 0.0F }));
        if (sound) {
            double peak = 1.0e-9;
            for (const auto& channel : *sound) {
                for (const double sample : channel) {
                    peak = std::max(peak, std::abs(sample));
                }
            }
            for (size_t o = 0; o < outputs && o < sound->size(); ++o) {
                const auto& channel = (*sound)[o];
                for (size_t c = 0; c < columns; ++c) {
                    const auto from = static_cast<size_t>(static_cast<double>(laid_view.first) + laid_width * static_cast<double>(c) / static_cast<double>(columns));
                    const auto to = std::max(from + 1, static_cast<size_t>(static_cast<double>(laid_view.first) + laid_width * static_cast<double>(c + 1) / static_cast<double>(columns)));
                    double low = 0.0;
                    double high = 0.0;
                    for (size_t k = from; k < to && k < channel.size(); ++k) {
                        low = std::min(low, channel[k]);
                        high = std::max(high, channel[k]);
                    }
                    m_columns[o][c] = { static_cast<float>(low / peak), static_cast<float>(high / peak) };
                }
            }
        }
    }
    std::vector<std::vector<std::pair<float, size_t>>> loudest(outputs, std::vector<std::pair<float, size_t>>(columns, { 0.0F, SIZE_MAX }));
    for (size_t i = 0; i < laid.size(); ++i) {
        const auto& [span, levels, lit, tint, cut, number] = laid[i];
        if (!in_laid(span)) {
            continue;
        }
        const auto first = static_cast<double>(span.first);
        const auto length_of = static_cast<double>(std::max<uint64_t>(span.second - span.first, 1));
        const auto c0 = static_cast<size_t>(std::max(0.0, (first - static_cast<double>(laid_view.first)) / laid_width * static_cast<double>(columns)));
        const auto c1 = std::min(columns, static_cast<size_t>(std::ceil((static_cast<double>(span.second) - static_cast<double>(laid_view.first)) / laid_width * static_cast<double>(columns))));
        for (size_t o = 0; o < levels.size() && o < outputs; ++o) {
            const auto level = static_cast<float>(std::clamp(levels[o], 0.0, 1.0));
            if (level <= 0.0F) {
                continue;
            }
            for (size_t c = c0; c < c1; ++c) {
                const double frame = static_cast<double>(laid_view.first) + laid_width * (static_cast<double>(c) + 0.5) / static_cast<double>(columns);
                const double phase = std::clamp((frame - first) / length_of, 0.0, 1.0);
                const auto weight = level * static_cast<float>(0.5 - 0.5 * std::cos(2.0 * glm::pi<double>() * phase));
                if (weight > loudest[o][c].first) {
                    loudest[o][c] = { weight, i };
                }
            }
        }
    }
    const float step = m_outputs_box.width() / static_cast<float>(columns);
    for (size_t o = 0; o < outputs; ++o) {
        const float bottom = m_outputs_box.max.y - band * static_cast<float>(o + 1) + pixel_y;
        const float top = m_outputs_box.max.y - band * static_cast<float>(o) - pixel_y * 2.0F;
        const float middle = (bottom + top) * 0.5F;
        const float half = (top - bottom) * 0.5F;
        add_box(boxes, m_outputs_box.min.x, m_outputs_box.max.x, middle, middle + pixel_y, glm::vec3(0.18F));
        for (size_t c = 0; c < columns; ++c) {
            const auto [low, high] = o < m_columns.size() ? m_columns[o][c] : std::pair { 0.0F, 0.0F };
            const size_t index = loudest[o][c].second;
            if (index == SIZE_MAX && high - low <= 0.0F) {
                continue;
            }
            glm::vec3 color(0.4F);
            if (index != SIZE_MAX) {
                color = laid_hot(index) ? glm::vec3(1.0F) : std::get<2>(laid[index]) ? glm::min(std::get<3>(laid[index]) * 1.3F, glm::vec3(1.0F)) : std::get<3>(laid[index]);
            }
            const float x = m_outputs_box.min.x + step * static_cast<float>(c);
            const float from = middle + half * low;
            const float to = std::max(middle + half * high, from + pixel_y);
            add_box(boxes, x, x + step, from, to, color);
        }
    }

    const glm::vec3 text = glm::vec3(Common::palette().text);
    if (const auto place = m_place ? m_place() : std::nullopt; place && *place >= source_view.first && *place < source_view.second) {
        const float x = source_x(*place);
        add_box(boxes, x, x + pixel_x, m_waveform_box.min.y, m_waveform_box.max.y, text);
    }
    if (loop_at && *loop_at >= laid_view.first && *loop_at < laid_view.second) {
        const float x = laid_x(*loop_at);
        add_box(boxes, x, x + pixel_x, m_outputs_box.min.y, m_laid_box.max.y, text);
    }
    if (m_voices) {
        const auto voices = m_voices();
        for (size_t i = 0; i < voices.size(); ++i) {
            if (!voices[i]) {
                continue;
            }
            const auto& [stretch, reading] = *voices[i];
            if (!in_source(stretch)) {
                continue;
            }
            const glm::vec3 wash = Common::k_tap_colors[i % Common::k_tap_colors.size()] * 0.35F;
            const float from = source_x(std::max(stretch.first, source_view.first));
            const float to = std::max(source_x(std::min(stretch.second, source_view.second)), from + pixel_x);
            add_box(boxes, from, to, m_waveform_box.min.y, m_waveform_box.min.y + m_waveform_box.height() * 0.08F, wash);
            if (reading >= source_view.first && reading < source_view.second) {
                const float x = source_x(reading);
                add_box(boxes, x - pixel_x, x + pixel_x, m_waveform_box.min.y, m_waveform_box.max.y, Common::k_tap_colors[i % Common::k_tap_colors.size()]);
            }
        }
    }
    const auto bracket = [&](const Stretch& span) {
        if (!in_source(span)) {
            return;
        }
        const float from = source_x(std::max(span.first, source_view.first));
        const float to = std::max(source_x(std::min(span.second, source_view.second)), from + pixel_x * 2.0F);
        const float thick = pixel_y * 4.0F;
        for (const auto& [left, right, low, high] : std::array {
                 std::array { from, to, m_waveform_box.min.y, m_waveform_box.min.y + thick },
                 std::array { from, to, m_waveform_box.max.y - thick, m_waveform_box.max.y },
                 std::array { from, from + pixel_x * 2.0F, m_waveform_box.min.y, m_waveform_box.max.y },
                 std::array { to - pixel_x * 2.0F, to, m_waveform_box.min.y, m_waveform_box.max.y } }) {
            add_box(boxes, left, right, low, high, glm::vec3(1.0F));
        }
    };
    if (m_hover_laid) {
        bracket(std::get<4>(laid[*m_hover_laid]));
    } else if (m_hover_cut) {
        bracket(cuts[*m_hover_cut]);
    }

    if (m_band) {
        const auto& strip = m_band_source ? m_cuts_box : m_laid_box;
        const float from = std::clamp(std::min(m_band->first, m_band->second), strip.min.x, strip.max.x);
        const float to = std::clamp(std::max(m_band->first, m_band->second), strip.min.x, strip.max.x);
        const float rim = pixel_x * 2.0F;
        add_box(boxes, from, to, strip.max.y - rim, strip.max.y, glm::vec3(1.0F));
        add_box(boxes, from, to, strip.min.y, strip.min.y + rim, glm::vec3(1.0F));
        add_box(boxes, from, from + rim, strip.min.y, strip.max.y, glm::vec3(1.0F));
        add_box(boxes, to - rim, to, strip.min.y, strip.max.y, glm::vec3(1.0F));
    }
    const auto overview = [&](const Kinesis::AABB2D& track, uint64_t total, const Stretch& shown, bool zoomed) {
        const float tall = track.height();
        add_box(boxes, track.min.x, track.max.x, track.min.y + tall * 0.2F, track.max.y - tall * 0.2F, glm::vec3(0.10F));
        const auto along = [&](uint64_t frame) {
            return track.min.x + track.width() * static_cast<float>(static_cast<double>(std::min(frame, total)) / static_cast<double>(total));
        };
        const float from = along(shown.first);
        const float to = std::max(along(shown.second), from + 4.0F * pixel_x);
        const glm::vec3 wash = zoomed ? glm::vec3(0.34F) : glm::vec3(0.20F);
        add_box(boxes, from, to, track.min.y, track.max.y, wash);
        const glm::vec3 rim = zoomed ? glm::vec3(1.0F) : glm::vec3(0.45F);
        add_box(boxes, from, to, track.max.y - pixel_y, track.max.y, rim);
        add_box(boxes, from, to, track.min.y, track.min.y + pixel_y, rim);
        add_box(boxes, from, from + 2.0F * pixel_x, track.min.y, track.max.y, rim);
        add_box(boxes, to - 2.0F * pixel_x, to, track.min.y, track.max.y, rim);
    };
    overview(m_source_overview_box, length, source_view, m_source_zoomed);
    overview(m_laid_overview_box, m_laid_frames, laid_view, m_laid_zoomed);
    for (size_t k = 0; k < cuts.size(); ++k) {
        const float tall = m_source_overview_box.height();
        const float left = m_source_overview_box.min.x + m_source_overview_box.width() * static_cast<float>(static_cast<double>(std::min(cuts[k].first, length)) / static_cast<double>(length));
        const float right = m_source_overview_box.min.x + m_source_overview_box.width() * static_cast<float>(static_cast<double>(std::min(cuts[k].second, length)) / static_cast<double>(length));
        add_box(boxes, left, std::max(right, left + pixel_x), m_source_overview_box.min.y + tall * 0.3F, m_source_overview_box.max.y - tall * 0.3F,
            k < cut_colours.size() ? cut_colours[k] : glm::vec3(0.6F));
    }
    for (const auto& grain : laid) {
        const Stretch& span = std::get<0>(grain);
        const float tall = m_laid_overview_box.height();
        const float left = m_laid_overview_box.min.x + m_laid_overview_box.width() * static_cast<float>(static_cast<double>(std::min(span.first, m_laid_frames)) / static_cast<double>(m_laid_frames));
        const float right = m_laid_overview_box.min.x + m_laid_overview_box.width() * static_cast<float>(static_cast<double>(std::min(span.second, m_laid_frames)) / static_cast<double>(m_laid_frames));
        add_box(boxes, left, std::max(right, left + pixel_x), m_laid_overview_box.min.y + tall * 0.3F, m_laid_overview_box.max.y - tall * 0.3F, std::get<3>(grain));
    }

    if (m_keyed) {
        constexpr size_t k_key_cells = 14;
        const float cell = 6.0F * pixel_x;
        const float right = m_box.max.x - 8.0F * pixel_x;
        const float top = m_source_overview_box.min.y - m_metrics.row * 0.3F;
        for (size_t c = 0; c < k_key_cells; ++c) {
            const float x = right - cell * static_cast<float>(k_key_cells - c);
            add_box(boxes, x, x + cell, top - m_metrics.row * 0.35F, top, grain_ramp(static_cast<float>(c) / static_cast<float>(k_key_cells - 1)));
        }
    }

    std::vector<float> ribbons;
    const size_t segments = laid.size() > k_curved_ribbons ? 1 : 8;
    const float base_alpha = std::clamp(0.55F / std::sqrt(static_cast<float>(std::max<size_t>(laid.size(), 1))), 0.04F, 0.35F);
    ribbons.reserve(laid.size() * segments * 9);
    const float y_from = m_cuts_box.min.y;
    const float y_to = m_laid_box.max.y;
    for (size_t pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i < laid.size(); ++i) {
            const bool hot = laid_hot(i);
            const bool picked = chosen(std::get<5>(laid[i]));
            if ((pass == 1) != (hot || picked)) {
                continue;
            }
            const auto& [span, levels, lit, tint, cut, number] = laid[i];
            if (!in_source(cut) && !in_laid(span)) {
                continue;
            }
            const float x_from = source_x((cut.first + cut.second) / 2);
            const float x_to = laid_x((span.first + span.second) / 2);
            const float alpha = hot ? 0.95F : picked ? 0.85F : lit ? 0.7F : base_alpha;
            const float thick = hot ? 2.5F : picked ? 2.0F : 1.0F;
            const glm::vec3 color = hot ? glm::vec3(1.0F) : picked ? toward_white(tint, 0.4F) : tint;
            for (size_t s = 0; s < segments; ++s) {
                const float t0 = static_cast<float>(s) / static_cast<float>(segments);
                const float t1 = static_cast<float>(s + 1) / static_cast<float>(segments);
                const float a = segments == 1 ? 0.0F : smooth(t0);
                const float b = segments == 1 ? 1.0F : smooth(t1);
                ribbons.insert(ribbons.end(), { x_from + (x_to - x_from) * a, y_from + (y_to - y_from) * t0, x_from + (x_to - x_from) * b, y_from + (y_to - y_from) * t1,
                    color.r, color.g, color.b, alpha, thick });
            }
        }
    }

    std::vector<float> card_lines;
    m_card_box.reset();
    std::optional<size_t> focus_laid = m_hover_laid;
    std::optional<size_t> focus_cut = focus_laid ? std::nullopt : m_hover_cut;
    if (!focus_laid && !focus_cut && m_focus) {
        for (size_t i = 0; i < laid.size(); ++i) {
            if (std::get<5>(laid[i]) == *m_focus) {
                focus_laid = i;
                break;
            }
        }
        if (!focus_laid && *m_focus < cuts.size()) {
            focus_cut = m_focus;
        }
    }
    if (focus_laid || focus_cut) {
        Stretch from;
        glm::vec3 tint(0.7F);
        std::vector<double> levels;
        float across = 0.0F;
        if (focus_laid) {
            const auto& [span, level_of, lit, color, cut, number] = laid[*focus_laid];
            from = cut;
            tint = color;
            levels = level_of;
            across = laid_x((span.first + span.second) / 2);
        } else {
            from = cuts[*focus_cut];
            tint = *focus_cut < cut_colours.size() ? cut_colours[*focus_cut] : rest;
            across = source_x((from.first + from.second) / 2);
        }
        const float wide = 280.0F * pixel_x;
        const float tall = 120.0F * pixel_y;
        const float left = std::clamp(across - wide * 0.5F, m_box.min.x, std::max(m_box.max.x - wide, m_box.min.x));
        const float middle = (m_ribbons_box.min.y + m_ribbons_box.max.y) * 0.5F;
        const Kinesis::AABB2D card { .min = { left, middle - tall * 0.5F }, .max = { left + wide, middle + tall * 0.5F } };
        m_card_box = card;
        add_box(boxes, card.min.x, card.max.x, card.min.y, card.max.y, glm::vec3(0.035F));
        const float rim = pixel_x * 2.0F;
        add_box(boxes, card.min.x, card.max.x, card.max.y - rim, card.max.y, tint);
        add_box(boxes, card.min.x, card.max.x, card.min.y, card.min.y + rim, tint);
        add_box(boxes, card.min.x, card.min.x + rim, card.min.y, card.max.y, tint);
        add_box(boxes, card.max.x - rim, card.max.x, card.min.y, card.max.y, tint);

        const float pad = 10.0F * pixel_x;
        const float bars_wide = levels.empty() ? 0.0F : std::min(56.0F * pixel_x, 18.0F * pixel_x * static_cast<float>(levels.size()));
        const Kinesis::AABB2D inner { .min = { card.min.x + pad, card.min.y + pad * (pixel_y / pixel_x) }, .max = { card.max.x - pad - bars_wide - (levels.empty() ? 0.0F : pad), card.max.y - pad * (pixel_y / pixel_x) } };
        const float centre = (inner.min.y + inner.max.y) * 0.5F;
        const float reach = inner.height() * 0.5F;
        const size_t count = static_cast<size_t>(std::max(from.second, from.first + 1) - from.first);
        std::vector<double> samples(std::min<size_t>(count, 8192), 0.0);
        if (m_source->stream) {
            m_source->stream->get_channel_frames(std::span<double>(samples), 0, from.first);
        }
        const float peak = std::max(m_source->peak, 1.0e-6F);
        const auto steps = std::max<size_t>(static_cast<size_t>(inner.width() / (2.0F * pixel_x)), 1);
        card_lines.insert(card_lines.end(), { inner.min.x, centre, inner.max.x, centre, 0.25F, 0.25F, 0.25F });
        for (size_t c = 0; c < steps; ++c) {
            const size_t a = samples.size() * c / steps;
            const size_t b = std::max(samples.size() * (c + 1) / steps, a + 1);
            double low = 0.0;
            double high = 0.0;
            for (size_t k = a; k < b && k < samples.size(); ++k) {
                low = std::min(low, samples[k]);
                high = std::max(high, samples[k]);
            }
            const float x = inner.min.x + inner.width() * (static_cast<float>(c) + 0.5F) / static_cast<float>(steps);
            card_lines.insert(card_lines.end(), { x, centre + reach * std::clamp(static_cast<float>(low) / peak, -1.0F, 1.0F), x,
                centre + reach * std::max(std::clamp(static_cast<float>(high) / peak, -1.0F, 1.0F), -0.99F) + pixel_y, tint.r, tint.g, tint.b });
        }
        constexpr size_t k_window_points = 32;
        for (const float sign : { 1.0F, -1.0F }) {
            for (size_t p = 0; p < k_window_points; ++p) {
                const auto phase = [](size_t q) { return static_cast<float>(q) / static_cast<float>(k_window_points); };
                const auto height = [&](size_t q) { return 0.5F - 0.5F * std::cos(2.0F * glm::pi<float>() * phase(q)); };
                card_lines.insert(card_lines.end(), { inner.min.x + inner.width() * phase(p), centre + sign * reach * height(p),
                    inner.min.x + inner.width() * phase(p + 1), centre + sign * reach * height(p + 1), 1.0F, 1.0F, 1.0F });
            }
        }
        for (size_t o = 0; o < levels.size(); ++o) {
            const float cell = bars_wide / static_cast<float>(levels.size());
            const float x = card.max.x - pad - bars_wide + cell * static_cast<float>(o);
            const auto level = static_cast<float>(std::clamp(levels[o], 0.0, 1.0));
            add_box(boxes, x + pixel_x, x + cell - pixel_x, inner.min.y, inner.max.y, glm::vec3(0.1F));
            add_box(boxes, x + pixel_x, x + cell - pixel_x, inner.min.y, inner.min.y + inner.height() * level, tint);
        }
    }

    m_last_laid = std::move(laid);
    m_last_cut = std::move(cuts);
    m_loudest = std::move(loudest);
    put(m_surface, m_ribbons, std::move(ribbons));
    put(m_surface, m_boxes, std::move(boxes));
    put(m_surface, m_card, std::move(card_lines));
}

} // namespace MayaFlux::Yantra::Granular
