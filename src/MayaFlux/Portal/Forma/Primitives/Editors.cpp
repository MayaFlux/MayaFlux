#include "Editors.hpp"

#include "Dropdown.hpp"
#include "FormFactory.hpp"
#include "TextField.hpp"

#include "MayaFlux/Portal/Forma/Context.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"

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

}

Editor toggle_editor(glm::vec3 off, glm::vec3 on)
{
    return edit_with<bool, bool>(
        [off, on](const Kinesis::AABB2D& box) {
            const float side = std::min(box.width(), box.height() * 2.F);
            return Geometry::toggle({ .min = box.min, .max = { box.min.x + side, box.max.y } }, off, on);
        },
        [](const bool& pressed, const bool&) -> std::optional<bool> { return pressed; },
        [](const bool& value) -> std::optional<bool> { return value; });
}

Editor dropdown_editor()
{
    return {
        .rows = 1.F,
        .place = [](Presented& view, const Accessor& accessor) -> std::shared_ptr<Arranged> {
            const ControlType* type = accessor.facets.get<ControlType>();
            if (!type || !type->enumeration || type->names.empty() || type->names.size() != type->values.size())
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

Editor text_editor(Portal::Text::PressParams params)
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
