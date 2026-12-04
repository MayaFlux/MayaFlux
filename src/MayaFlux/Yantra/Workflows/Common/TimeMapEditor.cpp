#include "TimeMapEditor.hpp"

#include "AudioPlayer.hpp"

#include "MayaFlux/Kinesis/MotionCurves.hpp"
#include "MayaFlux/Kinesis/Tendency/TendencyFactories.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"

namespace MayaFlux::Yantra::Common {

namespace Forma = Portal::Forma;
using Topology = Portal::Graphics::PrimitiveTopology;

namespace {

    constexpr double k_ratio_floor = 0.02;
    constexpr float k_nearest_x = 0.02F;
    constexpr float k_reach_pixels = 12.0F;
    constexpr float k_handle_pixels = 4.0F;
    constexpr float k_inset_pixels = 8.0F;
    constexpr double k_shortest = 0.05;
    constexpr double k_longest = 600.0;
    constexpr size_t k_curve_steps = 600;
    constexpr size_t k_side_rows = 320;
    constexpr size_t k_made_points = 5;

    constexpr std::array<std::pair<std::string_view, TimeShape>, 7> k_shapes { {
        { "freeze", TimeShape::Freeze },
        { "linear", TimeShape::Linear },
        { "exp", TimeShape::Exponential },
        { "accel", TimeShape::Quadratic },
        { "pingpong", TimeShape::PingPong },
        { "points", TimeShape::Points },
        { "draw", TimeShape::Drawn },
    } };

    std::vector<glm::vec2> usual_points(TimeShape shape)
    {
        switch (shape) {
        case TimeShape::Freeze:
            return { { 0.5F, 0.5F } };
        case TimeShape::Quadratic:
            return { { 0.0F, 0.0F }, { 0.5F, 0.25F }, { 1.0F, 1.0F } };
        case TimeShape::PingPong:
            return { { 0.0F, 0.0F }, { 0.25F, 1.0F } };
        default:
            return { { 0.0F, 0.0F }, { 1.0F, 1.0F } };
        }
    }

    /** Points joined straight or by a spline, evenly sampled across the unit of time. */
    std::vector<double> sampled(const std::vector<glm::vec2>& points, bool smooth)
    {
        std::vector<double> out(TimeCurve::k_samples, 0.0);
        if (points.empty()) {
            return out;
        }
        size_t at = 0;
        const auto y = [&points](size_t i) { return static_cast<double>(points[i].y); };
        for (size_t i = 0; i < out.size(); ++i) {
            const auto x = static_cast<float>(i) / static_cast<float>(out.size() - 1);
            while (at + 1 < points.size() && points[at + 1].x <= x) {
                ++at;
            }
            if (x <= points.front().x || at + 1 >= points.size()) {
                out[i] = x <= points.front().x ? y(0) : y(points.size() - 1);
                continue;
            }
            const double t = static_cast<double>(x - points[at].x)
                / std::max(static_cast<double>(points[at + 1].x - points[at].x), 1.0e-9);
            if (!smooth) {
                out[i] = std::lerp(y(at), y(at + 1), t);
                continue;
            }
            Eigen::MatrixXd four(1, 4);
            four << y(at > 0 ? at - 1 : at), y(at), y(at + 1), y(std::min(at + 2, points.size() - 1));
            out[i] = Kinesis::interpolate(four, t, Kinesis::InterpolationMode::CATMULL_ROM)(0);
        }
        return out;
    }

    Kinesis::TimeMap shaped(const TimeCurve& curve)
    {
        namespace Maps = Kinesis::TimeMaps;
        const double seconds = std::max(curve.seconds, k_shortest);

        if (curve.shape == TimeShape::Drawn) {
            return Maps::piecewise_linear(std::vector<double>(curve.drawn.begin(), curve.drawn.end()), seconds);
        }
        if (curve.shape == TimeShape::Points) {
            return Maps::piecewise_linear(sampled(curve.points, curve.smooth), seconds);
        }

        const auto usual = usual_points(curve.shape);
        const auto& p = curve.points.size() >= usual.size() ? curve.points : usual;
        const double first = p.front().y;

        switch (curve.shape) {
        case TimeShape::Freeze:
            return Kinesis::constant<double, double>(first);
        case TimeShape::Linear:
            return Maps::linear(first, p[1].y, static_cast<double>(p[1].x) * seconds);
        case TimeShape::Exponential: {
            const auto raised = Maps::exponential(first + k_ratio_floor, p[1].y + k_ratio_floor,
                static_cast<double>(p[1].x) * seconds);
            return { .fn = [raised](const double& t) { return raised(t) - k_ratio_floor; } };
        }
        case TimeShape::Quadratic: {
            const double middle = p[1].y - first;
            const double end = p[2].y - first;
            const auto through = Maps::quadratic(first, (4.0 * middle - end) / seconds,
                4.0 * (end - 2.0 * middle) / (seconds * seconds));
            return { .fn = [through, seconds](const double& t) { return through(std::min(t, seconds)); } };
        }
        default: {
            const double low = std::min(first, static_cast<double>(p[1].y));
            const double high = std::max(first, static_cast<double>(p[1].y));
            if (!(high > low)) {
                return Kinesis::constant<double, double>(low);
            }
            const double velocity = (high - low) / std::max(static_cast<double>(p[1].x) * seconds, 1.0e-3);
            return Maps::triangle(low, high, p[1].y >= first ? velocity : -velocity, first);
        }
        }
    }

} // namespace

TimeCurve TimeCurve::of(TimeShape shape, double seconds)
{
    TimeCurve out;
    out.seconds = std::clamp(seconds, k_shortest, k_longest);
    out.shape = shape;
    out.points = usual_points(shape);
    if (shape == TimeShape::Drawn) {
        out.drawn.resize(k_samples);
        for (size_t i = 0; i < k_samples; ++i) {
            out.drawn[i] = static_cast<float>(i) / static_cast<float>(k_samples - 1);
        }
    }
    return out;
}

void TimeCurve::become(TimeShape next)
{
    if (next == shape) {
        return;
    }
    const auto outline = unit();
    const auto at = [this, &outline](size_t i, size_t count) {
        const double along = static_cast<double>(i) / static_cast<double>(count - 1);
        return static_cast<float>(std::clamp(outline(along * seconds), 0.0, 1.0));
    };
    if (next == TimeShape::Drawn) {
        std::vector<float> values(k_samples);
        for (size_t i = 0; i < k_samples; ++i) {
            values[i] = at(i, k_samples);
        }
        drawn = std::move(values);
    } else if (next == TimeShape::Points) {
        std::vector<glm::vec2> made;
        for (size_t i = 0; i < k_made_points; ++i) {
            made.emplace_back(static_cast<float>(i) / static_cast<float>(k_made_points - 1), at(i, k_made_points));
        }
        points = std::move(made);
    } else {
        points = usual_points(next);
    }
    shape = next;
}

Kinesis::TimeMap TimeCurve::unit() const
{
    return { .fn = [map = shaped(*this)](const double& t) { return std::clamp(map(t), 0.0, 1.0); } };
}

Kinesis::TimeMap TimeCurve::over(std::shared_ptr<const glm::dvec2> range) const
{
    return { .fn = [map = unit(), range = std::move(range)](const double& t) {
        return range->x + map(t) * (range->y - range->x);
    } };
}

// =============================================================================
// Editor
// =============================================================================

TimeMapEditor::TimeMapEditor(Forma::Surface surface, TimeMapSubject subject, Events events)
    : m_surface(std::move(surface))
    , m_subject(std::move(subject))
    , m_events(std::move(events))
{
}

double TimeMapEditor::natural() const
{
    if (!m_range) {
        return 1.0;
    }
    return std::max(static_cast<double>(m_range->second - m_range->first) / std::max(m_subject.per_second, 1.0e-9), k_shortest);
}

TimeCurve TimeMapEditor::current() const
{
    return m_curve.value_or(TimeCurve::of(TimeShape::Linear, natural()));
}

void TimeMapEditor::write(std::optional<TimeCurve> curve)
{
    if (m_subject.write) {
        m_subject.write(std::move(curve));
    }
}

void TimeMapEditor::build(const Kinesis::AABB2D& box)
{
    m_box = box;
    m_curve = m_subject.read();
    m_range = m_subject.range();
    m_held.reset();
    m_stroke.reset();
    m_dirty = false;
    m_dotted = false;
    m_parts.clear();

    const auto metrics = AudioPlayer::Metrics::of(m_surface);
    m_pixel = metrics.pixel;
    const float row = metrics.row;
    const float gap = metrics.gap.x;
    AudioPlayer::dress(m_surface, m_elements, box, k_ground, 6.0F);

    const std::weak_ptr<TimeMapEditor> weak = weak_from_this();
    float at = box.min.x + gap;
    float top = box.max.y - metrics.gap.y;
    const auto button = [&](const std::string& part, const std::string& text, bool lit, std::function<void(TimeMapEditor&)> act) {
        const float wide = metrics.width_of(text);
        const Kinesis::AABB2D place { .min = { at, top - row }, .max = { at + wide, top } };
        AudioPlayer::button(m_surface, metrics, m_elements, place, text,
            [weak, act = std::move(act)] {
                if (const auto self = weak.lock()) {
                    act(*self);
                }
            },
            lit ? k_on : k_button);
        m_parts.emplace_back(part, place);
        at += wide + gap;
    };

    for (const auto& [name, shape] : k_shapes) {
        button(std::string(name), std::string(name), m_curve && m_curve->shape == shape, [shape](TimeMapEditor& self) {
            auto next = self.m_curve ? *self.m_curve : TimeCurve::of(shape, self.natural());
            next.become(shape);
            self.write(std::move(next));
        });
    }
    button("off", "off", !m_curve, [](TimeMapEditor& self) { self.write(std::nullopt); });
    if (m_events.window) {
        button("window", "window", false, [](TimeMapEditor& self) { self.m_events.window(); });
    }
    if (m_events.close) {
        button("close", "close", false, [](TimeMapEditor& self) { self.m_events.close(); });
    }

    at = box.min.x + gap;
    top -= row + metrics.gap.y;
    const auto stretch = [](double factor) {
        return [factor](TimeMapEditor& self) {
            auto next = self.current();
            next.seconds = std::clamp(factor > 0.0 ? next.seconds * factor : self.natural(), k_shortest, k_longest);
            self.write(std::move(next));
        };
    };
    button("shorter", "-", false, stretch(0.8));
    button("longer", "+", false, stretch(1.25));
    button("natural", "natural", false, stretch(0.0));
    const auto shown = current();
    button("after", shown.cycle ? "cycle" : "hold", false, [](TimeMapEditor& self) {
        auto next = self.current();
        next.cycle = !next.cycle;
        self.write(std::move(next));
    });
    if (m_curve && m_curve->shape == TimeShape::Points) {
        button("smooth", "smooth", m_curve->smooth, [](TimeMapEditor& self) {
            auto next = self.current();
            next.smooth = !next.smooth;
            self.write(std::move(next));
        });
    }
    AudioPlayer::label(m_surface, metrics, m_elements,
        { .min = { at, top - row }, .max = { box.max.x - gap, top } },
        std::format("{:.2f} s  (normal speed {:.2f} s)", shown.seconds, natural()));

    top -= row + metrics.gap.y;
    const float side = m_subject.side ? 60.0F * m_pixel.x : 0.0F;
    const float floor = box.min.y + metrics.gap.y;
    m_side = { .min = { box.min.x + gap, floor }, .max = { box.min.x + gap + side, top } };
    m_graph = { .min = { m_side.max.x + (side > 0.0F ? gap : 0.0F), floor }, .max = { box.max.x - gap, top } };
    const Kinesis::AABB2D panel = m_graph;
    if (side > 0.0F) {
        AudioPlayer::dress(m_surface, m_elements, m_side, k_lane, 0.0F);
    }
    AudioPlayer::dress(m_surface, m_elements, panel, k_lane, 0.0F);
    const glm::vec2 inset = k_inset_pixels * m_pixel;
    m_graph = { .min = panel.min + inset, .max = panel.max - inset };
    m_side.min.y = m_graph.min.y;
    m_side.max.y = m_graph.max.y;
    m_parts.emplace_back("graph", m_graph);

    const auto shape = [this](Forma::GeometryFn<std::vector<float>> geometry, Topology topology) {
        auto made = Forma::create_element<std::vector<float>>(m_surface, std::move(geometry), std::vector<float> {}, topology);
        m_surface.layer().set_interactive(made.element.id, false);
        m_elements.push_back(made.element.id);
        return made;
    };
    m_wave = shape(tinted_lines(1.0F), Topology::LINE_LIST);
    m_lines = shape(tinted_lines(2.0F), Topology::LINE_LIST);
    m_marks = shape(tinted_boxes(m_pixel), Topology::TRIANGLE_LIST);
    m_dot = shape(tinted_boxes(m_pixel), Topology::TRIANGLE_LIST);

    m_surface_graph = m_surface.layer().add(Forma::Element {}.with_name("time_map_graph").with_bounds(panel)).id();
    m_elements.push_back(m_surface_graph);
    listen();
    draw_side();
    draw_curve();
}

void TimeMapEditor::listen()
{
    const std::weak_ptr<TimeMapEditor> weak = weak_from_this();
    const auto at = [weak](void (TimeMapEditor::*act)(glm::vec2)) {
        return [weak, act](uint32_t, glm::vec2 where) {
            if (const auto self = weak.lock()) {
                ((*self).*act)(where);
            }
        };
    };
    const auto done = [weak](uint32_t, glm::vec2) {
        if (const auto self = weak.lock()) {
            self->release();
        }
    };
    auto& ctx = m_surface.ctx();
    ctx.on_press(m_surface_graph, IO::MouseButtons::Left, at(&TimeMapEditor::press));
    ctx.on_drag(m_surface_graph, IO::MouseButtons::Left, at(&TimeMapEditor::move));
    ctx.on_release(m_surface_graph, IO::MouseButtons::Left, done);
    ctx.on_drag_end(m_surface_graph, IO::MouseButtons::Left, done);
    ctx.on_press(m_surface_graph, IO::MouseButtons::Right, at(&TimeMapEditor::remove_point));
}

glm::vec2 TimeMapEditor::unit_of(glm::vec2 at) const
{
    const glm::vec2 size { std::max(m_graph.width(), 1.0e-6F), std::max(m_graph.height(), 1.0e-6F) };
    return glm::clamp((at - m_graph.min) / size, glm::vec2(0.0F), glm::vec2(1.0F));
}

glm::vec2 TimeMapEditor::place_of(glm::vec2 unit) const
{
    return m_graph.min + unit * glm::vec2(m_graph.width(), m_graph.height());
}

std::optional<size_t> TimeMapEditor::nearest(glm::vec2 at) const
{
    std::optional<size_t> found;
    float closest = k_reach_pixels;
    for (size_t i = 0; m_curve && i < m_curve->points.size(); ++i) {
        const float away = glm::length((place_of(m_curve->points[i]) - at) / m_pixel);
        if (away <= closest) {
            closest = away;
            found = i;
        }
    }
    return found;
}

void TimeMapEditor::press(glm::vec2 at)
{
    m_held.reset();
    m_stroke.reset();
    if (!m_curve) {
        return;
    }
    if (m_curve->shape == TimeShape::Drawn) {
        m_stroke = unit_of(at);
        move(at);
        return;
    }
    m_held = nearest(at);
    if (!m_held && m_curve->shape == TimeShape::Points) {
        const glm::vec2 point = unit_of(at);
        const auto after = std::ranges::upper_bound(m_curve->points, point.x, {}, &glm::vec2::x);
        m_held = static_cast<size_t>(after - m_curve->points.begin());
        m_curve->points.insert(after, point);
        m_dirty = true;
        draw_curve();
    }
}

void TimeMapEditor::move(glm::vec2 at)
{
    if (!m_curve) {
        return;
    }
    const glm::vec2 point = unit_of(at);

    if (m_stroke && m_curve->drawn.size() == TimeCurve::k_samples) {
        glm::vec2 from = *m_stroke;
        glm::vec2 to = point;
        if (from.x > to.x) {
            std::swap(from, to);
        }
        const auto index = [](float x) { return static_cast<size_t>(std::lround(x * static_cast<float>(TimeCurve::k_samples - 1))); };
        const size_t first = index(from.x);
        const size_t last = index(to.x);
        for (size_t i = first; i <= last; ++i) {
            const float along = last > first ? static_cast<float>(i - first) / static_cast<float>(last - first) : 1.0F;
            m_curve->drawn[i] = std::lerp(from.y, to.y, along);
        }
        m_stroke = point;
        m_dirty = true;
        draw_curve();
        return;
    }

    if (!m_held || *m_held >= m_curve->points.size()) {
        return;
    }
    const size_t i = *m_held;
    auto& held = m_curve->points[i];
    held.y = point.y;
    switch (m_curve->shape) {
    case TimeShape::Linear:
    case TimeShape::Exponential:
    case TimeShape::PingPong:
        if (i == 1) {
            held.x = std::max(point.x, k_nearest_x);
        }
        break;
    case TimeShape::Points: {
        const float low = i > 0 ? m_curve->points[i - 1].x : 0.0F;
        const float high = i + 1 < m_curve->points.size() ? m_curve->points[i + 1].x : 1.0F;
        held.x = std::clamp(point.x, low, high);
        break;
    }
    default:
        break;
    }
    m_dirty = true;
    draw_curve();
}

void TimeMapEditor::release()
{
    m_held.reset();
    m_stroke.reset();
    if (std::exchange(m_dirty, false)) {
        write(m_curve);
    }
}

void TimeMapEditor::remove_point(glm::vec2 at)
{
    if (!m_curve || m_curve->shape != TimeShape::Points || m_curve->points.size() <= 2) {
        return;
    }
    if (const auto found = nearest(at)) {
        auto next = *m_curve;
        next.points.erase(next.points.begin() + static_cast<std::ptrdiff_t>(*found));
        write(std::move(next));
    }
}

void TimeMapEditor::draw_curve()
{
    std::vector<float> lines;
    const auto segment = [&lines](glm::vec2 from, glm::vec2 to, const glm::vec3& color) {
        lines.insert(lines.end(), { from.x, from.y, to.x, to.y, color.r, color.g, color.b });
    };
    const auto shown = current();

    const double reach = shown.seconds / natural();
    const float across = reach > 1.0 ? static_cast<float>(1.0 / reach) : 1.0F;
    const float up = reach > 1.0 ? 1.0F : static_cast<float>(reach);
    segment(m_graph.min, place_of({ across, up }), { 0.3F, 0.33F, 0.4F });

    const auto map = shown.unit();
    const glm::vec3 color = m_curve ? m_subject.color : glm::vec3(0.45F);
    const size_t steps = shown.shape == TimeShape::Drawn ? TimeCurve::k_samples : k_curve_steps;
    glm::vec2 before {};
    for (size_t i = 0; m_curve && i <= steps; ++i) {
        const auto along = static_cast<float>(i) / static_cast<float>(steps);
        const auto value = static_cast<float>(map(static_cast<double>(along) * shown.seconds));
        const glm::vec2 here = place_of({ along, value });
        if (i > 0) {
            segment(before, here, color);
        }
        before = here;
    }
    m_lines.state->write(std::move(lines));
    m_lines.sync(&m_surface.layer());

    std::vector<float> boxes;
    if (m_curve && m_curve->shape != TimeShape::Drawn) {
        const glm::vec2 half = k_handle_pixels * m_pixel;
        for (const auto& point : m_curve->points) {
            const glm::vec2 centre = place_of(point);
            boxes.insert(boxes.end(), { centre.x - half.x, centre.x + half.x, centre.y - half.y, centre.y + half.y, 0.95F, 0.95F, 0.97F });
        }
    }
    m_marks.state->write(std::move(boxes));
    m_marks.sync(&m_surface.layer());
}

void TimeMapEditor::draw_side()
{
    std::vector<float> lines;
    if (m_subject.side && m_range && m_side.width() > 0.0F) {
        const auto pixels = static_cast<size_t>(std::max(m_side.height() / m_pixel.y, 1.0F));
        const size_t rows = std::min(pixels, k_side_rows);
        const auto span = static_cast<double>(m_range->second - m_range->first);
        const auto position = [this, span, rows](size_t row) {
            return m_range->first + static_cast<uint64_t>(span * static_cast<double>(row) / static_cast<double>(rows));
        };
        for (size_t row = 0; row < rows; ++row) {
            const uint64_t first = position(row);
            const auto [low, high] = m_subject.side(first, std::max(position(row + 1), first + 1));
            const float y = m_side.min.y + m_side.height() * (static_cast<float>(row) + 0.5F) / static_cast<float>(rows);
            const float half = m_side.width() * 0.5F;
            const glm::vec3 color = m_subject.color * 0.8F;
            lines.insert(lines.end(),
                { m_side.center().x + half * std::clamp(low, -1.0F, 1.0F), y,
                    m_side.center().x + half * std::clamp(high, -1.0F, 1.0F) + m_pixel.x, y, color.r, color.g, color.b });
        }
    }
    m_wave.state->write(std::move(lines));
    m_wave.sync(&m_surface.layer());
}

void TimeMapEditor::follow()
{
    if (m_elements.empty() || m_held || m_stroke) {
        return;
    }
    const auto range = m_subject.range();
    if (!range) {
        return;
    }
    if (m_subject.read() != m_curve) {
        const auto box = m_box;
        clear();
        build(box);
    } else if (range != m_range) {
        const auto box = m_box;
        clear();
        build(box);
    }

    std::vector<float> dot;
    const auto elapsed = m_curve && m_subject.elapsed ? m_subject.elapsed() : std::nullopt;
    if (elapsed) {
        const double along = std::clamp(*elapsed / m_curve->seconds, 0.0, 1.0);
        const glm::vec2 centre = place_of({ static_cast<float>(along), static_cast<float>(m_curve->unit()(*elapsed)) });
        const glm::vec2 half = (k_handle_pixels + 1.0F) * m_pixel;
        dot = { centre.x - half.x, centre.x + half.x, centre.y - half.y, centre.y + half.y, 1.0F, 0.35F, 0.3F };
    }
    if (!dot.empty() || m_dotted) {
        m_dotted = !dot.empty();
        m_dot.state->write(std::move(dot));
        m_dot.sync(&m_surface.layer());
    }
}

std::optional<Kinesis::AABB2D> TimeMapEditor::area(std::string_view part) const
{
    for (const auto& [name, box] : m_parts) {
        if (name == part) {
            return box;
        }
    }
    return std::nullopt;
}

void TimeMapEditor::clear()
{
    for (const uint32_t id : m_elements) {
        Forma::destroy(m_surface, id);
    }
    m_elements.clear();
    m_parts.clear();
}

// =============================================================================
// Window
// =============================================================================

struct TimeMapWindow::State {
    Forma::Surface surface;
    std::shared_ptr<TimeMapEditor> editor;
    glm::uvec2 built {};
    uint32_t anchor {};

    [[nodiscard]] bool open() const
    {
        return surface.window() && !surface.window()->should_close();
    }

    void tick()
    {
        const auto extent = surface.extent();
        if (!open() || extent.x == 0 || extent.y == 0) {
            return;
        }
        if (extent != built) {
            built = extent;
            editor->clear();
            const glm::vec2 margin = 16.0F / glm::vec2(extent);
            editor->build({ .min = glm::vec2(-1.0F) + margin, .max = glm::vec2(1.0F) - margin });
        }
        editor->follow();
    }
};

TimeMapWindow::TimeMapWindow(TimeMapSubject subject, const std::string& title)
{
    static uint64_t next {};
    auto surface = Forma::create_surface(Core::WindowCreateInfo { .title = title, .width = 900, .height = 600 },
        std::format("time_map_{}", next++));
    m_state = std::make_shared<State>(State { .surface = surface,
        .editor = std::make_shared<TimeMapEditor>(surface, std::move(subject), TimeMapEditor::Events {}) });
    m_state->anchor = m_state->surface.layer().add(Forma::Element {}.with_name("time_map_window").non_interactive()).id();
    Forma::bridge().spawn_sync(m_state->surface.layer(), m_state->anchor,
        [weak = std::weak_ptr<State>(m_state)] {
            if (const auto state = weak.lock()) {
                state->tick();
            }
        });
}

TimeMapWindow::~TimeMapWindow()
{
    if (Forma::is_initialized() && m_state->open()) {
        m_state->surface.window()->request_close();
    }
}

bool TimeMapWindow::open() const
{
    return m_state->open();
}

} // namespace MayaFlux::Yantra::Common
