#include "Grips.hpp"

#include "Dropdown.hpp"
#include "FormFactory.hpp"
#include "TextField.hpp"

#include "MayaFlux/Transitive/Facet/ControlValue.hpp"

#include "MayaFlux/Portal/Forma/Context.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Layer.hpp"

namespace MayaFlux::Portal::Forma {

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

} // namespace MayaFlux::Portal::Forma
