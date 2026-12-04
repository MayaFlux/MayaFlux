#include "Plot.hpp"

#include "MayaFlux/Core/Backends/Windowing/Window.hpp"
#include "MayaFlux/Kinesis/GeometryPrimitives.hpp"
#include "MayaFlux/Portal/Forma/Plot/SeriesBuilder.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"
#include "MayaFlux/Portal/Text/InkPress.hpp"
#include "MayaFlux/Portal/Text/TypeFaceFoundry.hpp"
#include "MayaFlux/Portal/Text/TypeSetter.hpp"

namespace MayaFlux::Portal::Forma::Plot {

namespace {

    /** The bounds moved right so the text drawn from their left edge sits in their middle. */
    [[nodiscard]] Kinesis::AABB2D centered_on(const Kinesis::AABB2D& bounds, std::string_view text, uint32_t surface_width)
    {
        auto* atlas = Portal::Text::TypeFaceFoundry::instance().get_default_glyph_atlas();
        if (!atlas || surface_width == 0) {
            return bounds;
        }
        const float advance = Portal::Text::lay_out(text, *atlas).final_pen_x;
        const float width = advance * 2.F / static_cast<float>(surface_width);
        const glm::vec2 shift { std::max(bounds.width() - width, 0.F) * 0.5F, 0.F };
        return { .min = bounds.min + shift, .max = bounds.max + shift };
    }

} // namespace

// =============================================================================
// place_label
// =============================================================================

uint32_t place_label(
    Surface& surface,
    FormaTarget buf,
    const LabelSpec& spec,
    uint32_t relate_to)
{
    const bool auto_render_bounds = spec.render_bounds.x <= 0 || spec.render_bounds.y <= 0;

    const auto render_bounds = auto_render_bounds
        ? Kinesis::ndc_size_to_pixels(
              { spec.bounds.width(), spec.bounds.height() },
              surface.extent().x,
              surface.extent().y)
        : spec.render_bounds;

    const auto bounds = spec.centered
        ? centered_on(spec.bounds, spec.text, surface.extent().x)
        : spec.bounds;

    Element el;
    el.with_buffer(buf)
        .with_bounds(bounds)
        .with_name(spec.name)
        .with_text(spec.text,
            Portal::Text::PressParams {
                .color = spec.color,
                .render_bounds = render_bounds,
            },
            bounds);

    if (!spec.interactive)
        el.non_interactive();

    const uint32_t id = surface.layer().add(std::move(el));
    if (relate_to != 0)
        surface.layer().relate(relate_to, id);

    if (auto_render_bounds) {
        surface.ctx().on_resize(id,
            [surface, id, text = spec.text, color = spec.color, bounds = spec.bounds, centered = spec.centered](uint32_t, uint32_t) mutable {
                const auto dims = Kinesis::ndc_size_to_pixels(
                    { bounds.width(), bounds.height() },
                    surface.extent().x,
                    surface.extent().y);

                if (auto* element = surface.layer().get(id)) {
                    element->set_text(text, Portal::Text::PressParams { .color = color, .render_bounds = dims });
                    if (centered) {
                        const auto moved = centered_on(bounds, text, surface.extent().x);
                        element->retarget(moved);
                        surface.layer().set_bounds(id, moved);
                    }
                }
            });
    }

    return id;
}

// =============================================================================
// place_rect
// =============================================================================

uint32_t place_rect(
    Surface& surface,
    FormaTarget buf,
    const RectSpec& spec,
    uint32_t relate_to)
{
    const auto verts = Kinesis::filled_rect(spec.bounds, glm::vec4(spec.color, 1.F));
    buf.submit(verts);

    Element el;
    el.with_buffer(std::move(buf))
        .with_bounds(spec.bounds)
        .with_name(spec.name);

    if (!spec.interactive)
        el.non_interactive();

    const uint32_t id = surface.layer().add(std::move(el));
    if (relate_to != 0)
        surface.layer().relate(relate_to, id);

    return id;
}

// =============================================================================
// place
// =============================================================================

Mapped<std::shared_ptr<Kakshya::PlotContainer>> place(
    Surface& surface,
    FormaTarget buf,
    SeriesSpec spec,
    std::shared_ptr<Kakshya::PlotContainer> container)
{
    auto mapped = make_mapped<std::shared_ptr<Kakshya::PlotContainer>>(
        std::move(container), std::move(spec.fn), std::move(buf));

    mapped.element.id = surface.layer().add(mapped.element);
    mapped.state->id = mapped.element.id;
    mapped.force_redraw_on_sync = true;
    mapped.sync(&surface.layer());

    return mapped;
}

} // namespace MayaFlux::Portal::Forma::Plot
