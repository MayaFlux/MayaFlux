#include "Navigator.hpp"

#include "Geometry.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kinesis/Geometry2D.hpp"
#include "MayaFlux/Portal/Forma/Internal/Atelier.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    constexpr double k_grid_slack = 1.0e-9;

    void snap_start(Kinesis::ViewAxis& axis, double grid, double extent)
    {
        const double start = std::round(axis.visible.min / grid) * grid;
        axis.show({ .min = start, .max = start + extent });
    }

    void zoom_on_grid(Kinesis::ViewAxis& axis, double about, double factor, double smallest, double grid)
    {
        const double before = axis.visible.width();
        axis.zoom(about, factor, smallest);
        if (grid <= 0.0) {
            return;
        }
        const double cells = axis.visible.width() / grid;
        double extent = grid * (factor > 1.0 ? std::floor(cells + k_grid_slack) : std::ceil(cells - k_grid_slack));
        if (factor > 1.0 && extent >= before) {
            extent = before - grid;
        }
        extent = std::max<double>(extent, std::ceil(std::max<double>(smallest, grid) / grid - k_grid_slack) * grid);
        snap_start(axis, grid, extent);
    }

    [[nodiscard]] std::string stretch_text(const Kinesis::AABB1D& stretch)
    {
        return std::format("{:.6g} to {:.6g}", stretch.min, stretch.max);
    }

} // namespace

struct Navigator::State {
    State(Surface on, uint32_t navigated, const Kinesis::ViewAxis& x, const Kinesis::ViewAxis& y, const NavigatorOptions& given)
        : surface(std::move(on))
        , element(navigated)
        , across(x)
        , up(y)
        , options(given)
    {
    }

    Surface surface;
    uint32_t element;
    Kinesis::ViewAxis across;
    Kinesis::ViewAxis up;
    NavigatorOptions options;

    Mapped<Kinesis::AABB2D> outline;
    bool was_interactive { false };
    bool attached { true };

    std::optional<NavigatorSelection> selection;
    std::optional<glm::vec2> pressed;
    std::optional<glm::vec2> grabbed;

    std::vector<ViewFn> view_fns;
    std::vector<SelectFn> select_fns;
    std::vector<SelectFn> begin_fns;
    std::vector<SelectFn> end_fns;
    std::vector<std::function<void()>> detach_fns;

    void mark()
    {
        auto& layer = surface.layer();
        const uint32_t id = outline.element.id;
        if (!layer.get(id)) {
            return;
        }
        std::optional<Kinesis::AABB2D> area;
        if (selection) {
            const auto x = across.area(selection->across);
            const auto y = up.area(selection->up);
            if (x && y) {
                area = Kinesis::area_of(*x, *y);
            }
        }
        layer.set_visible(id, area.has_value());
        if (area) {
            outline.state->write(*area);
            outline.sync(&layer);
        }
    }

    void tell(const std::vector<SelectFn>& registered) const
    {
        const auto chosen = selection;
        const auto listeners = registered;
        for (const auto& fn : listeners) {
            fn(chosen);
        }
    }

    bool choose(const std::optional<NavigatorSelection>& chosen)
    {
        if (selection == chosen) {
            return false;
        }
        selection = chosen;
        mark();
        tell(select_fns);
        return true;
    }

    void stretch_to(glm::vec2 at)
    {
        if (*pressed == at && !selection) {
            return;
        }
        choose(NavigatorSelection {
            .across = across.between(pressed->x, at.x),
            .up = up.between(pressed->y, at.y),
        });
    }

    void viewed(const Kinesis::AABB1D& across_before, const Kinesis::AABB1D& up_before)
    {
        if (across.visible == across_before && up.visible == up_before) {
            return;
        }
        mark();
        const auto listeners = view_fns;
        for (const auto& fn : listeners) {
            fn(across, up);
        }
    }

    void zoom(glm::vec2 about, double steps, bool vertical)
    {
        const auto x = across.visible;
        const auto y = up.visible;
        const double factor = std::pow(options.zoom_step, steps);
        if (vertical) {
            zoom_on_grid(up, about.y, factor, options.smallest_up, options.grid_up);
        } else {
            zoom_on_grid(across, about.x, factor, options.smallest_across, options.grid_across);
        }
        viewed(x, y);
    }

    /**
     * One axis at a time: across, or up with Shift held. The grab point on it moves
     * on only once the view does, so small drags add up on a grid.
     */
    void pan(glm::vec2 to)
    {
        const auto x = across.visible;
        const auto y = up.visible;
        const auto drag = [](Kinesis::ViewAxis& axis, double from, double now, double grid) {
            const double extent = axis.visible.width();
            axis.pan(from, now);
            if (grid > 0.0) {
                snap_start(axis, grid, extent);
            }
        };
        const bool vertical = has_flag(surface.ctx().modifiers(), IO::Modifiers::Shift);
        if (vertical) {
            drag(up, grabbed->y, to.y, options.grid_up);
        } else {
            drag(across, grabbed->x, to.x, options.grid_across);
        }

        const glm::vec2 from = *grabbed;
        grabbed = glm::vec2(!vertical && across.visible == x ? from.x : to.x, vertical && up.visible == y ? from.y : to.y);
        viewed(x, y);
    }
};

Navigator Navigator::attach(
    Surface& surface,
    uint32_t element,
    const Kinesis::ViewAxis& across,
    const Kinesis::ViewAxis& up,
    const NavigatorOptions& options)
{
    auto& layer = surface.layer();
    const auto* navigated = layer.get(element);
    if (!navigated) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "Navigator: the surface has no element {}", element);
    }
    if (!(options.zoom_step > 1.0)) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "Navigator: zoom_step {} is not above 1", options.zoom_step);
    }

    auto state = std::make_shared<State>(surface, element, across, up, options);
    state->was_interactive = navigated->interactive;
    layer.set_interactive(element, true);

    state->outline = internal::atelier().create_element<Kinesis::AABB2D>(
        surface,
        [color = options.color, thickness = options.thickness](Kinesis::AABB2D area, std::vector<uint8_t>& out, Element&) {
            Geometry::write_verts(out, Kinesis::rect_outline(area, color, thickness));
        },
        Kinesis::AABB2D { .min = glm::vec2(0.F), .max = glm::vec2(0.F) },
        Graphics::PrimitiveTopology::LINE_LIST);
    const uint32_t outline = state->outline.element.id;
    layer.set_interactive(outline, false);
    layer.set_visible(outline, false);
    layer.relate(element, outline);

    const std::weak_ptr<State> weak = state;
    auto& ctx = surface.ctx();
    const auto listen = [&ctx, &weak, element](Core::WindowEventType type, std::optional<IO::MouseButtons> button,
                            void (*act)(State&, const Core::WindowEvent&, glm::vec2)) {
        Vruta::WindowEventFilter filter;
        filter.event_type = type;
        filter.button = button;
        ctx.subscribe(element, filter, [weak, act](uint32_t, const Core::WindowEvent& event, glm::vec2 at) {
            if (const auto self = weak.lock(); self && self->attached) {
                act(*self, event, at);
            }
        });
    };

    using Type = Core::WindowEventType;
    listen(Type::MOUSE_BUTTON_PRESSED, options.select_button, [](State& self, const Core::WindowEvent&, glm::vec2 at) {
        self.pressed = at;
    });
    listen(Type::MOUSE_BUTTON_PRESSED, IO::MouseButtons::Middle, [](State& self, const Core::WindowEvent&, glm::vec2 at) {
        self.grabbed = at;
    });

    const auto dragging = [weak](std::optional<glm::vec2> State::* held, void (*act)(State&, glm::vec2)) {
        return [weak, held, act](uint32_t, glm::vec2 at) {
            if (const auto self = weak.lock(); self && self->attached && (*self).*held) {
                act(*self, at);
            }
        };
    };
    ctx.subscribe_drag(element, options.select_button,
        dragging(&State::pressed, [](State& self, glm::vec2 at) { self.stretch_to(at); }),
        dragging(&State::pressed, [](State& self, glm::vec2) {
            self.choose(std::nullopt);
            self.tell(self.begin_fns);
        }),
        dragging(&State::pressed, [](State& self, glm::vec2 at) {
            self.stretch_to(at);
            self.pressed.reset();
            self.tell(self.end_fns);
        }));
    ctx.subscribe_drag(element, IO::MouseButtons::Middle,
        dragging(&State::grabbed, [](State& self, glm::vec2 at) { self.pan(at); }),
        {},
        dragging(&State::grabbed, [](State& self, glm::vec2) { self.grabbed.reset(); }));
    listen(Type::MOUSE_SCROLLED, std::nullopt, [](State& self, const Core::WindowEvent& event, glm::vec2 at) {
        const auto* scroll = std::get_if<Core::WindowEvent::ScrollData>(&event.data);
        if (!scroll) {
            return;
        }
        const double steps = scroll->y_offset != 0.0 ? scroll->y_offset : scroll->x_offset;
        if (steps != 0.0) {
            self.zoom(at, steps, has_flag(self.surface.ctx().modifiers(), IO::Modifiers::Shift));
        }
    });

    Navigator out;
    out.m_state = std::move(state);
    return out;
}

void Navigator::place(const Kinesis::ViewAxis& across, const Kinesis::ViewAxis& up)
{
    if (!*this) {
        return;
    }
    m_state->across = across;
    m_state->up = up;
    m_state->mark();
}

void Navigator::on_view(ViewFn fn)
{
    if (m_state && fn) {
        m_state->view_fns.push_back(std::move(fn));
    }
}

void Navigator::on_select(SelectFn changed, SelectFn begin, SelectFn end)
{
    if (!m_state) {
        return;
    }
    if (changed) {
        m_state->select_fns.push_back(std::move(changed));
    }
    if (begin) {
        m_state->begin_fns.push_back(std::move(begin));
    }
    if (end) {
        m_state->end_fns.push_back(std::move(end));
    }
}

void Navigator::on_detach(std::function<void()> fn)
{
    if (m_state && fn) {
        m_state->detach_fns.push_back(std::move(fn));
    }
}

Kinesis::ViewAxis Navigator::across() const
{
    return m_state ? m_state->across : Kinesis::ViewAxis {};
}

Kinesis::ViewAxis Navigator::up() const
{
    return m_state ? m_state->up : Kinesis::ViewAxis {};
}

std::optional<NavigatorSelection> Navigator::selection() const
{
    return m_state ? m_state->selection : std::nullopt;
}

void Navigator::select(const std::optional<NavigatorSelection>& chosen)
{
    if (*this && m_state->choose(chosen)) {
        m_state->tell(m_state->end_fns);
    }
}

void Navigator::show(const Kinesis::AABB1D& across, const Kinesis::AABB1D& up)
{
    if (!*this) {
        return;
    }
    const auto x = m_state->across.visible;
    const auto y = m_state->up.visible;
    m_state->across.show(across);
    m_state->up.show(up);
    if (const double grid = m_state->options.grid_across; grid > 0.0) {
        snap_start(m_state->across, grid, std::round(m_state->across.visible.width() / grid) * grid);
    }
    if (const double grid = m_state->options.grid_up; grid > 0.0) {
        snap_start(m_state->up, grid, std::round(m_state->up.visible.width() / grid) * grid);
    }
    m_state->viewed(x, y);
}

void Navigator::reset_view()
{
    if (!*this) {
        return;
    }
    const auto x = m_state->across.visible;
    const auto y = m_state->up.visible;
    m_state->across.reset();
    m_state->up.reset();
    m_state->viewed(x, y);
}

std::vector<EntrySpec> Navigator::entries() const
{
    const std::weak_ptr<State> weak = m_state;
    const auto row = [&weak](std::string label, std::string (*read)(const State&)) {
        return EntrySpec {
            .label = std::move(label),
            .reader = [weak, read] {
                const auto self = weak.lock();
                return self ? read(*self) : std::string {};
            },
        };
    };
    return {
        row("across", [](const State& self) { return stretch_text(self.across.visible); }),
        row("up", [](const State& self) { return stretch_text(self.up.visible); }),
        row("selection", [](const State& self) {
            return self.selection
                ? stretch_text(self.selection->across) + " by " + stretch_text(self.selection->up)
                : std::string("none");
        }),
    };
}

uint32_t Navigator::overlay_id() const noexcept
{
    return *this ? m_state->outline.element.id : 0;
}

void Navigator::detach()
{
    if (!*this) {
        return;
    }
    auto& self = *m_state;
    self.attached = false;

    auto& layer = self.surface.layer();
    layer.set_interactive(self.element, self.was_interactive);
    const uint32_t outline = self.outline.element.id;
    internal::atelier().bridge().unbind({ layer.weak_from_this(), outline });
    layer.remove(outline);

    const auto listeners = std::move(self.detach_fns);
    for (const auto& fn : listeners) {
        fn();
    }
    self.view_fns.clear();
    self.select_fns.clear();
    self.begin_fns.clear();
    self.end_fns.clear();
}

Navigator::operator bool() const noexcept
{
    return m_state && m_state->attached;
}

} // namespace MayaFlux::Portal::Forma
