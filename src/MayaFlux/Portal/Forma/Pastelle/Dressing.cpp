#include "Dressing.hpp"

#include "MayaFlux/Kinesis/Geometry2D.hpp"
#include "MayaFlux/Kinesis/GeometryPrimitives.hpp"
#include "MayaFlux/Portal/Forma/Context.hpp"
#include "MayaFlux/Portal/Forma/Internal/Atelier.hpp"
#include "MayaFlux/Portal/Forma/Layer.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Contoured.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"
#include "MayaFlux/Portal/Text/InkPress.hpp"
#include "MayaFlux/Portal/Text/TypeSetter.hpp"

namespace MayaFlux::Portal::Forma::Pastelle {

namespace {

    constexpr float k_margin_pixels = 12.0F;
    constexpr float k_pad_pixels = 8.0F;
    constexpr float k_gap_pixels = 6.0F;
    constexpr float k_lead_pixels = 8.0F;
    constexpr float k_tip_pixels = 320.0F;
    constexpr size_t k_tip_lines = 10;

    std::vector<glm::vec2> rounded(const Kinesis::AABB2D& box, float radius, glm::vec2 pixel)
    {
        return Kinesis::rounded_rect_ring(box, radius * pixel, 6);
    }

    Text::PressParams type(const Surface& surface, const Kinesis::AABB2D& area, const glm::vec4& color)
    {
        const auto extent = surface.extent();
        const auto pixels = [](float ndc, uint32_t size) {
            return static_cast<uint32_t>(std::lround(std::max(ndc * 0.5F * static_cast<float>(size), 8.0F)));
        };
        Text::PressParams params;
        params.color = color;
        params.background = glm::vec4(0.0F);
        params.render_bounds = { pixels(area.width(), extent.x), pixels(area.height(), extent.y) };
        return params;
    }

    /** What of a text one line of a box holds, so that nothing spills past it. */
    std::string fitted(const Metrics& metrics, const Kinesis::AABB2D& box, const std::string& content)
    {
        const float room = box.width() / metrics.pixel.x - k_lead_pixels + 1.0F;
        const std::string out = Text::fit_line(content, std::max(room, 0.0F));
        return out.empty() ? " " : out;
    }

    Kinesis::AABB2D text_box(const Metrics& metrics, const Kinesis::AABB2D& box, const std::string& content)
    {
        const glm::vec2 unit = metrics.pixel;
        const float wide = (std::ceil(Text::line_width(content)) + 12.0F) * unit.x;
        const glm::vec2 corner = glm::round(
                                     (glm::vec2(box.min.x + k_lead_pixels * unit.x, box.center().y + metrics.line * 0.5F) + 1.0F) / unit)
                * unit
            - 1.0F;
        return { .min = { corner.x, corner.y - metrics.line }, .max = { corner.x + wide, corner.y } };
    }

}

Metrics Metrics::of(const Surface& surface)
{
    const float height = Text::line_height(20.0F);

    Metrics out;
    out.pixel = 2.0F / glm::max(glm::vec2(surface.extent()), glm::vec2(1.0F));
    out.line = height * out.pixel.y;
    out.row = (height + 4.0F) * out.pixel.y;
    out.margin = k_margin_pixels * out.pixel;
    out.pad = k_pad_pixels * out.pixel;
    out.gap = k_gap_pixels * out.pixel;
    return out;
}

float Metrics::width_of(const std::string& content) const
{
    return (Text::line_width(content) + 2.0F * k_lead_pixels + 4.0F) * pixel.x;
}

uint32_t dress(Surface& surface, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, const glm::vec4& color, float radius)
{
    const glm::vec2 pixel = 2.0F / glm::max(glm::vec2(surface.extent()), glm::vec2(1.0F));
    const auto form = Geometry::contoured<bool>(
        [ring = rounded(box, radius, pixel)](const bool&) { return ring; }, { Geometry::filled(color) }, pixel);
    const uint32_t id = internal::atelier().create_element<bool>(surface, form.geometry, false, form.topology).element.id;
    surface.layer().set_interactive(id, false);
    owned.push_back(id);
    return id;
}

Label label(Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, const std::string& content, const glm::vec4& color)
{
    const std::string shown = fitted(metrics, box, content);
    const auto area = text_box(metrics, box, shown);
    const auto params = type(surface, area, color);
    auto element = Element {}
                       .with_bounds(area)
                       .with_buffer(internal::atelier().batch_slice(surface, Graphics::PrimitiveTopology::TRIANGLE_LIST))
                       .with_text(shown, params, area);
    element.non_interactive();
    const uint32_t id = surface.layer().add(element).id();
    owned.push_back(id);
    return { .element = element, .id = id };
}

void relabel(Surface& surface, const Metrics& metrics, Label& text,
    const Kinesis::AABB2D& box, const std::string& content, const glm::vec4& color)
{
    const std::string shown = fitted(metrics, box, content);
    const auto area = text_box(metrics, box, shown);
    text.element.set_text(shown, type(surface, area, color));
    text.element.retarget(area);
}

std::vector<std::string> wrapped(const Metrics& metrics, const std::string& text, float width, size_t most)
{
    const float room = width / metrics.pixel.x - 2.0F * k_lead_pixels - 4.0F;
    auto out = Text::fit_lines(text, std::max(room, 0.0F));
    if (out.size() > most) {
        out.resize(most);
        if (!out.empty()) {
            out.back() += "..";
        }
    }
    return out;
}

void Tip::show(Surface& surface, const Metrics& metrics, const Kinesis::AABB2D& beside,
    const Kinesis::AABB2D& within, const std::string& text)
{
    hide(surface);
    const auto lines = wrapped(metrics, text, std::min(within.width(), k_tip_pixels * metrics.pixel.x), k_tip_lines);
    if (lines.empty()) {
        return;
    }
    float width = 0.0F;
    for (const auto& line : lines) {
        width = std::max(width, metrics.width_of(line));
    }
    const float height = static_cast<float>(lines.size()) * metrics.row + 2.0F * metrics.pad.y;
    const Kinesis::AABB2D frame = Kinesis::place_within(beside, Kinesis::Side::Below, width, height, within, metrics.gap.y, Kinesis::Align::Start);
    const float left = frame.min.x;
    const glm::vec2 edge = 2.0F * metrics.pixel;
    const Palette look = m_look.value_or(make_palette());
    dress(surface, m_ids, frame, look.chosen_edge, 4.0F);
    dress(surface, m_ids, { .min = frame.min + edge, .max = frame.max - edge }, look.well, 3.0F);
    float at = frame.max.y - metrics.pad.y;
    for (const auto& line : lines) {
        label(surface, metrics, m_ids, { .min = { left, at - metrics.row }, .max = { left + width, at } }, line, look.text);
        at -= metrics.row;
    }
}

void Tip::hide(Surface& surface)
{
    surface.destroy(m_ids);
}

Label button(Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, const std::string& content, std::function<void()> act,
    const glm::vec4& face, const glm::vec4& color)
{
    const uint32_t id = dress(surface, owned, box, face, 4.0F);
    surface.layer().set_interactive(id, true);
    const Label made = label(surface, metrics, owned, box, content, color);
    surface.ctx().on_press(id, IO::MouseButtons::Left,
        [act = std::move(act)](uint32_t, glm::vec2) { act(); });
    return made;
}

uint32_t glyph(Surface& surface, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, std::span<const glm::vec2> shape, const glm::vec4& color)
{
    const glm::vec2 pixel = 2.0F / glm::max(glm::vec2(surface.extent()), glm::vec2(1.0F));
    const float half = 0.34F * box.height() / pixel.y;
    std::vector<glm::vec2> ring;
    ring.reserve(shape.size());
    for (const auto& point : shape) {
        ring.push_back(box.center() + point * half * pixel);
    }
    const auto form = Geometry::contoured<bool>(
        [ring = std::move(ring)](const bool&) { return ring; }, { Geometry::filled(color) }, pixel);
    const uint32_t id = internal::atelier().create_element<bool>(surface, form.geometry, false, form.topology).element.id;
    surface.layer().set_interactive(id, false);
    owned.push_back(id);
    return id;
}

} // namespace MayaFlux::Portal::Forma::Pastelle
