#include "ConfigView.hpp"

#include "View.hpp"

#include "MayaFlux/Kinesis/Viewport/ScrollState.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Paper.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Shapes.hpp"
#include "MayaFlux/Portal/Forma/Primitives/FormFactory.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Grips.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Prompt.hpp"

namespace MayaFlux::Yantra::Common {

namespace Forma = Portal::Forma;

namespace {

    /**
     * The names of the prompts that are open, for every ConfigView. A prompt is a window titled by the value's name
     * and Forma refuses a title in use, so a value that is asked for twice is asked for once. The prompt calls back
     * once, on the event thread, which is where it is opened from.
     */
    std::set<std::string>& asking()
    {
        static std::set<std::string> open;
        return open;
    }

    constexpr float k_grip_rows = 3.0F;
    constexpr size_t k_long_text = 40;
    constexpr float k_stage_rows = 9.0F;
    constexpr size_t k_note_rows = 8;

    const ControlType* names_of(const Accessor& value)
    {
        const ControlType* type = value.facets.get<ControlType>();
        return type && !type->names.empty() ? type : nullptr;
    }

    bool scrubbed(const Accessor& value)
    {
        return value.writable() && !value.as<bool>() && !names_of(value) && value.number().has_value();
    }

    bool is_on(const Accessor& value)
    {
        return value.number().value_or(value.text() == "true" ? 1.0 : 0.0) != 0.0;
    }

    /** A tick box at the left of a line, square on screen. */
    Forma::Mapped<bool> tick_at(Forma::Surface& surface, std::vector<uint32_t>& owned,
        const Kinesis::AABB2D& line, const View::Metrics& metrics,
        const Portal::Forma::Pastelle::Palette& look, bool on)
    {
        const float tall = line.height() * 0.8F;
        const float wide = tall * metrics.pixel.x / metrics.pixel.y;
        const float low = line.min.y + 0.5F * (line.height() - tall);
        const Kinesis::AABB2D box { .min = { line.min.x, low }, .max = { line.min.x + wide, low + tall } };
        auto form = Forma::Geometry::tick_box(box, glm::vec3(look.well), glm::vec3(look.faded), glm::vec3(look.chosen));
        auto made = Forma::create_element<bool>(surface, std::move(form.geometry), on, form.topology);
        surface.layer().set_interactive(made.element.id, false);
        owned.push_back(made.element.id);
        return made;
    }

    /** What a value holds, saying how many for a long list. The label cuts it to its box. */
    std::string brief(const Accessor& value)
    {
        const std::string text = Forma::shown_text(value);
        const auto gaps = static_cast<size_t>(std::ranges::count(text, ' '));
        if (text.size() > k_long_text && gaps > 0) {
            return std::format("[{} values]", gaps + 1);
        }
        return text;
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
        for (const auto& action : tree.actions) {
            out.push_back({ .path = prefix + "do " + action.name, .name = action.name, .action = &action, .depth = depth });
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

const AccessorTree* ConfigView::tree_of(std::string_view path) const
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
    return at;
}

std::optional<ControlRange> ConfigView::range_of(const std::string& path) const
{
    const Accessor* value = find(path);
    const ControlRange* declared = value ? value->facets.get<ControlRange>() : nullptr;
    std::optional<double> low = declared ? std::optional<double> { declared->low } : std::nullopt;
    std::optional<double> high = declared ? std::optional<double> { declared->high } : std::nullopt;
    for (const auto& [name, ends] : m_ends) {
        if (name == path) {
            low = ends.low ? ends.low : low;
            high = ends.high ? ends.high : high;
        }
    }
    if (!low || !high || !(*high > *low)) {
        return std::nullopt;
    }
    return ControlRange { .low = *low, .high = *high };
}

void ConfigView::build(const Kinesis::AABB2D& box)
{
    m_box = box;
    const auto metrics = View::Metrics::of(m_surface);
    const float split = box.min.x + box.width() * m_list_share;
    std::vector<size_t> action_row(m_actions.size(), 0);
    size_t action_rows = m_actions.empty() ? 0 : 1;
    float reach = metrics.gap.x;
    for (size_t i = 0; i < m_actions.size(); ++i) {
        const float wide = metrics.width_of(m_actions[i].name);
        if (reach > metrics.gap.x && reach + wide > box.width()) {
            ++action_rows;
            reach = metrics.gap.x;
        }
        action_row[i] = action_rows - 1;
        reach += wide + metrics.gap.x;
    }
    const float action = static_cast<float>(action_rows) * (metrics.row + metrics.gap.y);
    m_list = { .min = { box.min.x + metrics.gap.x, box.min.y + metrics.gap.y },
        .max = { split - metrics.gap.x, box.max.y - metrics.gap.y - action } };
    m_stage = { .min = { split + metrics.gap.x, box.min.y + metrics.gap.y },
        .max = { box.max.x - metrics.gap.x, box.max.y - metrics.gap.y - action } };

    const glm::vec4 clear { 0.0F };
    m_frame.push_back(Portal::Forma::Pastelle::framed(m_surface, m_list, clear, m_look.edge, 5.0F));
    m_frame.push_back(Portal::Forma::Pastelle::framed(m_surface, m_stage, clear, m_look.edge, 5.0F));

    const std::weak_ptr<ConfigView> weak = weak_from_this();
    const float wide = std::max(metrics.gap.x, 4.0F * metrics.pixel.x);
    m_surface.drag_strip(m_strip_list,
        { .min = { split - wide, box.min.y }, .max = { split + wide, box.max.y } },
        [weak](glm::vec2 at) {
            if (const auto self = weak.lock()) {
                const auto& held = self->m_box;
                const float now = std::clamp((at.x - held.min.x) / std::max(held.width(), 1.0e-6F), 0.2F, 0.8F);
                if (now != self->m_list_share) {
                    self->m_list_share = now;
                    self->m_reflow = true;
                }
            }
        });
    const uint32_t wheel = m_surface.layer().add(Forma::Element {}.with_name("config_list").with_bounds(m_list)).id();
    m_frame.push_back(wheel);
    m_surface.ctx().on_scroll(wheel, [weak](uint32_t, glm::vec2, double, double dy) {
        if (const auto self = weak.lock()) {
            self->scroll(dy > 0.0 ? -1 : 1);
        }
    });

    m_frame_parts.clear();
    float at = box.min.x + metrics.gap.x;
    size_t on_row = 0;
    for (size_t i = 0; i < m_actions.size(); ++i) {
        const auto& one = m_actions[i];
        if (action_row[i] != on_row) {
            on_row = action_row[i];
            at = box.min.x + metrics.gap.x;
        }
        const float wide = metrics.width_of(one.name);
        const float top = box.max.y - metrics.gap.y - static_cast<float>(on_row) * (metrics.row + metrics.gap.y);
        const Kinesis::AABB2D place {
            .min = { at, top - metrics.row },
            .max = { at + wide, top }
        };
        View::button(m_surface, metrics, m_frame, place, one.name, one.run, one.on ? m_look.chosen_edge : m_look.control);
        m_frame_parts.add("action " + one.name, place);
        at += wide + metrics.gap.x;
    }

    build_list();
    build_stage();
}

void ConfigView::build_list()
{
    m_tip.hide(m_surface);
    m_surface.destroy(m_list_elements);
    m_rows.clear();
    m_frame_parts.erase_if([](const std::string& key) { return key == "up" || key == "down" || key == "scrollbar"; });

    const auto metrics = View::Metrics::of(m_surface);
    const float pitch = metrics.row + 3.0F * metrics.pixel.y;
    const auto all = lines();
    m_laid.clear();
    for (const auto& line : all) {
        m_laid.push_back(line.path);
    }

    std::vector<bool> is_value;
    is_value.reserve(all.size());
    for (const auto& line : all) {
        is_value.push_back(line.value != nullptr);
    }
    const std::vector<bool> striped = View::shaded_rows(is_value);

    const auto room = static_cast<size_t>(std::max(m_list.height() / pitch, 1.0F));
    const bool over = all.size() > room;
    m_fit = over ? std::max<size_t>(room - 1, 1) : room;
    m_first = std::min(m_first, over ? all.size() - m_fit : size_t { 0 });

    const std::weak_ptr<ConfigView> weak = weak_from_this();
    const float indent = 14.0F * metrics.pixel.x;
    const float values = m_list.min.x + m_list.width() * m_names_share;
    const float bar = 8.0F * metrics.pixel.x;
    const float right = over ? m_list.max.x - bar - 2.0F * metrics.pixel.x : m_list.max.x;
    for (size_t i = m_first; i < std::min(m_first + m_fit, all.size()); ++i) {
        const auto& line = all[i];
        const float top = m_list.max.y - pitch * static_cast<float>(i - m_first);
        const Kinesis::AABB2D place { .min = { m_list.min.x, top - metrics.row }, .max = { right, top } };

        Row row;
        row.path = line.path;
        row.box = place;
        const glm::vec4 stripe = glm::mix(m_look.ground, m_look.control, 0.55F);
        const uint32_t face = View::dress(m_surface, m_list_elements, place,
            striped[i] ? stripe : (line.value || line.action ? glm::vec4(0.0F) : m_look.control), 3.0F);
        row.highlight = View::dress(m_surface, m_list_elements, place, m_look.chosen_wash, 3.0F);
        m_surface.layer().set_visible(row.highlight, line.value && line.path == m_selected);
        m_surface.layer().set_interactive(face, true);

        Kinesis::AABB2D named { .min = { place.min.x + indent * static_cast<float>(line.depth), place.min.y }, .max = { values, place.max.y } };
        if (line.action) {
            named.max.x = std::min(named.min.x + metrics.width_of(line.name), right);
            View::dress(m_surface, m_list_elements, named, m_look.control, 3.0F);
        } else if (!line.value) {
            const float wide = metrics.row * metrics.pixel.x / metrics.pixel.y;
            View::glyph(m_surface, m_list_elements, { .min = named.min, .max = { named.min.x + wide, named.max.y } },
                line.open ? std::span<const glm::vec2>(k_down_shape) : std::span<const glm::vec2>(k_play_shape));
            named.min.x += wide;
        }
        View::label(m_surface, metrics, m_list_elements, named, line.name);
        if (line.value && line.value->as<bool>()) {
            row.shown = brief(*line.value);
            row.tick = tick_at(m_surface, m_list_elements,
                { .min = { values, place.min.y }, .max = { place.max.x, place.max.y } }, metrics, m_look, is_on(*line.value));
        } else if (line.value) {
            row.shown = brief(*line.value);
            const auto made = View::label(m_surface, metrics, m_list_elements,
                { .min = { values, place.min.y }, .max = { place.max.x, place.max.y } }, row.shown);
            row.element = made.element;
            row.text = made.id;
        }

        if (const auto* note = line.value ? line.value->facets.get<ConfigNote>() : nullptr) {
            m_surface.ctx().on_enter(face, [weak, place, text = note->text](uint32_t) {
                if (const auto self = weak.lock()) {
                    self->m_tip.show(self->m_surface, View::Metrics::of(self->m_surface), place, self->m_box, text);
                }
            });
            m_surface.ctx().on_leave(face, [weak](uint32_t) {
                if (const auto self = weak.lock()) {
                    self->m_tip.hide(self->m_surface);
                }
            });
        }

        const bool header = !line.value && !line.action;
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
        m_scrollbar.hide(m_surface);
        return;
    }
    const Kinesis::AABB2D track { .min = { m_list.max.x - bar, m_list.max.y - pitch * static_cast<float>(m_fit) },
        .max = { m_list.max.x, m_list.max.y } };
    m_scrollbar.place(m_surface, track, m_first, all.size(), m_fit, [weak](size_t first) {
        if (const auto self = weak.lock(); self && self->m_first != first) {
            self->m_first = first;
            self->m_relist = true;
        }
    });
    m_frame_parts.add("scrollbar", track);
    const float wide = 2.0F * metrics.row * metrics.pixel.x / metrics.pixel.y;
    const auto arrow = [this, &metrics, &weak, wide](float from, const std::string& part, std::span<const glm::vec2> shape, int by) {
        const Kinesis::AABB2D place { .min = { from, m_list.min.y }, .max = { from + wide, m_list.min.y + metrics.row } };
        View::button(m_surface, metrics, m_list_elements, place, "", [weak, by] {
            if (const auto self = weak.lock()) {
                self->scroll(by);
            }
        }, m_look.control);
        View::glyph(m_surface, m_list_elements, place, shape);
        m_frame_parts.add(part, place);
    };
    arrow(m_list.min.x, "up", k_up_shape, -static_cast<int>(m_fit));
    arrow(m_list.min.x + wide + metrics.gap.x, "down", k_down_shape, static_cast<int>(m_fit));
    View::label(m_surface, metrics, m_list_elements,
        { .min = { m_list.min.x + 2.0F * (wide + metrics.gap.x), m_list.min.y }, .max = { m_list.max.x, m_list.min.y + metrics.row } },
        std::format("{}-{} of {}", m_first + 1, std::min(m_first + m_fit, all.size()), all.size()));

    const float edge = m_list.min.x + m_list.width() * m_names_share;
    const float grab = 4.0F * metrics.pixel.x;
    m_surface.drag_strip(m_strip_names,
        { .min = { edge - grab, m_list.min.y }, .max = { edge + grab, m_list.max.y } },
        [weak](glm::vec2 at) {
            if (const auto self = weak.lock()) {
                const auto& list = self->m_list;
                const float now = std::clamp((at.x - list.min.x) / std::max(list.width(), 1.0e-6F), 0.2F, 0.85F);
                if (now != self->m_names_share) {
                    self->m_names_share = now;
                    self->m_relist = true;
                }
            }
        });
}

void ConfigView::build_stage()
{
    if (m_grip) {
        m_grip->close();
        m_grip.reset();
    }
    m_surface.destroy(m_stage_elements);
    m_stage_parts.clear();
    m_restage = false;

    const auto metrics = View::Metrics::of(m_surface);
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
        View::label(m_surface, metrics, m_stage_elements, line(metrics.row), "select a value");
        return;
    }
    View::label(m_surface, metrics, m_stage_elements, line(metrics.row), value->name);
    if (const auto* note = value->facets.get<ConfigNote>()) {
        const float rows = (top - m_stage.min.y) / (metrics.row + metrics.gap.y);
        const ControlType* choices = names_of(*value);
        const float reserve = choices && !choices->combines ? static_cast<float>(choices->names.size()) + 1.0F : k_stage_rows;
        const size_t room = rows > reserve ? static_cast<size_t>(rows - reserve) : 0;
        for (const auto& text : View::wrapped(metrics, note->text, right - left, std::min(room, k_note_rows))) {
            View::label(m_surface, metrics, m_stage_elements, line(metrics.row), text, m_look.faded);
        }
    }

    m_staged_text = value->text();
    if (!value->as<bool>()) {
        m_big_box = line(metrics.row);
        m_big = View::label(m_surface, metrics, m_stage_elements, m_big_box, brief(*value)).element;
    }

    const std::weak_ptr<ConfigView> weak = weak_from_this();
    const std::string path = m_selected;
    const auto button = [&](const std::string& part, const std::string& text, const Kinesis::AABB2D& place, bool lit,
                            std::function<void(ConfigView&)> act) {
        View::button(m_surface, metrics, m_stage_elements, place, text, [weak, act = std::move(act)] {
                if (const auto self = weak.lock()) {
                    act(*self);
                } }, lit ? m_look.chosen_wash : m_look.control);
        m_stage_parts.add("stage " + part, place);
    };
    const auto assign = [path](std::function<std::any(const Accessor&)> make) {
        return [path, make = std::move(make)](ConfigView& self) {
            if (const Accessor* held = self.find(path)) {
                self.m_values->enter(*held, make(*held));
            }
        };
    };

    if (!value->writable()) {
        View::label(m_surface, metrics, m_stage_elements, line(metrics.row), "read only");
        return;
    }

    if (value->as<bool>()) {
        const auto tick = tick_at(m_surface, m_stage_elements, line(2.0F * metrics.row), metrics, m_look, is_on(*value));
        const uint32_t id = tick.element.id;
        m_surface.layer().set_interactive(id, true);
        m_surface.ctx().on_press(id, IO::MouseButtons::Left, [weak, path](uint32_t, glm::vec2) {
            const auto self = weak.lock();
            if (const Accessor* held = self ? self->find(path) : nullptr) {
                self->m_values->enter(*held, held->decode(is_on(*held) ? "false" : "true"));
            }
        });
        if (tick.element.bounds_hint) {
            m_stage_parts.add("stage tick", *tick.element.bounds_hint);
        } else if (const auto* element = m_surface.layer().get(id); element && element->bounds_hint) {
            m_stage_parts.add("stage tick", *element->bounds_hint);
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
        const auto cells = [&](size_t count) {
            const Kinesis::AABB2D whole_line = line(metrics.row);
            const float wide = (whole_line.width() - metrics.gap.x * static_cast<float>(count - 1)) / static_cast<float>(count);
            return [whole_line, wide, gap = metrics.gap.x](size_t i) {
                const float from = whole_line.min.x + (wide + gap) * static_cast<float>(i);
                return Kinesis::AABB2D { .min = { from, whole_line.min.y }, .max = { from + wide, whole_line.max.y } };
            };
        };

        const auto range = range_of(path);
        const Held held = range ? m_held : Held::Scrub;
        const auto kinds = cells(3);
        const std::array<std::pair<std::string_view, Held>, 3> offered {
            { { "scrub", Held::Scrub }, { "fader", Held::Fader }, { "radial", Held::Radial } }
        };
        for (size_t i = 0; i < offered.size(); ++i) {
            const auto [name, kind] = offered[i];
            if (kind != Held::Scrub && !range) {
                continue;
            }
            button(std::string(name), std::string(name), kinds(i), held == kind, [kind](ConfigView& self) {
                self.m_held = kind;
                self.m_restage = true;
            });
        }

        const float row_pixels = std::round(metrics.row / metrics.pixel.y);
        const float tall = metrics.row * (k_grip_rows + 1.0F);
        const Kinesis::AABB2D room = line(tall);
        AccessorTree one { .name = held == Held::Scrub ? "drag" : std::format("{:.4g} to {:.4g}", range->low, range->high) };
        one.values.push_back(*value);
        if (range) {
            one.values.back().facets.set(*range);
        }
        if (const AccessorTree* from = tree_of(path)) {
            one.sources = from->sources;
        }
        Forma::PresentOptions shown;
        shown.area = room;
        shown.row_pixels = row_pixels;
        shown.indent_pixels = 0.0F;
        shown.label_share = 0.001F;
        shown.grips = [held](const Accessor&) -> std::vector<Forma::Grip> {
            if (held == Held::Fader) {
                return { Forma::fader_grip(k_grip_rows) };
            }
            if (held == Held::Radial) {
                return { Forma::radial_grip(k_grip_rows) };
            }
            return { Forma::scrub_grip(k_grip_rows) };
        };
        m_grip = Forma::present(std::move(one), m_surface, std::move(shown));
        if (m_grip) {
            if (const auto label = m_grip->row(m_grip->tree().values.front())) {
                m_surface.layer().set_visible(*label, false);
            }
        }
        const float header = row_pixels * metrics.pixel.y;
        m_stage_parts.add("stage grip",
            Kinesis::AABB2D { .min = { room.min.x, room.max.y - header * (k_grip_rows + 1.0F) }, .max = { room.max.x, room.max.y - header } });

        const auto ends = cells(3);
        const auto end_at = [path](bool high) {
            return [path, high](ConfigView& self) {
                const Accessor* target = self.find(path);
                const auto now = target ? target->number() : std::nullopt;
                if (!now) {
                    return;
                }
                auto found = std::ranges::find(self.m_ends, path, &std::pair<std::string, Ends>::first);
                if (found == self.m_ends.end()) {
                    found = self.m_ends.insert(self.m_ends.end(), { path, Ends {} });
                }
                (high ? found->second.high : found->second.low) = *now;
                self.m_restage = true;
            };
        };
        button("min", "min = this", ends(0), false, end_at(false));
        button("max", "max = this", ends(1), false, end_at(true));
        button("clear", "no range", ends(2), false, [path](ConfigView& self) {
            std::erase_if(self.m_ends, [&path](const auto& one) { return one.first == path; });
            self.m_restage = true;
        });

        const auto steps = cells(value->parsable() ? 4 : 3);
        const auto scaled = [path](double factor) {
            return [path, factor](ConfigView& self) {
                const Accessor* target = self.find(path);
                if (const auto now = target ? target->number() : std::nullopt) {
                    self.enter_number(path, *now * factor);
                }
            };
        };
        button("half", "/ 2", steps(0), false, scaled(0.5));
        button("double", "x 2", steps(1), false, scaled(2.0));
        button("reset", "reset", steps(2), false, [path, first = m_first_text](ConfigView& self) {
            if (const Accessor* target = self.find(path)) {
                self.m_values->enter(*target, target->decode(first));
            }
        });
        if (value->parsable()) {
            button("type", "type", steps(3), false, [path](ConfigView& self) { self.ask_text(path); });
        }
        return;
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
    const std::string name = value->name;
    if (!asking().insert(name).second) {
        return;
    }
    try {
        Forma::ask(name, value->text(), [weak, path, name](const std::optional<std::string>& text) {
            asking().erase(name);
            const auto self = weak.lock();
            const Accessor* held = self && text ? self->find(path) : nullptr;
            if (held) {
                self->m_values->enter(*held, held->decode(*text));
            }
        });
    } catch (...) {
        asking().erase(name);
        throw;
    }
}

void ConfigView::press_row(const std::string& path, bool header, glm::vec2 at)
{
    const auto all = lines();
    if (const auto acting = std::ranges::find(all, path, &Line::path); acting != all.end() && acting->action) {
        acting->action->run();
        return;
    }
    if (header) {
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
    m_values->enter(*value, Forma::scrub_value(*value, m_scrub->from, pixels));
}

void ConfigView::enter_number(const std::string& path, double number)
{
    const Accessor* value = find(path);
    if (!value) {
        return;
    }
    m_values->enter(*value, Forma::whole_aware_number(*value, number));
}

void ConfigView::scroll(int by)
{
    const size_t next = Kinesis::scroll_first(m_first, by, lines().size(), m_fit);
    if (next != m_first) {
        m_first = next;
        m_relist = true;
    }
}

void ConfigView::set_actions(std::vector<ConfigAction> actions)
{
    m_actions = std::move(actions);
    m_reflow = true;
}

void ConfigView::follow()
{
    if (m_frame.empty()) {
        return;
    }
    if (std::exchange(m_reflow, false)) {
        wipe();
        build(m_box);
        return;
    }
    m_values->update();

    const auto all = lines();
    const bool reshaped = !std::ranges::equal(all, m_laid, {}, &Line::path);
    if (std::exchange(m_relist, false) || reshaped) {
        build_list();
    }

    const auto metrics = View::Metrics::of(m_surface);
    for (auto& row : m_rows) {
        const Accessor* value = find(row.path);
        if (value && row.tick && row.tick->state->value != is_on(*value)) {
            row.tick->state->write(is_on(*value));
        }
        if (!value || row.text == 0) {
            continue;
        }
        const std::string now = brief(*value);
        if (now != row.shown) {
            row.shown = now;
            View::Label label { .element = row.element, .id = row.text };
            View::relabel(m_surface, metrics, label,
                { .min = { m_list.min.x + m_list.width() * m_names_share, row.box.min.y }, .max = row.box.max }, now);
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
            View::Label label { .element = m_big, .id = 0 };
            View::relabel(m_surface, metrics, label, m_big_box, brief(*chosen));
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
    if (const auto found = m_stage_parts.at(part)) {
        return found;
    }
    return m_frame_parts.at(part);
}

void ConfigView::clear()
{
    wipe();
    m_scrollbar.remove(m_surface);
    for (auto* strip : { &m_strip_list, &m_strip_names }) {
        if (const auto id = std::exchange(*strip, std::nullopt)) {
            Forma::destroy(m_surface, *id);
        }
    }
}

void ConfigView::wipe()
{
    if (m_grip) {
        m_grip->close();
        m_grip.reset();
    }
    m_tip.hide(m_surface);
    m_surface.destroy(m_stage_elements);
    m_surface.destroy(m_list_elements);
    m_surface.destroy(m_frame);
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

    void tick()
    {
        const auto extent = surface.extent();
        if (!surface.is_open() || extent.x == 0 || extent.y == 0) {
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
    const uint64_t number = next++;
    auto surface = Forma::create_surface(
        Core::WindowCreateInfo { .title = number ? std::format("{} ({})", title, number + 1) : title, .width = 900, .height = 560 },
        std::format("config_view_{}", number));
    m_state = std::make_shared<State>(State { .surface = surface,
        .view = std::make_shared<ConfigView>(surface, std::move(tree), std::move(actions)) });
    const auto look = Portal::Forma::Pastelle::make_palette();
    static_cast<void>(Portal::Forma::Pastelle::ground(m_state->surface,
        Portal::Forma::Pastelle::Paper { .base = look.ground, .shade = look.mottle, .thread = look.control }));
    m_state->anchor = m_state->surface.each_frame("config_window", [weak = std::weak_ptr<State>(m_state)] {
        if (const auto state = weak.lock()) {
            state->tick();
        }
    });
}

ConfigWindow::~ConfigWindow()
{
    if (Forma::is_initialized()) {
        m_state->surface.request_close();
    }
}

bool ConfigWindow::open() const
{
    return m_state->surface.is_open();
}

void ConfigWindow::set_actions(std::vector<ConfigAction> actions)
{
    m_state->view->set_actions(std::move(actions));
}

} // namespace MayaFlux::Yantra::Common
