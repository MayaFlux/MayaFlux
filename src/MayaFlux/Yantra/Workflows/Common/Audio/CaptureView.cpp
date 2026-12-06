#include "CaptureView.hpp"

#include "MayaFlux/Yantra/Workflows/Common/View/View.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/BufferProcessingChain.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kinesis/Viewport/ScrollState.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Paper.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Shapes.hpp"
#include "MayaFlux/Portal/Forma/Primitives/TextField.hpp"
#include "MayaFlux/Portal/Forma/Primitives/FormFactory.hpp"
#include "MayaFlux/Portal/Text/GlyphShapes.hpp"
#include "MayaFlux/Portal/Text/TypeFaceFoundry.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux::Yantra::Common {

namespace Forma = Portal::Forma;
namespace Pastelle = Portal::Forma::Pastelle;

namespace {

    using Mode = Kriya::BufferCapture::CaptureMode;
    using Processing = Kriya::BufferCapture::ProcessingControl;
    using Topology = Portal::Graphics::PrimitiveTopology;

    constexpr float k_sources_share = 0.56F;
    constexpr float k_gutter = 14.0F;
    constexpr float k_radius = 5.0F;
    constexpr float k_branch_step = 20.0F;
    constexpr float k_node = 5.0F;
    constexpr float k_line_thickness = 2.0F;

    constexpr std::array<std::pair<Mode, std::string_view>, 4> k_modes { {
        { Mode::TRANSIENT, "transient" },
        { Mode::ACCUMULATE, "accumulate" },
        { Mode::WINDOWED, "window" },
        { Mode::CIRCULAR, "circular" },
    } };

    constexpr std::array<std::string_view, 4> k_mode_says {
        "what arrived since the last frame",
        "a fixed number of blocks, joined",
        "a window that advances by its hop",
        "the latest samples, every frame",
    };

    constexpr std::array<std::pair<Processing, std::string_view>, 3> k_processing { {
        { Processing::AUTOMATIC, "automatic" },
        { Processing::ON_CAPTURE, "on capture" },
        { Processing::MANUAL, "manual" },
    } };

    constexpr std::array<std::string_view, 3> k_processing_says {
        "whoever runs the buffer processes it",
        "the capture processes it, then reads",
        "your code processes it",
    };

    const glm::vec4 k_clear { 0.0F, 0.0F, 0.0F, 0.0F };

    uint32_t framed(Forma::Surface& surface, std::vector<uint32_t>& owned, const Kinesis::AABB2D& box,
        const glm::vec4& face, const glm::vec4& edge, float radius = k_radius)
    {
        return owned.emplace_back(Pastelle::framed(surface, box, face, edge, radius));
    }

    /** The class of an object, without what a template was given. */
    template <typename T>
    std::string class_of(const T& object)
    {
        std::string name = Reflect::dynamic_type_name(object);
        name.erase(std::min(name.find('<'), name.size()));
        const auto colons = name.rfind("::");
        return colons == std::string::npos ? name : name.substr(colons + 2);
    }

    void segment(std::vector<float>& into, glm::vec2 from, glm::vec2 to, const glm::vec4& color)
    {
        into.insert(into.end(), { from.x, from.y, to.x, to.y, color.r, color.g, color.b });
    }

    void bend(std::vector<float>& into, glm::vec2 from, glm::vec2 to, const glm::vec4& color)
    {
        const auto path = Pastelle::branch_path(from, to);
        for (size_t i = 1; i < path.size(); ++i) {
            segment(into, path[i - 1], path[i], color);
        }
    }

    /** A few words for settings that are not those of a fresh source, else nothing. */
    std::string summary_of(const Kriya::BufferCapture& settings)
    {
        switch (settings.get_mode()) {
        case Mode::ACCUMULATE:
            return std::format("{} blocks", settings.get_cycle_count());
        case Mode::WINDOWED:
            return std::format("window {}", settings.get_window_size());
        case Mode::CIRCULAR:
            return std::format("circular {}", settings.get_circular_size());
        default:
            break;
        }
        if (settings.get_processing_control() == Processing::ON_CAPTURE) {
            return "on capture";
        }
        if (settings.get_processing_control() == Processing::MANUAL) {
            return "manual";
        }
        return settings.get_tag();
    }

    std::vector<std::pair<std::string, std::string>> processors_of(const std::shared_ptr<Buffers::AudioBuffer>& buffer)
    {
        std::vector<std::pair<std::string, std::string>> out;
        const auto add = [&out](std::string role, const auto& processor) {
            if (processor) {
                out.emplace_back(std::move(role), class_of(*processor));
            }
        };
        add("default", buffer->get_default_processor());
        if (const auto chain = buffer->get_processing_chain()) {
            add("pre", chain->get_preprocessor(buffer));
            for (const auto& processor : chain->get_processors(buffer)) {
                add("chain", processor);
            }
            add("post", chain->get_postprocessor(buffer));
            add("final", chain->get_final_processor(buffer));
        }
        return out;
    }

} // namespace

CaptureView::CaptureView(Forma::Surface surface, std::shared_ptr<CaptureSubject> subject,
    std::vector<ConfigAction> destinations)
    : m_surface(std::move(surface))
    , m_subject(std::move(subject))
    , m_destinations(std::move(destinations))
{
}

void CaptureView::list_sources()
{
    m_sources = m_subject->sources();
    m_lines.clear();

    std::string_view heading;
    for (size_t i = 0; i < m_sources.size(); ++i) {
        const auto* channel = std::get_if<uint32_t>(&m_sources[i]);
        const auto* stream = std::get_if<std::shared_ptr<Kakshya::DynamicSoundStream>>(&m_sources[i]);
        const std::string_view wanted = channel ? "Inputs" : (stream ? "Audio" : "Buffers");
        if (wanted != heading) {
            heading = wanted;
            m_lines.push_back({ .source = std::nullopt, .name = std::string(heading) });
        }
        if (stream) {
            const auto name = m_subject->offered_name(m_sources[i]);
            m_lines.push_back({ .source = i,
                .head = true,
                .role = std::format("{} ch", (*stream)->get_num_channels()),
                .name = name.empty() ? std::string("stream") : name,
                .set = summary_of(m_subject->recipe(m_sources[i]).settings) });
            continue;
        }
        if (channel) {
            m_lines.push_back({ .source = i,
                .head = true,
                .role = {},
                .name = std::format("input channel {}", *channel),
                .set = summary_of(m_subject->recipe(m_sources[i]).settings) });
            continue;
        }

        const auto& buffer = std::get<std::shared_ptr<Buffers::AudioBuffer>>(m_sources[i]);
        m_lines.push_back({ .source = i,
            .head = true,
            .role = std::format("ch {}", buffer->get_channel_id()),
            .name = class_of(*buffer),
            .set = summary_of(m_subject->recipe(m_sources[i]).settings) });
        for (auto& [role, name] : processors_of(buffer)) {
            const bool branch = role != "default";
            m_lines.push_back({ .source = i, .branch = branch, .role = std::move(role), .name = std::move(name) });
        }
    }
}

void CaptureView::build(const Kinesis::AABB2D& box)
{
    wipe();
    if (!m_ground) {
        m_ground = Pastelle::ground(m_surface, Pastelle::Paper { .base = m_look.ground, .shade = m_look.mottle, .thread = m_look.control });
    }
    m_box = box;
    m_built = true;
    list_sources();

    const auto metrics = View::Metrics::of(m_surface);
    const glm::vec2 gutter = k_gutter * metrics.pixel;

    const float split = box.min.x + box.width() * k_sources_share;
    const float bar = box.min.y + 2.0F * (metrics.row + 8.0F * metrics.pixel.y) + metrics.gap.y + 1.2F * gutter.y;
    draw_sources({ .min = { box.min.x, bar + gutter.y }, .max = { split - 0.5F * gutter.x, box.max.y } });
    draw_settings({ .min = { split + 0.5F * gutter.x, bar + gutter.y }, .max = box.max });
    draw_take({ .min = box.min, .max = { box.max.x, bar } });
}

void CaptureView::press(const Kinesis::AABB2D& box, const std::string& content, const std::string& part,
    bool lit, std::function<void(CaptureView&)> act)
{
    const auto metrics = View::Metrics::of(m_surface);
    const uint32_t face = Pastelle::framed(m_surface, box, lit ? m_look.chosen : m_look.control, lit ? m_look.chosen : m_look.edge, k_radius);
    m_elements.push_back(face);
    m_surface.layer().set_interactive(face, true);

    const float inset = std::max(0.5F * (box.width() - metrics.width_of(content)), 0.0F);
    View::label(m_surface, metrics, m_elements,
        { .min = { box.min.x + inset, box.min.y }, .max = box.max }, content, lit ? m_look.on_chosen : m_look.text);

    m_surface.ctx().on_press(face, IO::MouseButtons::Left,
        [weak = weak_from_this(), act = std::move(act)](uint32_t, glm::vec2) {
            if (const auto self = weak.lock()) {
                act(*self);
                self->m_dirty = true;
            }
        });
    if (!part.empty()) {
        m_parts.add(part, box);
    }
}

void CaptureView::draw_sources(const Kinesis::AABB2D& box)
{
    const auto metrics = View::Metrics::of(m_surface);
    const glm::vec2 pixel = metrics.pixel;
    const glm::vec2 gutter = k_gutter * pixel;
    const float row = metrics.row + 8.0F * pixel.y;

    framed(m_surface, m_elements, box, k_clear, m_look.edge);

    const float top = box.max.y - gutter.y;
    const float open_wide = 1.6F * row * pixel.x / pixel.y;
    const float again_wide = open_wide;
    const Kinesis::AABB2D open_box { .min = { box.max.x - gutter.x - open_wide, top - row },
        .max = { box.max.x - gutter.x, top } };
    const Kinesis::AABB2D again_box { .min = { open_box.min.x - 0.6F * gutter.x - again_wide, top - row },
        .max = { open_box.min.x - 0.6F * gutter.x, top } };

    View::label(m_surface, metrics, m_elements,
        { .min = { box.min.x + gutter.x, top - row }, .max = { again_box.min.x, top } }, "Source", m_look.heading);
    press(again_box, "", "refresh", false, [](CaptureView&) { });
    press(open_box, "", "open file", false, [](CaptureView& self) { self.m_subject->choose_file(); });
    if (auto* atlas = Portal::Text::TypeFaceFoundry::instance().get_default_glyph_atlas()) {
        constexpr uint32_t k_refresh = 0xF000;
        constexpr uint32_t k_folder = 0xF001;
        const uint32_t side = atlas->ascender();
        if (!atlas->has_glyph(k_refresh)) {
            atlas->add_glyph(Portal::Text::glyph_from_outlines(
                                 { Portal::Text::k_turn_shape, Portal::Text::k_turn_head_shape }, side),
                k_refresh);
        }
        if (!atlas->has_glyph(k_folder)) {
            atlas->add_glyph(Portal::Text::glyph_from_outlines({ Portal::Text::k_folder_shape }, side), k_folder);
        }
        for (const auto& [place, codepoint] : { std::pair { again_box, k_refresh }, std::pair { open_box, k_folder } }) {
            if (const auto id = Pastelle::place_glyph(m_surface, place, codepoint, m_look.text)) {
                m_elements.push_back(*id);
            }
        }
    }

    Kinesis::AABB2D list { .min = { box.min.x + 0.6F * gutter.x, box.min.y + 0.6F * gutter.y },
        .max = { box.max.x - 0.6F * gutter.x, top - row - gutter.y } };

    const std::weak_ptr<CaptureView> weak = weak_from_this();
    const auto wheel = [weak](uint32_t, glm::vec2, double, double dy) {
        if (const auto self = weak.lock()) {
            self->scroll(dy > 0.0 ? -1 : 1);
        }
    };
    const uint32_t catcher = m_surface.layer().add(Forma::Element {}.with_name("capture_sources").with_bounds(list)).id();
    m_elements.push_back(catcher);
    m_surface.ctx().on_scroll(catcher, wheel);

    if (m_lines.empty()) {
        m_scrollbar.hide(m_surface);
        View::label(m_surface, metrics, m_elements,
            { .min = { list.min.x + gutter.x, list.max.y - row }, .max = list.max },
            "Nothing to capture. Add a buffer, then refresh.", m_look.faded);
        return;
    }

    m_fit = static_cast<size_t>(std::max(std::floor(list.height() / row), 1.0F));
    m_first = std::min(m_first, m_lines.size() > m_fit ? m_lines.size() - m_fit : size_t { 0 });
    const size_t end = std::min(m_first + m_fit, m_lines.size());
    const bool over = m_lines.size() > m_fit;
    const float bar = 8.0F * metrics.pixel.x;
    const Kinesis::AABB2D track { .min = { list.max.x - bar, list.max.y - row * static_cast<float>(m_fit) },
        .max = { list.max.x, list.max.y } };
    if (over) {
        list.max.x -= bar + 2.0F * metrics.pixel.x;
    }

    const auto line_top = [&](size_t i) { return list.max.y - row * static_cast<float>(i - m_first); };
    const auto& chosen = m_subject->source();
    const auto is_chosen = [&](size_t source) { return chosen && *chosen == m_sources[source]; };

    for (size_t i = m_first; i < end;) {
        if (!m_lines[i].source) {
            ++i;
            continue;
        }
        const size_t source = *m_lines[i].source;
        size_t last = i + 1;
        while (last < end && m_lines[last].source == source) {
            ++last;
        }
        const Kinesis::AABB2D group { .min = { list.min.x, line_top(last) + 2.0F * pixel.y },
            .max = { list.max.x, line_top(i) - 2.0F * pixel.y } };
        const uint32_t face = framed(m_surface, m_elements, group,
            is_chosen(source) ? m_look.chosen_wash : k_clear, is_chosen(source) ? m_look.chosen_edge : k_clear);
        m_surface.layer().set_interactive(face, true);
        m_surface.ctx().on_press(face, IO::MouseButtons::Left, [weak, picked = m_sources[source]](uint32_t, glm::vec2) {
            if (const auto self = weak.lock()) {
                self->m_subject->use(picked);
                self->m_dirty = true;
            }
        });
        m_surface.ctx().on_scroll(face, wheel);
        m_parts.add(std::format("source {}", source), group);
        i = last;
    }

    const float trunk_x = list.min.x + (k_gutter + k_node) * pixel.x;
    const float branch_x = trunk_x + k_branch_step * pixel.x;
    const auto middle = [&](size_t i) { return line_top(i) - 0.5F * row; };

    std::vector<float> trunk;
    std::vector<float> branches;
    std::vector<std::pair<glm::vec2, glm::vec4>> nodes;

    for (size_t i = m_first; i < end; ++i) {
        const Line& line = m_lines[i];
        const float y = middle(i);

        if (!line.source) {
            View::label(m_surface, metrics, m_elements,
                { .min = { list.min.x + 0.4F * gutter.x, line_top(i) - row }, .max = { list.max.x, line_top(i) } },
                line.name, m_look.faded);
            continue;
        }

        const float x = line.branch ? branch_x : trunk_x;
        const glm::vec4 color = line.head ? (is_chosen(*line.source) ? m_look.chosen : m_look.faded)
            : line.branch                 ? m_look.branch
                                          : m_look.heading;
        nodes.emplace_back(glm::vec2 { x, y }, color);

        if (!line.head && i > m_first && m_lines[i - 1].source == line.source) {
            const Line& above = m_lines[i - 1];
            const glm::vec2 from { above.branch ? branch_x : trunk_x, middle(i - 1) };
            const glm::vec2 to { x, y };
            if (line.branch && !above.branch) {
                bend(branches, from, to, m_look.branch);
            } else {
                segment(line.branch ? branches : trunk, from, to, color);
            }
        }

        const float role_x = branch_x + 12.0F * pixel.x;
        float name_x = trunk_x + 12.0F * pixel.x;
        if (!line.head) {
            View::label(m_surface, metrics, m_elements,
                { .min = { role_x, line_top(i) - row }, .max = { list.max.x, line_top(i) } }, line.role, m_look.faded);
            name_x = role_x + metrics.width_of("default") + 4.0F * pixel.x;
        }
        const float role_wide = line.head && !line.role.empty() ? metrics.width_of(line.role) + gutter.x : 0.0F;
        const float set_wide = line.set.empty() ? 0.0F : metrics.width_of(line.set) + gutter.x;
        View::label(m_surface, metrics, m_elements,
            { .min = { name_x, line_top(i) - row }, .max = { list.max.x - role_wide - set_wide, line_top(i) } },
            line.name, m_look.text);
        if (set_wide > 0.0F) {
            View::label(m_surface, metrics, m_elements,
                { .min = { list.max.x - role_wide - set_wide, line_top(i) - row }, .max = { list.max.x - role_wide, line_top(i) } },
                line.set, m_look.chosen);
        }
        if (role_wide > 0.0F) {
            View::label(m_surface, metrics, m_elements,
                { .min = { list.max.x - role_wide, line_top(i) - row }, .max = { list.max.x, line_top(i) } },
                line.role, m_look.faded);
        }
    }

    const auto draw = [&](Forma::Mapped<std::vector<float>>& into, std::vector<float> segments) {
        into = Forma::create_element<std::vector<float>>(
            m_surface, Forma::Geometry::tinted_lines(k_line_thickness), std::move(segments), Topology::LINE_LIST);
        m_surface.layer().set_interactive(into.element.id, false);
        m_elements.push_back(into.element.id);
    };
    draw(m_trunk, std::move(trunk));
    draw(m_branches, std::move(branches));

    for (const auto& [at, color] : nodes) {
        m_elements.push_back(Pastelle::disc(m_surface, at, k_node, color));
    }

    if (over) {
        m_scrollbar.place(m_surface, track, m_first, m_lines.size(), m_fit, [weak](size_t first) {
            if (const auto self = weak.lock(); self && self->m_first != first) {
                self->m_first = first;
                self->m_dirty = true;
            }
        });
        m_parts.add("scrollbar", track);
    } else {
        m_scrollbar.hide(m_surface);
    }
}

void CaptureView::number(Kinesis::AABB2D box, const std::string& name, double value, double step, bool scales,
    std::function<void(CaptureSubject&, double)> set)
{
    const auto metrics = View::Metrics::of(m_surface);
    const glm::vec2 gap = metrics.gap;
    const float row = metrics.row + 8.0F * metrics.pixel.y;

    View::label(m_surface, metrics, m_elements,
        { .min = { box.min.x, box.max.y - row }, .max = box.max }, name, m_look.faded);

    const float top = box.max.y - row;
    const float side = metrics.width_of("x 2") + 8.0F * metrics.pixel.x;
    const std::string shown = std::format("{:g}", value);
    const float buttons = scales ? 4.0F : 2.0F;
    const Kinesis::AABB2D face { .min = { box.min.x, top - row },
        .max = { box.max.x - buttons * (side + gap.x), top } };

    const std::weak_ptr<CaptureView> weak = weak_from_this();
    const auto change = [weak, set](double next) {
        if (const auto self = weak.lock()) {
            set(*self->m_subject, next);
            self->m_dirty = true;
        }
    };
    const uint32_t id = enter(face, shown, [weak, change](const std::string& text) {
        double next {};
        const auto [end, failed] = std::from_chars(text.data(), text.data() + text.size(), next);
        if (failed == std::errc {} && end == text.data() + text.size()) {
            change(next);
        } else if (const auto self = weak.lock()) {
            self->m_dirty = true;
        }
    });
    m_surface.ctx().on_scroll(id, [change, value, step](uint32_t, glm::vec2, double, double dy) {
        change(value + (dy > 0.0 ? step : -step));
    });

    float from = face.max.x + gap.x;
    const auto button = [&](const std::string& content, double next) {
        press({ .min = { from, top - row }, .max = { from + side, top } }, content, {}, false,
            [set, next](CaptureView& self) { set(*self.m_subject, next); });
        from += side + gap.x;
    };
    if (scales) {
        button("/ 2", value / 2.0);
    }
    button("-", value - step);
    button("+", value + step);
    if (scales) {
        button("x 2", value * 2.0);
    }
}

void CaptureView::draw_settings(const Kinesis::AABB2D& box)
{
    const auto metrics = View::Metrics::of(m_surface);
    const glm::vec2 gutter = k_gutter * metrics.pixel;
    const glm::vec2 gap = metrics.gap;
    const float row = metrics.row + 8.0F * metrics.pixel.y;

    framed(m_surface, m_elements, box, k_clear, m_look.edge);

    const float left = box.min.x + gutter.x;
    const float right = box.max.x - gutter.x;
    float top = box.max.y - gutter.y;
    const auto take = [&](float tall, float after) {
        const Kinesis::AABB2D out { .min = { left, top - tall }, .max = { right, top } };
        top -= tall + after;
        return out;
    };
    const auto cell = [&](const Kinesis::AABB2D& line, size_t index, size_t count) {
        const float wide = (line.width() - gap.x * static_cast<float>(count - 1)) / static_cast<float>(count);
        const float from = line.min.x + (wide + gap.x) * static_cast<float>(index);
        return Kinesis::AABB2D { .min = { from, line.min.y }, .max = { from + wide, line.max.y } };
    };

    View::label(m_surface, metrics, m_elements, take(row, gap.y), "Open file", m_look.heading);
    {
        const auto line = take(row, gap.y);
        const bool times = m_subject->of_file;
        press(cell(line, 0, 2), "seconds", "file seconds", !times, [](CaptureView& self) { self.m_subject->of_file = false; });
        press(cell(line, 1, 2), "x file length", "file length", times, [](CaptureView& self) { self.m_subject->of_file = true; });
        number(take(2.0F * row, gap.y), times ? "extent, times its length, 0 for all" : "extent, in seconds, 0 for all",
            m_subject->extent, times ? 0.25 : 1.0, true,
            [](CaptureSubject& subject, double value) { subject.extent = std::clamp(value, 0.0, 1.0e6); });
        const auto cuts = take(row, gap.y);
        const bool cut = m_subject->truncate;
        press(cell(cuts, 0, 2), "cut", "file cut", cut, [](CaptureView& self) { self.m_subject->truncate = true; });
        press(cell(cuts, 1, 2), "refuse", "file refuse", !cut, [](CaptureView& self) { self.m_subject->truncate = false; });
        const std::string unit = times ? "x its length" : "s";
        View::label(m_surface, metrics, m_elements, take(row, gap.y),
            m_subject->extent <= 0.0 ? "all of a file is loaded"
                                     : std::format("{:g} {} at most, {}", m_subject->extent, unit,
                                           cut ? "a longer file is cut" : "a longer file is refused"),
            m_look.faded);
        top -= 0.5F * gutter.y;
    }

    if (!m_subject->source()) {
        View::label(m_surface, metrics, m_elements, take(row, gap.y), "Choose a source to set", m_look.faded);
        View::label(m_surface, metrics, m_elements, take(row, gap.y), "how it is captured.", m_look.faded);
        return;
    }
    const CaptureSource chosen = *m_subject->source();
    const auto head = std::ranges::find_if(m_lines, [this, &chosen](const Line& line) {
        return line.head && line.source && m_sources[*line.source] == chosen;
    });
    if (head != m_lines.end()) {
        View::label(m_surface, metrics, m_elements, take(row, gap.y),
            head->role.empty() ? head->name : std::format("{}, {}", head->name, head->role), m_look.text);
        top -= 0.5F * gutter.y;
    }

    auto& settings = m_subject->recipe(chosen).settings;
    const Mode mode = settings.get_mode();

    View::label(m_surface, metrics, m_elements, take(row, gap.y), "Mode", m_look.heading);
    size_t current = 0;
    for (size_t i = 0; i < k_modes.size(); i += 2) {
        const auto line = take(row, gap.y);
        for (size_t j = i; j < i + 2; ++j) {
            const auto [offered, name] = k_modes[j];
            if (offered == mode) {
                current = j;
            }
            press(cell(line, j - i, 2), std::string(name), std::format("mode {}", j), offered == mode,
                [offered, chosen](CaptureView& self) { self.m_subject->set_mode(chosen, offered); });
        }
    }
    View::label(m_surface, metrics, m_elements, take(row, gap.y), std::string(k_mode_says[current]), m_look.faded);

    switch (mode) {
    case Mode::ACCUMULATE:
        number(take(2.0F * row, gap.y), "blocks", settings.get_cycle_count(), 1.0, true,
            [chosen](CaptureSubject& subject, double value) {
                subject.recipe(chosen).settings.for_cycles(static_cast<uint32_t>(std::clamp(value, 2.0, 1.0e6)));
            });
        break;
    case Mode::WINDOWED:
        number(take(2.0F * row, gap.y), "window, in samples", settings.get_window_size(), 1.0, true,
            [chosen](CaptureSubject& subject, double value) {
                auto& held = subject.recipe(chosen).settings;
                held.with_window(static_cast<uint32_t>(std::clamp(value, 1.0, 1.0e7)), held.get_overlap_ratio());
            });
        number(take(2.0F * row, gap.y), "overlap, 0 to 1", settings.get_overlap_ratio(), 0.05, false,
            [chosen](CaptureSubject& subject, double value) {
                auto& held = subject.recipe(chosen).settings;
                held.with_window(held.get_window_size(), static_cast<float>(std::clamp(value, 0.0, 1.0)));
            });
        break;
    case Mode::CIRCULAR:
        number(take(2.0F * row, gap.y), "kept, in samples", settings.get_circular_size(), 1.0, true,
            [chosen](CaptureSubject& subject, double value) {
                subject.recipe(chosen).settings.as_circular(static_cast<uint32_t>(std::clamp(value, 1.0, 1.0e7)));
            });
        break;
    default:
        break;
    }

    top -= 0.5F * gutter.y;
    View::label(m_surface, metrics, m_elements, take(row, gap.y), "Processing", m_look.heading);
    const auto line = take(row, gap.y);
    const Processing processing = settings.get_processing_control();
    size_t doing = 0;
    for (size_t i = 0; i < k_processing.size(); ++i) {
        const auto [offered, name] = k_processing[i];
        if (offered == processing) {
            doing = i;
        }
        press(cell(line, i, k_processing.size()), std::string(name), std::format("processing {}", i), offered == processing,
            [offered, chosen](CaptureView& self) { self.m_subject->recipe(chosen).settings.set_processing_control(offered); });
    }
    View::label(m_surface, metrics, m_elements, take(row, gap.y), std::string(k_processing_says[doing]), m_look.faded);

    top -= 0.5F * gutter.y;
    View::label(m_surface, metrics, m_elements, take(row, gap.y), "Tag", m_look.heading);
    const auto field = take(row, gap.y);
    static_cast<void>(enter(field, settings.get_tag(), [weak = weak_from_this(), chosen](const std::string& text) {
        if (const auto self = weak.lock()) {
            self->m_subject->recipe(chosen).settings.with_tag(text);
            self->m_dirty = true;
        }
    }));
    m_parts.add("tag", field);
}

std::string CaptureView::source_name(const CaptureSource& source) const
{
    for (const auto& line : m_lines) {
        if (line.head && line.source && m_sources[*line.source] == source) {
            return line.role.empty() ? line.name : std::format("{}, {}", line.name, line.role);
        }
    }
    return "no source";
}

std::string CaptureView::take_status() const
{
    if (m_subject->recording()) {
        const auto pieces = m_subject->pieces();
        const auto* source = m_subject->source() ? &*m_subject->source() : nullptr;
        const bool each = source && m_subject->recipe(*source).each_delivery;
        return each ? std::format("recording  {:.1f} s  {} pieces", m_subject->elapsed(), pieces)
                    : std::format("recording  {:.1f} s", m_subject->elapsed());
    }
    if (const auto& taken = m_subject->taken(); !taken.empty()) {
        uint64_t frames = 0;
        for (const auto& stream : taken) {
            frames += stream->get_num_frames();
        }
        const double seconds = static_cast<double>(frames) / std::max<double>(taken.front()->get_sample_rate(), 1.0);
        return taken.size() == 1 ? std::format("held: {:.2f} s", seconds)
                                 : std::format("held: {} pieces, {:.2f} s in all", taken.size(), seconds);
    }
    if (!m_subject->problem().empty()) {
        return m_subject->problem();
    }
    const auto& chosen = m_subject->source();
    if (!chosen) {
        return "choose a source";
    }
    return std::holds_alternative<std::shared_ptr<Kakshya::DynamicSoundStream>>(*chosen)
        ? std::format("{}: add it as it is, or record", source_name(*chosen))
        : std::format("{}: record to have something to add", source_name(*chosen));
}

void CaptureView::draw_take(const Kinesis::AABB2D& box)
{
    const auto metrics = View::Metrics::of(m_surface);
    const glm::vec2 gutter = k_gutter * metrics.pixel;
    const glm::vec2 gap = metrics.gap;
    const float row = metrics.row + 8.0F * metrics.pixel.y;

    framed(m_surface, m_elements, box, k_clear, m_look.edge);

    const float top = box.max.y - 0.6F * gutter.y;
    float at = box.min.x + gutter.x;
    const auto next = [&](float wide) {
        const Kinesis::AABB2D out { .min = { at, top - row }, .max = { at + wide, top } };
        at += wide + gap.x;
        return out;
    };
    const auto wide_of = [&](const std::string& text) { return metrics.width_of(text) + gutter.x; };

    const bool running = m_subject->recording();
    press(next(wide_of("record")), running ? "stop" : "record", "record", running, [](CaptureView& self) {
        if (self.m_subject->recording()) {
            self.m_subject->stop();
        } else {
            static_cast<void>(self.m_subject->record());
        }
    });

    if (const auto& chosen = m_subject->source(); chosen && !running) {
        const CaptureSource source = *chosen;
        const auto& recipe = m_subject->recipe(source);
        at += gutter.x;
        press(next(wide_of("one take")), "one take", "take whole", !recipe.each_delivery,
            [source](CaptureView& self) { self.m_subject->recipe(source).each_delivery = false; });
        press(next(wide_of("each delivery")), "each delivery", "take each", recipe.each_delivery,
            [source](CaptureView& self) { self.m_subject->recipe(source).each_delivery = true; });

        at += gutter.x;
        const double seconds = recipe.seconds;
        press(next(wide_of("/ 2")), "/ 2", {}, false, [source](CaptureView& self) {
            auto& held = self.m_subject->recipe(source).seconds;
            held = std::max(held / 2.0, 0.5);
        });
        const std::string length = std::format("stop at {:g} s", seconds);
        View::label(m_surface, metrics, m_elements, next(wide_of(length)), length, m_look.faded);
        press(next(wide_of("x 2")), "x 2", {}, false, [source](CaptureView& self) {
            auto& held = self.m_subject->recipe(source).seconds;
            held = std::min(held * 2.0, 3600.0);
        });
    }

    const float lower = top - row - gap.y;
    float from = box.max.x - gutter.x;
    const auto& picked = m_subject->source();
    const bool held = !m_subject->taken().empty();
    const bool as_it_is = !held && picked
        && std::holds_alternative<std::shared_ptr<Kakshya::DynamicSoundStream>>(*picked);
    if (!running && (held || as_it_is)) {
        const auto place = [&](const std::string& name) {
            const float wide = wide_of(name);
            const Kinesis::AABB2D out { .min = { from - wide, lower - row }, .max = { from, lower } };
            from -= wide + gap.x;
            return out;
        };
        if (held) {
            press(place("discard"), "discard", "discard", false, [](CaptureView& self) { self.m_subject->discard(); });
        }
        for (auto it = m_destinations.rbegin(); it != m_destinations.rend(); ++it) {
            press(place(it->name), it->name, it->name, true, [run = it->run](CaptureView& self) {
                if (self.m_subject->taken().empty() && !self.m_subject->take_source()) {
                    return;
                }
                if (run) {
                    run();
                }
                self.m_subject->discard();
            });
        }
    }

    m_status_box = { .min = { box.min.x + gutter.x, lower - row }, .max = { from, lower } };
    m_said = take_status();
    m_status = View::label(m_surface, metrics, m_elements, m_status_box, m_said,
        running ? m_look.chosen : m_look.faded);
}

uint32_t CaptureView::enter(const Kinesis::AABB2D& well, const std::string& text,
    std::function<void(const std::string&)> done)
{
    const auto metrics = View::Metrics::of(m_surface);
    framed(m_surface, m_elements, well, m_look.well, m_look.edge);

    const float inset = 8.0F * metrics.pixel.x;
    const Kinesis::AABB2D line {
        .min = { well.min.x + inset, well.center().y - 0.5F * metrics.line },
        .max = { well.max.x - inset, well.center().y + 0.5F * metrics.line }
    };
    auto params = std::make_shared<Portal::Text::PressParams>();
    params->color = m_look.text;
    params->background = glm::vec4(0.0F);
    params->render_bounds = glm::uvec2(glm::max((line.max - line.min) / metrics.pixel, glm::vec2(1.0F)) + 0.5F);

    const auto commit = [text, done = std::move(done)](const std::string& now) {
        if (now != text) {
            done(now);
        }
    };
    Forma::TextField field;
    field.single_line()
        .on_commit(commit)
        .on_cancel([weak = weak_from_this()] {
            if (const auto self = weak.lock()) {
                self->m_dirty = true;
            }
        })
        .place(Forma::slice(m_surface), m_surface, line, params, text);

    m_surface.ctx().on_focus_lost(field.element_id, [commit, state = field.state](uint32_t) {
        commit(state->value.text);
    });
    m_elements.push_back(field.element_id);
    return field.element_id;
}

void CaptureView::scroll(int by)
{
    const size_t next = Kinesis::scroll_first(m_first, by, m_lines.size(), m_fit);
    if (next != m_first) {
        m_first = next;
        m_dirty = true;
    }
}

void CaptureView::follow()
{
    if (!m_built) {
        return;
    }
    const bool changed = m_subject->follow();
    if (std::exchange(m_dirty, false) || changed) {
        build(m_box);
        return;
    }
    if (m_subject->recording()) {
        if (const std::string now = take_status(); now != m_said) {
            m_said = now;
            View::relabel(m_surface, View::Metrics::of(m_surface), m_status, m_status_box, now);
        }
    }
}

std::optional<Kinesis::AABB2D> CaptureView::area(std::string_view part) const
{
    return m_parts.at(part);
}

void CaptureView::clear()
{
    wipe();
    m_scrollbar.remove(m_surface);
    if (const auto ground = std::exchange(m_ground, std::nullopt)) {
        Forma::destroy(m_surface, *ground);
    }
}

void CaptureView::wipe()
{
    m_surface.destroy(m_elements);
    m_parts.clear();
    m_built = false;
}

// =============================================================================
// Window
// =============================================================================

struct CaptureWindow::State {
    Forma::Surface surface;
    std::shared_ptr<CaptureSubject> subject;
    std::shared_ptr<CaptureView> view;
    glm::uvec2 built {};
    uint32_t anchor {};

    void tick()
    {
        const auto extent = surface.extent();
        if (!surface.is_open() || extent.x == 0 || extent.y == 0) {
            return;
        }
        if (extent != built) {
            built = extent;
            const glm::vec2 margin = 2.0F * k_gutter / glm::vec2(extent);
            view->build({ .min = glm::vec2(-1.0F) + margin, .max = glm::vec2(1.0F) - margin });
        }
        view->follow();
    }
};

CaptureWindow::CaptureWindow(const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<IO::IOManager>& io_manager,
    std::vector<ConfigAction> destinations,
    const std::string& title)
{
    static uint64_t next {};
    const uint64_t number = next++;
    auto surface = Forma::create_surface(
        Core::WindowCreateInfo { .title = number ? std::format("{} ({})", title, number + 1) : title, .width = 1080, .height = 960 },
        std::format("capture_view_{}", number));
    auto subject = std::make_shared<CaptureSubject>(scheduler, buffer_manager, io_manager);
    m_state = std::make_shared<State>(State {
        .surface = surface, .subject = subject, .view = std::make_shared<CaptureView>(surface, subject, std::move(destinations)) });
    m_state->anchor = m_state->surface.each_frame("capture_window", [weak = std::weak_ptr<State>(m_state)] {
        if (const auto state = weak.lock()) {
            state->tick();
        }
    });
}

CaptureWindow::~CaptureWindow()
{
    if (Forma::is_initialized()) {
        m_state->surface.request_close();
    }
}

const std::shared_ptr<CaptureSubject>& CaptureWindow::subject() const
{
    return m_state->subject;
}

bool CaptureWindow::open() const
{
    return m_state->surface.is_open();
}

} // namespace MayaFlux::Yantra::Common
