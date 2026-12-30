#include "Grips.hpp"

#include "Dropdown.hpp"
#include "FormFactory.hpp"
#include "Geometry.hpp"
#include "Navigator.hpp"
#include "TextField.hpp"

#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Palette.hpp"

#include "MayaFlux/Transitive/Facet/ControlValue.hpp"

#include "MayaFlux/Portal/Forma/Context.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Layer.hpp"

namespace MayaFlux::Portal::Forma {

const Facet<const void*>& positions_along()
{
    static const Facet<const void*> key;
    return key;
}

namespace {

    /** A box to build in before the layout gives the real one. */
    Kinesis::AABB2D first_box(Presented& view)
    {
        const auto extent = view.surface().extent();
        const float height = view.row_pixels() * 2.F / static_cast<float>(std::max(extent.y, 1U));
        return { .min = { 0.F, -height }, .max = { 0.5F, 0.F } };
    }

    Claim one_row(const Presented& view)
    {
        return { .pixels = { 0.F, view.row_pixels() }, .share = { 1.F, 0.F } };
    }

    constexpr double k_scrub_share = 0.004;
    constexpr double k_whole_floor = 25.0;
    constexpr float k_pi = 3.14159265F;

    constexpr size_t k_lines = 8;
    constexpr size_t k_cell_rows = 64;
    constexpr float k_column_pixels = 2.F;
    constexpr float k_bar_pixels = 4.F; ///< From one bar to the next for each value to have its own
    constexpr uint32_t k_read_every = 30;
    constexpr uint32_t k_read_live = 2;

    using Lines = std::vector<std::vector<double>>;

    /** What a drawing holds: its lines, where each lies along x, and what is shown of it. */
    struct Shape {
        Lines values;
        Lines along; ///< One for each line, empty to place it by index
        Kinesis::AABB2D box {};
        Kinesis::AABB1D shown {};
        glm::vec2 pixel {};
        size_t own {}; ///< Lines of its own, before those laid over it
        std::optional<ControlRange> range; ///< Of its own lines, which are bars from zero on this scale then
    };

    double position_of(const Shape& shape, size_t line, size_t index)
    {
        const bool placed = line < shape.along.size() && index < shape.along[line].size();
        return placed ? shape.along[line][index] : static_cast<double>(index);
    }

    /** The whole stretch along x the lines of a shape cover. */
    Kinesis::AABB1D extent_of(const Shape& shape)
    {
        double low = 0.0;
        double high = 1.0;
        bool any = false;
        for (size_t line = 0; line < shape.values.size(); ++line) {
            if (shape.values[line].empty())
                continue;
            const double first = position_of(shape, line, 0);
            const double last = position_of(shape, line, shape.values[line].size() - 1);
            low = any ? std::min({ low, first, last }) : std::min(first, last);
            high = any ? std::max({ high, first, last }) : std::max(first, last);
            any = true;
        }
        return { .min = low, .max = high > low ? high : low + 1.0 };
    }

    void quad(std::vector<Kakshya::Vertex>& out, glm::vec2 low, glm::vec2 high, const glm::vec3& color)
    {
        for (const glm::vec2 at : { low, glm::vec2 { high.x, low.y }, high, low, high, glm::vec2 { low.x, high.y } })
            out.push_back({ .position = { at.x, at.y, 0.F }, .color = glm::vec4(color, 1.F) });
    }

    /**
     * Bars from zero on the scale of the shape, wider only for values beyond it, and then with a line at
     * each end of the scale that is passed. Each value is a bar of its own where there is room, else each column of pixels
     * goes as far as its values do.
     */
    void draw_bars(const Shape& shape, size_t line, const std::vector<std::pair<double, double>>& found,
        Kinesis::AABB1D reached, std::vector<Kakshya::Vertex>& verts, const glm::vec3& color, const Pastelle::Palette& look)
    {
        const auto& values = shape.values[line];
        const double low = std::min(shape.range->low, reached.min);
        const double high = std::max(shape.range->high, reached.max);
        const double range = high > low ? high - low : 1.0;
        const auto height = [&](double value) {
            return shape.box.min.y + static_cast<float>((value - low) / range) * (shape.box.height() - shape.pixel.y);
        };
        const auto line_at = [&](double value, const glm::vec4& shade) {
            const float y = height(value);
            quad(verts, { shape.box.min.x, y }, { shape.box.max.x, y + shape.pixel.y }, glm::vec3(shade));
        };
        const double zero = std::clamp(0.0, low, high);
        const auto bar = [&](float left, float right, double least, double most) {
            const float bottom = height(std::min(least, zero));
            quad(verts, { std::max(left, shape.box.min.x), bottom },
                { std::min(right, shape.box.max.x), std::max(height(std::max(most, zero)), bottom + shape.pixel.y) }, color);
        };

        line_at(zero, look.faded);
        const double span = std::max(shape.shown.max - shape.shown.min, 1.0e-12);
        const float wide = shape.box.width() / static_cast<float>(found.size());
        const float each = shape.box.width() / static_cast<float>(span);
        if (each >= k_bar_pixels * shape.pixel.x) {
            for (size_t i = 0; i < values.size(); ++i) {
                const float middle = shape.box.min.x + static_cast<float>(position_of(shape, line, i) - shape.shown.min) * each;
                const float half = 0.5F * (each - shape.pixel.x);
                if (std::isfinite(values[i]) && middle + half > shape.box.min.x && middle - half < shape.box.max.x)
                    bar(middle - half, middle + half, values[i], values[i]);
            }
        } else {
            for (size_t i = 0; i < found.size(); ++i) {
                const float x = shape.box.min.x + wide * static_cast<float>(i);
                if (found[i].first <= found[i].second)
                    bar(x, x + wide, found[i].first, found[i].second);
            }
        }
        if (reached.max > shape.range->high)
            line_at(shape.range->high, look.heading);
        if (reached.min < shape.range->low)
            line_at(shape.range->low, look.heading);
    }

    /** The smallest and largest of each line in each column of pixels, or the largest alone as cells. */
    void draw_shape(const Shape& shape, std::vector<uint8_t>& out, Element& element)
    {
        const auto look = Pastelle::make_palette();
        const std::array<glm::vec4, 4> colors { look.chosen, look.branch, look.heading, look.text };
        std::vector<Kakshya::Vertex> verts;
        element.bounds_hint = shape.box;
        quad(verts, shape.box.min, shape.box.max, glm::vec3(look.well));

        const auto columns = static_cast<size_t>(std::max(shape.box.width() / (k_column_pixels * std::max(shape.pixel.x, 1.0e-6F)), 1.F));
        const double from = shape.shown.min;
        const double span = std::max(shape.shown.max - shape.shown.min, 1.0e-12);
        const float wide = shape.box.width() / static_cast<float>(columns);

        const bool cells = shape.own > k_lines;
        const size_t rows = std::min(shape.values.size(), cells ? k_cell_rows : shape.values.size());

        double floor = std::numeric_limits<double>::max();
        double ceiling = std::numeric_limits<double>::lowest();
        if (cells) {
            for (const auto& line : shape.values) {
                for (const double value : line) {
                    if (std::isfinite(value)) {
                        floor = std::min(floor, value);
                        ceiling = std::max(ceiling, value);
                    }
                }
            }
        }

        for (size_t line = 0; line < rows; ++line) {
            const auto& values = shape.values[line];
            std::vector<std::pair<double, double>> found(columns,
                { std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest() });
            double low = std::numeric_limits<double>::max();
            double high = std::numeric_limits<double>::lowest();
            for (size_t i = 0; i < values.size(); ++i) {
                const double value = values[i];
                if (!std::isfinite(value))
                    continue;
                low = std::min(low, value);
                high = std::max(high, value);
                const double share = (position_of(shape, line, i) - from) / span;
                if (share < 0.0 || share > 1.0)
                    continue;
                auto& column = found[std::min(static_cast<size_t>(share * static_cast<double>(columns)), columns - 1)];
                column.first = std::min(column.first, value);
                column.second = std::max(column.second, value);
            }
            if (low > high)
                continue;
            if (shape.range && !cells && line < shape.own) {
                draw_bars(shape, line, found, { .min = low, .max = high }, verts, glm::vec3(colors[line % colors.size()]), look);
                continue;
            }

            const double range = high > low ? high - low : 1.0;
            const float tall = shape.box.height() / static_cast<float>(rows);
            for (size_t i = 0; i < columns; ++i) {
                const auto [least, most] = found[i];
                if (least > most)
                    continue;
                const float x = shape.box.min.x + wide * static_cast<float>(i);
                if (cells) {
                    const auto share = static_cast<float>((most - floor) / (ceiling > floor ? ceiling - floor : 1.0));
                    const float y = shape.box.min.y + tall * static_cast<float>(line);
                    quad(verts, { x, y }, { x + wide, y + tall }, glm::mix(glm::vec3(look.well), glm::vec3(look.chosen), share));
                    continue;
                }
                const auto height = [&](double value) {
                    return shape.box.min.y + static_cast<float>((value - low) / range) * (shape.box.height() - shape.pixel.y);
                };
                const float bottom = height(least);
                quad(verts, { x, bottom }, { x + wide, std::max(height(most), bottom + shape.pixel.y) },
                    glm::vec3(colors[line % colors.size()]));
            }
        }

        Geometry::write_verts(out, Kakshya::to_mesh_vertices(verts, { 0.F, 0.F }));
    }

    /** The tree whose own values hold this accessor, or null. */
    const AccessorTree* holding(const AccessorTree& tree, const Accessor* accessor)
    {
        for (const auto& value : tree.values) {
            if (&value == accessor)
                return &tree;
        }
        for (const auto& subtree : tree.trees) {
            if (const auto* found = holding(subtree, accessor))
                return found;
        }
        return nullptr;
    }

    /** The positions an accessor names for itself with ControlAlong, empty for none. */
    std::vector<double> positions_of(Presented& view, const Accessor& accessor)
    {
        const void* const* along = accessor.facets.get(positions_along());
        const AccessorTree* tree = along ? holding(view.tree(), &accessor) : nullptr;
        if (!tree)
            return {};
        const auto found = std::ranges::find(tree->values, *along, &Accessor::key);
        const auto lines = found == tree->values.end() ? std::nullopt : found->numbers();
        return lines && !lines->empty() ? lines->front() : std::vector<double> {};
    }

    /** One drawing on screen. */
    struct Drawing {
        std::weak_ptr<Presented> view;
        const Accessor* accessor {};
        uint32_t id {};
        Mapped<Shape> mapped;
        std::weak_ptr<Arranged> node;
        Navigator navigator;
        std::vector<std::pair<uint32_t, const Accessor*>> laid; ///< The element and accessor of each laid over
        Lines seen;
        float rows {};
        float open_rows {};
        uint32_t frames {};
        bool open {};

        /** Read again what it draws and draw it. */
        void read()
        {
            const auto shown = view.lock();
            if (!shown || shown->closed())
                return;

            Shape shape = mapped.state->value;
            const auto before = extent_of(shape);
            const bool whole = shape.values.empty() || (shape.shown.min == before.min && shape.shown.max == before.max);

            seen = accessor->numbers().value_or(Lines {});
            shape.values = seen;
            shape.own = seen.size();
            shape.along.assign(seen.size(), positions_of(*shown, *accessor));

            std::erase_if(laid, [&shown](const auto& one) { return !shown->surface().layer().get(one.first); });
            if (open) {
                for (const auto& [element, other] : laid) {
                    const auto lines = other->numbers();
                    if (!lines || lines->empty())
                        continue;
                    shape.values.push_back(lines->front());
                    shape.along.resize(shape.values.size() - 1);
                    shape.along.push_back(positions_of(*shown, *other));
                }
            }
            if (whole)
                shape.shown = extent_of(shape);

            const size_t count = seen.empty() ? 0 : seen.front().size();
            if (const auto row = shown->row(*accessor)) {
                if (auto* label = shown->surface().layer().get(*row)) {
                    std::string text = seen.size() > 1 ? std::format("{}: {} lines of {}", accessor->name, seen.size(), count)
                                                       : std::format("{}: {}", accessor->name, count);
                    if (open && !laid.empty())
                        text += std::format(", {} laid over", laid.size());
                    label->rewrite(text);
                }
            }
            draw(std::move(shape));
        }

        void draw(Shape shape)
        {
            const auto shown = view.lock();
            if (!shown || shown->closed())
                return;
            mapped.state->write(std::move(shape));
            mapped.force_redraw_on_sync = true;
            mapped.sync(&shown->surface().layer());
        }

        /** Zoom, pan and selection over the large drawing, for the box and content it has now. */
        void navigate(const std::shared_ptr<Drawing>& self)
        {
            const auto shown = view.lock();
            const Shape& shape = mapped.state->value;
            if (!open || !shown || shown->closed() || shape.values.empty())
                return;

            const auto whole = extent_of(shape);
            const auto visible = shape.shown;
            const auto across = Kinesis::ViewAxis::over(
                { .min = shape.box.min.x, .max = shape.box.max.x }, { .min = whole.min, .max = whole.max });
            const auto up = Kinesis::ViewAxis::over({ .min = shape.box.min.y, .max = shape.box.max.y }, { .min = 0.0, .max = 1.0 });

            if (navigator) {
                navigator.place(across, up);
            } else {
                NavigatorOptions options;
                options.select_button = IO::MouseButtons::Right;
                options.smallest_across = std::max((whole.max - whole.min) * 1.0e-4, 1.0e-6);
                options.smallest_up = 1.0;
                navigator = Navigator::attach(shown->surface(), id, across, up, options);
                shown->surface().layer().own(id, navigator.overlay_id());
                navigator.on_view([weak = std::weak_ptr<Drawing>(self)](const Kinesis::ViewAxis& now, const Kinesis::ViewAxis&) {
                    if (const auto drawing = weak.lock()) {
                        Shape next = drawing->mapped.state->value;
                        next.shown = now.visible;
                        drawing->draw(std::move(next));
                    }
                });
            }
            navigator.show({ .min = visible.min, .max = visible.max }, { .min = 0.0, .max = 1.0 });
        }

        void set_open(bool wanted)
        {
            const auto shown = view.lock();
            const auto held = node.lock();
            if (!shown || shown->closed() || !held)
                return;
            open = wanted;
            if (!open) {
                if (navigator)
                    navigator.detach();
                laid.clear();
                Shape next = mapped.state->value;
                next.values.clear();
                mapped.state->write(std::move(next));
            }
            held->claim.pixels.y = (open ? open_rows : rows) * shown->row_pixels();
            shown->hold_wheel(id, open);
            read();
            shown->arrange(shown->options().area);
        }
    };

    template <typename... T>
    bool one_of(std::type_index type)
    {
        return ((type == std::type_index(typeid(T))) || ...);
    }

    bool whole(const Accessor& value)
    {
        return one_of<int, unsigned, long, unsigned long, long long, unsigned long long,
            short, unsigned short, signed char, unsigned char>(value.type);
    }

    bool unsigned_whole(const Accessor& value)
    {
        return one_of<unsigned, unsigned long, unsigned long long, unsigned short, unsigned char>(value.type);
    }

    /**
     * A form over a ranged number: its state is where the value lies in the
     * range, written back when the hand moves it and followed when it changes.
     */
    Grip ranged_grip(float rows, std::function<Geometry::Form<float>(const Kinesis::AABB2D&)> form)
    {
        return {
            .rows = rows,
            .place = [rows, form = std::move(form)](Presented& view, const Accessor& accessor) -> std::shared_ptr<Arranged> {
                const ControlRange* range = accessor.facets.get<ControlRange>();
                const auto now = accessor.number();
                if (!range || !now || !accessor.writable() || !(range->high > range->low))
                    return nullptr;

                const ControlRange span = *range;
                const auto along = [span](double value) {
                    return static_cast<float>(std::clamp((value - span.low) / (span.high - span.low), 0.0, 1.0));
                };
                auto formed = arranged_form<float>(view.surface(), form, along(*now),
                    { .pixels = { 0.F, rows * view.row_pixels() }, .share = { 1.F, 0.F } });
                const uint32_t id = formed.mapped.element.id;
                view.adopt(id);

                const auto control = formed.mapped.state;
                view.watch(id,
                    [shown = view.weak_from_this(), target = &accessor, control, span, along,
                        seen = control->version, held = *now]() mutable {
                        const auto presented = shown.lock();
                        if (!presented)
                            return;
                        if (control->version != seen) {
                            seen = control->version;
                            const double next = span.low + static_cast<double>(control->value) * (span.high - span.low);
                            presented->enter(*target, whole_aware_number(*target, next));
                            return;
                        }
                        if (const auto next = target->number(); next && *next != held) {
                            held = *next;
                            control->write(along(held));
                            seen = control->version;
                        }
                    });
                return formed.node;
            },
        };
    }

} // namespace

std::string shown_text(const Accessor& accessor)
{
    if (one_of<float, double, long double>(accessor.type)) {
        if (const auto number = accessor.number()) {
            return std::format("{:.6g}", *number);
        }
    }
    return accessor.text();
}

std::any whole_aware_number(const Accessor& accessor, double number)
{
    if (whole(accessor))
        number = std::round(number);
    if (unsigned_whole(accessor))
        number = std::max(number, 0.0);
    return accessor.from_number(number);
}

std::any scrub_value(const Accessor& accessor, double from, double pixels)
{
    const double step = std::max(std::abs(from), whole(accessor) ? k_whole_floor : 1.0) * k_scrub_share;
    return whole_aware_number(accessor, from + pixels * step);
}

Grip scrub_grip(float rows, glm::vec3 background)
{
    return {
        .rows = rows,
        .place = [rows, background](Presented& view, const Accessor& accessor) -> std::shared_ptr<Arranged> {
            const ControlType* type = accessor.facets.get<ControlType>();
            if (!accessor.writable() || !accessor.number() || accessor.as<bool>() || (type && !type->names.empty()))
                return nullptr;

            const auto params = [background, height = static_cast<uint32_t>(view.row_pixels())] {
                return Portal::Text::PressParams {
                    .color = { 0.92F, 0.92F, 0.94F, 1.F },
                    .background = glm::vec4(background, 1.F),
                    .render_bounds = { 160, height },
                    .budget_h = height,
                };
            };
            const auto box = first_box(view);
            auto element = Element {}
                               .with_name(accessor.name)
                               .with_bounds(box)
                               .with_buffer(internal::atelier().batch_slice(
                                   view.surface(), Graphics::PrimitiveTopology::TRIANGLE_LIST))
                               .with_text(shown_text(accessor), params(), box);
            const uint32_t id = view.surface().layer().add(element).id();
            view.adopt(id);

            struct Held {
                double from {};
                float x {};
            };
            const auto held = std::make_shared<std::optional<Held>>();
            view.surface().ctx().on_press(id, IO::MouseButtons::Left,
                [held, target = &accessor, shown = view.weak_from_this()](uint32_t, glm::vec2 at) {
                    if (const auto presented = shown.lock(); presented && !presented->closed())
                        *held = Held { .from = target->number().value_or(0.0), .x = at.x };
                });
            view.surface().ctx().on_drag(id, IO::MouseButtons::Left,
                [held, target = &accessor, shown = view.weak_from_this()](uint32_t, glm::vec2 at) {
                    const auto presented = shown.lock();
                    if (!presented || presented->closed() || !*held)
                        return;
                    const double pixels = static_cast<double>(at.x - (*held)->x) * 0.5
                        * static_cast<double>(presented->surface().extent().x);
                    presented->enter(*target, scrub_value(*target, (*held)->from, pixels));
                });

            view.watch(id,
                [shown = view.weak_from_this(), target = &accessor, id, seen = shown_text(accessor)]() mutable {
                    const auto presented = shown.lock();
                    std::string next = shown_text(*target);
                    if (!presented || next == seen)
                        return;
                    seen = std::move(next);
                    if (auto* drawn = presented->surface().layer().get(id))
                        drawn->rewrite(seen);
                });

            return Arranged::element(view.surface().layer_ptr(), id,
                { .pixels = { 0.F, rows * view.row_pixels() }, .share = { 1.F, 0.F } });
        },
    };
}

Grip fader_grip(float rows)
{
    return ranged_grip(rows, [](const Kinesis::AABB2D& box) {
        return Geometry::horizontal_fader(box, box.width() * 0.03F);
    });
}

Grip radial_grip(float rows)
{
    return ranged_grip(rows, [](const Kinesis::AABB2D& box) {
        return Geometry::radial(box, k_pi * 1.25F, -k_pi * 0.25F, glm::vec3(0.95F, 0.75F, 0.35F));
    });
}

Grip toggle_grip(glm::vec3 off, glm::vec3 on)
{
    return grip_with<bool, bool>(
        [off, on](const Kinesis::AABB2D& box) {
            const float side = std::min(box.width(), box.height() * 2.F);
            return Geometry::toggle({ .min = box.min, .max = { box.min.x + side, box.max.y } }, off, on);
        },
        [](const bool& pressed, const bool&) -> std::optional<bool> { return pressed; },
        [](const bool& value) -> std::optional<bool> { return value; });
}

Grip dropdown_grip()
{
    return {
        .rows = 1.F,
        .place = [](Presented& view, const Accessor& accessor) -> std::shared_ptr<Arranged> {
            const ControlType* type = accessor.facets.get<ControlType>();
            if (!type || !type->enumeration || type->combines || type->names.empty() || type->names.size() != type->values.size())
                return nullptr;

            const auto now = accessor.number();
            if (!now)
                return nullptr;

            const ControlType facts = *type;
            const auto index_of = [facts](double value) {
                return static_cast<size_t>(std::ranges::find(facts.values, value) - facts.values.begin());
            };

            const auto box = first_box(view);
            LayoutCursor cursor(box.max.y, box.min.x, box.max.x);
            const auto dropdown = std::make_shared<Dropdown>();
            dropdown->options({ facts.names.begin(), facts.names.end() })
                .initial(std::min(index_of(*now), facts.names.size() - 1))
                .on_select([weak = view.weak_from_this(), target = &accessor, facts](size_t index) {
                    if (const auto held = weak.lock())
                        held->enter(*target, target->from_number(facts.values[index]));
                })
                .place(view.surface(), cursor, box.height());

            const uint32_t id = dropdown->header_id;
            view.adopt(id);
            view.watch(id,
                [shown = std::weak_ptr<Dropdown>(dropdown), target = &accessor, index_of, seen = *now]() mutable {
                    const auto held = shown.lock();
                    const auto next = target->number();
                    if (held && next && *next != seen) {
                        seen = *next;
                        held->select(index_of(seen));
                    }
                });

            return Arranged::element(view.surface().layer_ptr(), id, one_row(view),
                [dropdown](const Kinesis::AABB2D& to) { dropdown->reposition(to); });
        },
    };
}

Grip choice_grip(uint32_t per_row, glm::vec3 off, glm::vec3 on)
{
    return {
        .rows = 1.F,
        .place = [per_row, off, on](Presented& view, const Accessor& accessor) -> std::shared_ptr<Arranged> {
            const ControlType* type = accessor.facets.get<ControlType>();
            if (!type || !type->combines || type->names.empty())
                return nullptr;

            const auto now = accessor.chosen();
            if (!now)
                return nullptr;

            const std::span<const std::string_view> names = type->names;
            const auto params = [off, on, height = static_cast<uint32_t>(view.row_pixels())](bool chosen) {
                return Portal::Text::PressParams {
                    .color = { 0.92F, 0.92F, 0.94F, 1.F },
                    .background = glm::vec4(chosen ? on : off, 1.F),
                    .render_bounds = { 64, height },
                    .budget_h = height,
                };
            };

            const auto box = first_box(view);
            auto grid = Arranged::group(Kinesis::grid_partition(per_row));
            std::vector<uint32_t> ids;
            ids.reserve(names.size());

            for (size_t i = 0; i < names.size(); ++i) {
                const std::string name(names[i]);
                const bool chosen = std::ranges::find(*now, i) != now->end();
                auto element = Element {}
                                   .with_name(name)
                                   .with_bounds(box)
                                   .with_buffer(internal::atelier().batch_slice(
                                       view.surface(), Graphics::PrimitiveTopology::TRIANGLE_LIST))
                                   .with_text(name, params(chosen), box);
                const uint32_t id = view.surface().layer().add(element).id();
                ids.push_back(id);
                view.adopt(id);

                view.surface().ctx().on_press(id, IO::MouseButtons::Left,
                    [weak = view.weak_from_this(), target = &accessor, i](uint32_t, glm::vec2) {
                        const auto held = weak.lock();
                        if (!held || held->closed())
                            return;
                        auto next = target->chosen();
                        if (!next)
                            return;
                        if (std::erase(*next, i) == 0)
                            next->push_back(i);
                        held->enter(*target, target->from_chosen(*next));
                    });

                grid->add(Arranged::element(view.surface().layer_ptr(), id, one_row(view)));
            }

            view.watch(ids.front(),
                [shown = view.weak_from_this(), target = &accessor, ids, names, params, seen = *now]() mutable {
                    const auto held = shown.lock();
                    auto next = target->chosen();
                    if (!held || !next || *next == seen)
                        return;
                    seen = std::move(*next);
                    for (size_t i = 0; i < ids.size(); ++i) {
                        if (auto* element = held->surface().layer().get(ids[i]))
                            element->set_text(std::string(names[i]),
                                params(std::ranges::find(seen, i) != seen.end()));
                    }
                });

            return grid;
        },
    };
}

Grip text_grip(Portal::Text::PressParams params)
{
    return {
        .rows = 1.F,
        .place = [params](Presented& view, const Accessor& accessor) -> std::shared_ptr<Arranged> {
            if (!accessor.parsable())
                return nullptr;

            const auto box = first_box(view);
            auto own = std::make_shared<Portal::Text::PressParams>(params);
            own->render_bounds = row_pixel_dims(view.surface().extent(), box.min.x, box.max.x, box.height());

            const auto field = std::make_shared<TextField>();
            field->single_line().place(slice(view.surface()), view.surface(), box, own, accessor.text());
            const uint32_t id = field->element_id;
            view.adopt(id);

            const std::weak_ptr<TextField> weak_field = field;
            field->on_commit([weak = view.weak_from_this(), weak_field, target = &accessor](const std::string& text) {
                const auto held = weak.lock();
                if (!held || held->enter(*target, target->decode(text)))
                    return;
                if (const auto shown = weak_field.lock())
                    shown->set_text(target->text());
            });
            field->on_cancel([weak_field, target = &accessor] {
                if (const auto shown = weak_field.lock())
                    shown->set_text(target->text());
            });

            view.watch(id,
                [weak_field, id, target = &accessor, seen = accessor.text(),
                    context = std::weak_ptr<Context>(view.surface().ctx_ptr())]() mutable {
                    const auto shown = weak_field.lock();
                    const auto input = context.lock();
                    if (!shown || !input)
                        return;

                    std::string next = target->text();
                    const bool changed = next != seen;
                    seen = std::move(next);
                    if ((changed || input->focused() != id) && shown->state->value.text != seen)
                        shown->set_text(seen);
                });

            return Arranged::element(view.surface().layer_ptr(), id, one_row(view),
                [field, own, window = view.surface().window(), image = view.surface().image(),
                    area = view.surface().area()](const Kinesis::AABB2D& to) {
                    own->render_bounds = row_pixel_dims(
                        Surface::extent_of(window, image, area), to.min.x, to.max.x, to.height());
                    field->reposition(to);
                });
        },
    };
}

Grip shape_grip(float rows, float open_rows)
{
    const auto opened = std::make_shared<std::weak_ptr<Drawing>>();
    return {
        .rows = rows,
        .place = [rows, open_rows, opened](Presented& view, const Accessor& accessor) -> std::shared_ptr<Arranged> {
            if (!accessor.listed())
                return nullptr;

            const auto drawing = std::make_shared<Drawing>();
            drawing->view = view.weak_from_this();
            drawing->accessor = &accessor;
            drawing->rows = rows;
            drawing->open_rows = open_rows;

            Shape initial;
            initial.box = first_box(view);
            if (const auto* range = accessor.facets.get<ControlRange>(); range && range->high > range->low)
                initial.range = *range;
            initial.pixel = 2.F / glm::max(glm::vec2(view.surface().extent()), glm::vec2(1.F));
            drawing->mapped = internal::atelier().create_element<Shape>(view.surface(),
                [](const Shape& shape, std::vector<uint8_t>& out, Element& element) { draw_shape(shape, out, element); },
                std::move(initial), Graphics::PrimitiveTopology::TRIANGLE_LIST);
            const uint32_t id = drawing->mapped.element.id;
            drawing->id = id;
            view.surface().layer().set_interactive(id, true);
            view.adopt(id);

            view.surface().ctx().on_press(id, IO::MouseButtons::Left,
                [drawing, opened](uint32_t, glm::vec2) {
                    const auto before = opened->lock();
                    if (before && before != drawing && before->open)
                        before->set_open(false);
                    *opened = drawing;
                    drawing->set_open(!drawing->open);
                    drawing->navigate(drawing);
                });
            view.surface().ctx().on_press(id, IO::MouseButtons::Right,
                [drawing, opened](uint32_t, glm::vec2) {
                    const auto target = opened->lock();
                    if (!target || target == drawing || !target->open || target->view.lock() != drawing->view.lock())
                        return;
                    const auto found = std::ranges::find(target->laid, drawing->id, &std::pair<uint32_t, const Accessor*>::first);
                    if (found == target->laid.end())
                        target->laid.emplace_back(drawing->id, drawing->accessor);
                    else
                        target->laid.erase(found);
                    target->read();
                    target->navigate(target);
                });

            view.watch(id, [every = accessor.facets.get<Live>() ? k_read_live : k_read_every, weak = std::weak_ptr<Drawing>(drawing)] {
                const auto held = weak.lock();
                if (!held || ++held->frames % every != 0)
                    return;
                if (held->accessor->numbers().value_or(Lines {}) != held->seen) {
                    held->read();
                    held->navigate(held);
                }
            });

            auto node = Arranged::element(view.surface().layer_ptr(), id,
                { .pixels = { 0.F, rows * view.row_pixels() }, .share = { 1.F, 0.F } },
                [weak = std::weak_ptr<Drawing>(drawing)](const Kinesis::AABB2D& box) {
                    const auto held = weak.lock();
                    const auto shown = held ? held->view.lock() : nullptr;
                    if (!shown)
                        return;
                    Shape next = held->mapped.state->value;
                    next.box = box;
                    next.pixel = 2.F / glm::max(glm::vec2(shown->surface().extent()), glm::vec2(1.F));
                    const bool empty = next.values.empty();
                    held->mapped.state->write(std::move(next));
                    if (empty)
                        held->read();
                    else
                        held->draw(held->mapped.state->value);
                    held->navigate(held);
                });
            drawing->node = node;
            return node;
        },
    };
}

} // namespace MayaFlux::Portal::Forma
