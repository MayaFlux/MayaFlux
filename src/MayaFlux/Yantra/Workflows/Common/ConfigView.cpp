#include "ConfigView.hpp"

#include "AudioPlayer.hpp"

#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Prompt.hpp"

namespace MayaFlux::Yantra::Common {

namespace Forma = Portal::Forma;

namespace {

    constexpr float k_list_share = 0.55F;
    constexpr double k_step_share = 0.004;
    constexpr size_t k_row_text = 22;
    constexpr size_t k_stage_text = 40;

    bool whole(const Accessor& value)
    {
        const auto is = [&value](auto sample) { return value.type == std::type_index(typeid(decltype(sample))); };
        return is(int {}) || is(unsigned {}) || is(long {}) || is(static_cast<unsigned long>(0))
            || is(static_cast<long long>(0)) || is(static_cast<unsigned long long>(0))
            || is(uint8_t {}) || is(uint16_t {}) || is(int8_t {}) || is(int16_t {});
    }

    bool unsigned_whole(const Accessor& value)
    {
        const auto is = [&value](auto sample) { return value.type == std::type_index(typeid(decltype(sample))); };
        return is(unsigned {}) || is(static_cast<unsigned long>(0)) || is(static_cast<unsigned long long>(0))
            || is(uint8_t {}) || is(uint16_t {});
    }

    const ControlType* names_of(const Accessor& value)
    {
        const ControlType* type = value.facets.get<ControlType>();
        return type && !type->names.empty() ? type : nullptr;
    }

    bool scrubbed(const Accessor& value)
    {
        return value.writable() && !value.as<bool>() && !names_of(value) && value.number().has_value();
    }

    /** What a value holds, in at most @p most characters. A long list says how long. */
    std::string brief(const Accessor& value, size_t most)
    {
        const std::string text = value.text();
        if (text.size() <= most) {
            return text;
        }
        const auto commas = static_cast<size_t>(std::ranges::count(text, ','));
        if (commas > 0) {
            return std::format("[{} values]", commas + 1);
        }
        return text.substr(0, most - 2) + "..";
    }

} // namespace

ConfigView::ConfigView(Forma::Surface surface, AccessorTree tree, std::vector<ConfigAction> actions)
    : m_surface(std::move(surface))
    , m_values(Forma::bridge().mirror(std::move(tree)))
    , m_actions(std::move(actions))
{
    m_values->tree().refresh();
}

std::vector<ConfigView::Line> ConfigView::lines() const
{
    std::vector<Line> out;
    const auto walk = [this, &out](auto&& self, const AccessorTree& tree, const std::string& prefix, uint32_t depth) -> void {
        for (const auto& value : tree.values) {
            out.push_back({ .path = prefix + value.name, .name = value.name, .value = &value, .depth = depth });
        }
        for (size_t i = 0; i < tree.trees.size(); ++i) {
            const auto& subtree = tree.trees[i];
            const std::string path = prefix + subtree.name;
            const bool open = std::ranges::find(m_folded, path) == m_folded.end()
                && ((depth == 0 && i == 0) || std::ranges::find(m_unfolded, path) != m_unfolded.end());
            out.push_back({ .path = path, .name = subtree.name, .depth = depth, .open = open });
            if (open) {
                self(self, subtree, path + "/", depth + 1);
            }
        }
    };
    walk(walk, m_values->tree(), "", 0);
    return out;
}

const Accessor* ConfigView::find(std::string_view path) const
{
    const AccessorTree* at = &m_values->tree();
    for (auto slash = path.find('/'); slash != std::string_view::npos; slash = path.find('/')) {
        const auto found = std::ranges::find(at->trees, path.substr(0, slash), &AccessorTree::name);
        if (found == at->trees.end()) {
            return nullptr;
        }
        at = &*found;
        path.remove_prefix(slash + 1);
    }
    const auto found = std::ranges::find(at->values, path, &Accessor::name);
    return found == at->values.end() ? nullptr : &*found;
}

void ConfigView::drop(std::vector<uint32_t>& owned)
{
    for (const uint32_t id : owned) {
        Forma::destroy(m_surface, id);
    }
    owned.clear();
}

void ConfigView::build(const Kinesis::AABB2D& box)
{
    m_box = box;
    const auto metrics = AudioPlayer::Metrics::of(m_surface);
    const float split = box.min.x + box.width() * k_list_share;
    const float action = m_actions.empty() ? 0.0F : metrics.row + metrics.gap.y;
    m_list = { .min = { box.min.x + metrics.gap.x, box.min.y + metrics.gap.y },
        .max = { split - metrics.gap.x, box.max.y - metrics.gap.y } };
    m_stage = { .min = { split + metrics.gap.x, box.min.y + metrics.gap.y + action },
        .max = { box.max.x - metrics.gap.x, box.max.y - metrics.gap.y } };

    AudioPlayer::dress(m_surface, m_frame, box, k_ground, 6.0F);
    AudioPlayer::dress(m_surface, m_frame, m_list, k_panel, 4.0F);
    AudioPlayer::dress(m_surface, m_frame, m_stage, k_lane, 4.0F);

    const std::weak_ptr<ConfigView> weak = weak_from_this();
    const uint32_t wheel = m_surface.layer().add(Forma::Element {}.with_name("config_list").with_bounds(m_list)).id();
    m_frame.push_back(wheel);
    m_surface.ctx().on_scroll(wheel, [weak](uint32_t, glm::vec2, double, double dy) {
        if (const auto self = weak.lock()) {
            self->scroll(dy > 0.0 ? -1 : 1);
        }
    });

    m_frame_parts.clear();
    float at = m_stage.min.x;
    for (const auto& one : m_actions) {
        const float wide = metrics.width_of(one.name);
        const Kinesis::AABB2D place {
            .min = { at, box.min.y + metrics.gap.y },
            .max = { at + wide, box.min.y + metrics.gap.y + metrics.row }
        };
        AudioPlayer::button(m_surface, metrics, m_frame, place, one.name, one.run, k_fill);
        m_frame_parts.emplace_back("action " + one.name, place);
        at += wide + metrics.gap.x;
    }

    build_list();
    build_stage();
}

void ConfigView::build_list()
{
    drop(m_list_elements);
    m_rows.clear();
    std::erase_if(m_frame_parts, [](const auto& part) { return part.first == "up" || part.first == "down"; });

    const auto metrics = AudioPlayer::Metrics::of(m_surface);
    const float pitch = metrics.row + 3.0F * metrics.pixel.y;
    const auto all = lines();
    m_laid.clear();
    for (const auto& line : all) {
        m_laid.push_back(line.path);
    }

    const auto room = static_cast<size_t>(std::max(m_list.height() / pitch, 1.0F));
    const bool over = all.size() > room;
    m_fit = over ? std::max<size_t>(room - 1, 1) : room;
    m_first = std::min(m_first, over ? all.size() - m_fit : size_t { 0 });

    const std::weak_ptr<ConfigView> weak = weak_from_this();
    const float indent = 14.0F * metrics.pixel.x;
    const float values = m_list.min.x + m_list.width() * 0.56F;
    for (size_t i = m_first; i < std::min(m_first + m_fit, all.size()); ++i) {
        const auto& line = all[i];
        const float top = m_list.max.y - pitch * static_cast<float>(i - m_first);
        const Kinesis::AABB2D place { .min = { m_list.min.x, top - metrics.row }, .max = { m_list.max.x, top } };

        Row row;
        row.path = line.path;
        row.box = place;
        const uint32_t face = AudioPlayer::dress(m_surface, m_list_elements, place, line.value ? k_panel : k_button, 3.0F);
        row.highlight = AudioPlayer::dress(m_surface, m_list_elements, place, k_fill, 3.0F);
        m_surface.layer().set_visible(row.highlight, line.value && line.path == m_selected);
        m_surface.layer().set_interactive(face, true);

        const Kinesis::AABB2D named { .min = { place.min.x + indent * static_cast<float>(line.depth), place.min.y }, .max = { values, place.max.y } };
        AudioPlayer::label(m_surface, metrics, m_list_elements, named,
            line.value ? line.name : std::format("{} {}", line.open ? "-" : "+", line.name));
        if (line.value) {
            row.shown = brief(*line.value, k_row_text);
            const auto made = AudioPlayer::label(m_surface, metrics, m_list_elements,
                { .min = { values, place.min.y }, .max = { place.max.x, place.max.y } }, row.shown);
            row.element = made.element;
            row.text = made.id;
        }

        const bool header = !line.value;
        m_surface.ctx().on_press(face, IO::MouseButtons::Left, [weak, path = line.path, header](uint32_t, glm::vec2 at) {
            if (const auto self = weak.lock()) {
                self->press_row(path, header, at);
            }
        });
        m_surface.ctx().on_drag(face, IO::MouseButtons::Left, [weak](uint32_t, glm::vec2 at) {
            if (const auto self = weak.lock()) {
                self->scrub(at);
            }
        });
        m_surface.ctx().on_scroll(face, [weak](uint32_t, glm::vec2, double, double dy) {
            if (const auto self = weak.lock()) {
                self->scroll(dy > 0.0 ? -1 : 1);
            }
        });
        m_rows.push_back(std::move(row));
    }

    if (!over) {
        return;
    }
    const float wide = 2.0F * metrics.row * metrics.pixel.x / metrics.pixel.y;
    const auto arrow = [this, &metrics, &weak, wide](float from, const std::string& part, std::span<const glm::vec2> shape, int by) {
        const Kinesis::AABB2D place { .min = { from, m_list.min.y }, .max = { from + wide, m_list.min.y + metrics.row } };
        AudioPlayer::button(m_surface, metrics, m_list_elements, place, "", [weak, by] {
            if (const auto self = weak.lock()) {
                self->scroll(by);
            }
        });
        AudioPlayer::glyph(m_surface, m_list_elements, place, shape);
        m_frame_parts.emplace_back(part, place);
    };
    arrow(m_list.min.x, "up", k_up_shape, -static_cast<int>(m_fit));
    arrow(m_list.min.x + wide + metrics.gap.x, "down", k_down_shape, static_cast<int>(m_fit));
    AudioPlayer::label(m_surface, metrics, m_list_elements,
        { .min = { m_list.min.x + 2.0F * (wide + metrics.gap.x), m_list.min.y }, .max = { m_list.max.x, m_list.min.y + metrics.row } },
        std::format("{}-{} of {}", m_first + 1, std::min(m_first + m_fit, all.size()), all.size()));
}

void ConfigView::build_stage()
{
    drop(m_stage_elements);
    m_stage_parts.clear();
    m_restage = false;

    const auto metrics = AudioPlayer::Metrics::of(m_surface);
    const Accessor* value = find(m_selected);
    const float left = m_stage.min.x + metrics.gap.x;
    const float right = m_stage.max.x - metrics.gap.x;
    float top = m_stage.max.y - metrics.gap.y;
    const auto line = [&](float tall) {
        const Kinesis::AABB2D place { .min = { left, top - tall }, .max = { right, top } };
        top -= tall + metrics.gap.y;
        return place;
    };

    if (!value) {
        AudioPlayer::label(m_surface, metrics, m_stage_elements, line(metrics.row), "select a value");
        return;
    }
    AudioPlayer::label(m_surface, metrics, m_stage_elements, line(metrics.row), value->name);

    m_staged_text = value->text();
    m_big_box = line(metrics.row);
    m_big = AudioPlayer::label(m_surface, metrics, m_stage_elements, m_big_box, brief(*value, k_stage_text)).element;

    const std::weak_ptr<ConfigView> weak = weak_from_this();
    const std::string path = m_selected;
    const auto button = [&](const std::string& part, const std::string& text, const Kinesis::AABB2D& place, bool lit,
                            std::function<void(ConfigView&)> act) {
        AudioPlayer::button(m_surface, metrics, m_stage_elements, place, text,
            [weak, act = std::move(act)] {
                if (const auto self = weak.lock()) {
                    act(*self);
                }
            },
            lit ? k_on : k_button);
        m_stage_parts.emplace_back("stage " + part, place);
    };
    const auto assign = [path](std::function<std::any(const Accessor&)> make) {
        return [path, make = std::move(make)](ConfigView& self) {
            if (const Accessor* held = self.find(path)) {
                self.m_values->enter(*held, make(*held));
            }
        };
    };

    if (!value->writable()) {
        AudioPlayer::label(m_surface, metrics, m_stage_elements, line(metrics.row), "read only");
        return;
    }

    if (value->as<bool>()) {
        const bool on = value->number().value_or(value->text() == "true" ? 1.0 : 0.0) != 0.0;
        for (const bool state : { true, false }) {
            const std::string name = state ? "on" : "off";
            button(name, name, line(1.5F * metrics.row), on == state,
                assign([name = std::string(state ? "true" : "false")](const Accessor& held) { return held.decode(name); }));
        }
        return;
    }

    if (const ControlType* type = names_of(*value); type && !type->combines) {
        const auto now = value->number();
        for (size_t i = 0; i < type->names.size() && top - metrics.row > m_stage.min.y; ++i) {
            const std::string name(type->names[i]);
            const double number = i < type->values.size() ? type->values[i] : static_cast<double>(i);
            button(name, name, line(metrics.row), now == number,
                assign([number](const Accessor& held) { return held.from_number(number); }));
        }
        return;
    }

    if (scrubbed(*value)) {
        const Kinesis::AABB2D pad = line(4.0F * metrics.row);
        const uint32_t face = AudioPlayer::dress(m_surface, m_stage_elements, pad, k_button, 6.0F);
        m_surface.layer().set_interactive(face, true);
        AudioPlayer::label(m_surface, metrics, m_stage_elements, pad, "<  drag  >");
        m_surface.ctx().on_press(face, IO::MouseButtons::Left, [weak, path](uint32_t, glm::vec2 at) {
            if (const auto self = weak.lock()) {
                self->begin_scrub(path, at);
            }
        });
        m_surface.ctx().on_drag(face, IO::MouseButtons::Left, [weak](uint32_t, glm::vec2 at) {
            if (const auto self = weak.lock()) {
                self->scrub(at);
            }
        });
        m_stage_parts.emplace_back("stage scrub", pad);

        const Kinesis::AABB2D steps = line(metrics.row);
        const float third = (steps.width() - 2.0F * metrics.gap.x) / 3.0F;
        const auto cell = [&steps, &metrics, third](int i) {
            const float from = steps.min.x + (third + metrics.gap.x) * static_cast<float>(i);
            return Kinesis::AABB2D { .min = { from, steps.min.y }, .max = { from + third, steps.max.y } };
        };
        const auto scaled = [path](double factor) {
            return [path, factor](ConfigView& self) {
                const Accessor* held = self.find(path);
                if (const auto now = held ? held->number() : std::nullopt) {
                    self.enter_number(path, *now * factor);
                }
            };
        };
        button("half", "/ 2", cell(0), false, scaled(0.5));
        button("double", "x 2", cell(1), false, scaled(2.0));
        button("reset", "reset", cell(2), false, [path, first = m_first_text](ConfigView& self) {
            if (const Accessor* held = self.find(path)) {
                self.m_values->enter(*held, held->decode(first));
            }
        });
    }

    if (value->parsable()) {
        button("type", "type", line(metrics.row), false, [path](ConfigView& self) { self.ask_text(path); });
    }
}

void ConfigView::ask_text(const std::string& path)
{
    const Accessor* value = find(path);
    if (!value) {
        return;
    }
    const std::weak_ptr<ConfigView> weak = weak_from_this();
    Forma::ask(value->name, value->text(), [weak, path](const std::optional<std::string>& text) {
        const auto self = weak.lock();
        const Accessor* held = self && text ? self->find(path) : nullptr;
        if (held) {
            self->m_values->enter(*held, held->decode(*text));
        }
    });
}

void ConfigView::press_row(const std::string& path, bool header, glm::vec2 at)
{
    if (header) {
        const auto all = lines();
        const auto found = std::ranges::find(all, path, &Line::path);
        if (found == all.end()) {
            return;
        }
        std::erase(m_folded, path);
        std::erase(m_unfolded, path);
        (found->open ? m_folded : m_unfolded).push_back(path);
        m_relist = true;
        return;
    }

    select(path);
    if (const Accessor* value = find(path)) {
        if (value->as<bool>() && value->writable()) {
            m_values->enter(*value, value->decode(value->text() == "true" ? "false" : "true"));
            return;
        }
    }
    begin_scrub(path, at);
}

void ConfigView::select(std::string_view value)
{
    std::string path(value);
    if (!find(path)) {
        const auto all = lines();
        const auto found = std::ranges::find_if(all, [value](const Line& line) { return line.value && line.name == value; });
        if (found == all.end()) {
            return;
        }
        path = found->path;
    }
    if (path != m_selected) {
        m_selected = path;
        m_first_text = find(path)->text();
        m_restage = true;
        for (const auto& row : m_rows) {
            m_surface.layer().set_visible(row.highlight, row.path == m_selected);
        }
    }
}

void ConfigView::begin_scrub(const std::string& path, glm::vec2 at)
{
    m_scrub.reset();
    const Accessor* value = find(path);
    if (value && scrubbed(*value)) {
        m_scrub = Scrub { .path = path, .from = value->number().value_or(0.0), .x = at.x };
    }
}

/** A pixel moves it by a share of what it held when taken, so large and small values both answer. */
void ConfigView::scrub(glm::vec2 at)
{
    if (!m_scrub) {
        return;
    }
    const Accessor* value = find(m_scrub->path);
    if (!value) {
        return;
    }
    const double pixels = (at.x - m_scrub->x) * 0.5 * static_cast<double>(m_surface.extent().x);
    const double step = std::max(std::abs(m_scrub->from), whole(*value) ? 25.0 : 1.0) * k_step_share;
    enter_number(m_scrub->path, m_scrub->from + pixels * step);
}

void ConfigView::enter_number(const std::string& path, double number)
{
    const Accessor* value = find(path);
    if (!value) {
        return;
    }
    if (whole(*value)) {
        number = std::round(number);
    }
    if (unsigned_whole(*value)) {
        number = std::max(number, 0.0);
    }
    m_values->enter(*value, value->from_number(number));
}

void ConfigView::scroll(int by)
{
    const auto count = static_cast<int64_t>(lines().size());
    const auto most = std::max<int64_t>(count - static_cast<int64_t>(m_fit), 0);
    const auto next = static_cast<size_t>(std::clamp<int64_t>(static_cast<int64_t>(m_first) + by, 0, most));
    if (next != m_first) {
        m_first = next;
        m_relist = true;
    }
}

void ConfigView::follow()
{
    if (m_frame.empty()) {
        return;
    }
    m_values->update();

    const auto all = lines();
    const bool reshaped = !std::ranges::equal(all, m_laid, {}, &Line::path);
    if (std::exchange(m_relist, false) || reshaped) {
        build_list();
    }

    const auto metrics = AudioPlayer::Metrics::of(m_surface);
    for (auto& row : m_rows) {
        const Accessor* value = find(row.path);
        if (!value || row.text == 0) {
            continue;
        }
        const std::string now = brief(*value, k_row_text);
        if (now != row.shown) {
            row.shown = now;
            AudioPlayer::Label label { .element = row.element, .id = row.text };
            AudioPlayer::relabel(m_surface, metrics, label,
                { .min = { m_list.min.x + m_list.width() * 0.56F, row.box.min.y }, .max = row.box.max }, now);
            row.element = label.element;
        }
    }

    const Accessor* chosen = find(m_selected);
    if (m_restage || reshaped) {
        build_stage();
    } else if (chosen && chosen->text() != m_staged_text) {
        if (chosen->as<bool>() || names_of(*chosen)) {
            build_stage();
        } else {
            m_staged_text = chosen->text();
            AudioPlayer::Label label { .element = m_big, .id = 0 };
            AudioPlayer::relabel(m_surface, metrics, label, m_big_box, brief(*chosen, k_stage_text));
            m_big = label.element;
        }
    }
}

std::optional<Kinesis::AABB2D> ConfigView::area(std::string_view part) const
{
    if (part.starts_with("row ")) {
        const auto name = part.substr(4);
        for (const auto& row : m_rows) {
            const auto slash = row.path.rfind('/');
            if (row.path == name || std::string_view(row.path).substr(slash == std::string::npos ? 0 : slash + 1) == name) {
                return row.box;
            }
        }
        return std::nullopt;
    }
    for (const auto* parts : { &m_stage_parts, &m_frame_parts }) {
        for (const auto& [name, box] : *parts) {
            if (name == part) {
                return box;
            }
        }
    }
    return std::nullopt;
}

void ConfigView::clear()
{
    drop(m_stage_elements);
    drop(m_list_elements);
    drop(m_frame);
    m_rows.clear();
    m_stage_parts.clear();
    m_frame_parts.clear();
}

// =============================================================================
// Window
// =============================================================================

struct ConfigWindow::State {
    Forma::Surface surface;
    std::shared_ptr<ConfigView> view;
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
            view->clear();
            const glm::vec2 margin = 12.0F / glm::vec2(extent);
            view->build({ .min = glm::vec2(-1.0F) + margin, .max = glm::vec2(1.0F) - margin });
        }
        view->follow();
    }
};

ConfigWindow::ConfigWindow(AccessorTree tree, std::vector<ConfigAction> actions, const std::string& title)
{
    static uint64_t next {};
    auto surface = Forma::create_surface(Core::WindowCreateInfo { .title = title, .width = 900, .height = 560 },
        std::format("config_view_{}", next++));
    m_state = std::make_shared<State>(State { .surface = surface,
        .view = std::make_shared<ConfigView>(surface, std::move(tree), std::move(actions)) });
    m_state->anchor = m_state->surface.layer().add(Forma::Element {}.with_name("config_window").non_interactive()).id();
    Forma::bridge().spawn_sync(m_state->surface.layer(), m_state->anchor,
        [weak = std::weak_ptr<State>(m_state)] {
            if (const auto state = weak.lock()) {
                state->tick();
            }
        });
}

ConfigWindow::~ConfigWindow()
{
    if (Forma::is_initialized() && m_state->open()) {
        m_state->surface.window()->request_close();
    }
}

bool ConfigWindow::open() const
{
    return m_state->open();
}

} // namespace MayaFlux::Yantra::Common
