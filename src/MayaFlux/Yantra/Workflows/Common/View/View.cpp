#include "View.hpp"

#include "MayaFlux/Kinesis/Geometry2D.hpp"
#include "MayaFlux/Kinesis/GeometryPrimitives.hpp"
#include "MayaFlux/Kinesis/Viewport/ScrollState.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Contoured.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Mapped.hpp"
#include "MayaFlux/Portal/Forma/Tend.hpp"
#include "MayaFlux/Portal/Text/InkPress.hpp"
#include "MayaFlux/Portal/Text/TypeSetter.hpp"

namespace MayaFlux::Yantra::Common::View {

namespace Forma = Portal::Forma;
namespace Geo = Portal::Forma::Geometry;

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

    Portal::Text::PressParams type(const Forma::Surface& surface, const Kinesis::AABB2D& area)
    {
        const auto extent = surface.extent();
        const auto pixels = [](float ndc, uint32_t size) {
            return static_cast<uint32_t>(std::lround(std::max(ndc * 0.5F * static_cast<float>(size), 8.0F)));
        };
        Portal::Text::PressParams params;
        params.color = { 0.88F, 0.88F, 0.9F, 1.0F };
        params.background = glm::vec4(0.0F);
        params.render_bounds = { pixels(area.width(), extent.x), pixels(area.height(), extent.y) };
        return params;
    }

    /** What of a text one line of a box holds, so that nothing spills past it. */
    std::string fitted(const Metrics& metrics, const Kinesis::AABB2D& box, const std::string& content)
    {
        const float room = box.width() / metrics.pixel.x - k_lead_pixels + 1.0F;
        const std::string out = Portal::Text::fit_line(content, std::max(room, 0.0F));
        return out.empty() ? " " : out;
    }

    Kinesis::AABB2D text_box(const Metrics& metrics, const Kinesis::AABB2D& box, const std::string& content)
    {
        const glm::vec2 unit = metrics.pixel;
        const float wide = (std::ceil(Portal::Text::line_width(content)) + 12.0F) * unit.x;
        const glm::vec2 corner = glm::round(
                                     (glm::vec2(box.min.x + k_lead_pixels * unit.x, box.center().y + metrics.line * 0.5F) + 1.0F) / unit)
                * unit
            - 1.0F;
        return { .min = { corner.x, corner.y - metrics.line }, .max = { corner.x + wide, corner.y } };
    }

}

Metrics Metrics::of(const Forma::Surface& surface)
{
    const float height = Portal::Text::line_height(20.0F);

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
    return (Portal::Text::line_width(content) + 2.0F * k_lead_pixels + 4.0F) * pixel.x;
}

uint32_t dress(Forma::Surface& surface, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, const glm::vec4& color, float radius)
{
    const glm::vec2 pixel = 2.0F / glm::max(glm::vec2(surface.extent()), glm::vec2(1.0F));
    const auto form = Geo::contoured<bool>(
        [ring = rounded(box, radius, pixel)](const bool&) { return ring; }, { Geo::filled(color) }, pixel);
    const uint32_t id = Forma::create_element<bool>(surface, form.geometry, false, form.topology).element.id;
    surface.layer().set_interactive(id, false);
    owned.push_back(id);
    return id;
}

Label label(Forma::Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, const std::string& content, const glm::vec4& color)
{
    const std::string shown = fitted(metrics, box, content);
    const auto area = text_box(metrics, box, shown);
    auto params = type(surface, area);
    params.color = color;
    auto element = Forma::Element {}
                       .with_bounds(area)
                       .with_buffer(Forma::slice(surface))
                       .with_text(shown, params, area);
    element.non_interactive();
    const uint32_t id = surface.layer().add(element).id();
    owned.push_back(id);
    return { .element = element, .id = id };
}

void relabel(Forma::Surface& surface, const Metrics& metrics, Label& text,
    const Kinesis::AABB2D& box, const std::string& content)
{
    const std::string shown = fitted(metrics, box, content);
    const auto area = text_box(metrics, box, shown);
    text.element.set_text(shown, type(surface, area));
    text.element.retarget(area);
}

std::vector<bool> shaded_rows(const std::vector<bool>& value)
{
    std::vector<bool> out;
    out.reserve(value.size());
    size_t run = 0;
    for (const bool row : value) {
        run = row ? run + 1 : 0;
        out.push_back(row && run % 2 == 0);
    }
    return out;
}

std::vector<std::string> wrapped(const Metrics& metrics, const std::string& text, float width, size_t most)
{
    const float room = width / metrics.pixel.x - 2.0F * k_lead_pixels - 4.0F;
    auto out = Portal::Text::fit_lines(text, std::max(room, 0.0F));
    if (out.size() > most) {
        out.resize(most);
        if (!out.empty()) {
            out.back() += "..";
        }
    }
    return out;
}

void Tip::show(Forma::Surface& surface, const Metrics& metrics, const Kinesis::AABB2D& beside,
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
    dress(surface, m_ids, frame, palette().chosen_edge, 4.0F);
    dress(surface, m_ids, { .min = frame.min + edge, .max = frame.max - edge }, palette().well, 3.0F);
    float at = frame.max.y - metrics.pad.y;
    for (const auto& line : lines) {
        label(surface, metrics, m_ids, { .min = { left, at - metrics.row }, .max = { left + width, at } }, line);
        at -= metrics.row;
    }
}

void Tip::hide(Forma::Surface& surface)
{
    surface.destroy(m_ids);
}

Label button(Forma::Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, const std::string& content, std::function<void()> act, const glm::vec4& color)
{
    const uint32_t face = dress(surface, owned, box, color, 4.0F);
    surface.layer().set_interactive(face, true);
    const Label made = label(surface, metrics, owned, box, content);
    surface.ctx().on_press(face, IO::MouseButtons::Left,
        [act = std::move(act)](uint32_t, glm::vec2) { act(); });
    return made;
}

uint32_t glyph(Forma::Surface& surface, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, std::span<const glm::vec2> shape)
{
    const glm::vec2 pixel = 2.0F / glm::max(glm::vec2(surface.extent()), glm::vec2(1.0F));
    const float half = 0.34F * box.height() / pixel.y;
    std::vector<glm::vec2> ring;
    ring.reserve(shape.size());
    for (const auto& point : shape) {
        ring.push_back(box.center() + point * half * pixel);
    }
    const auto form = Geo::contoured<bool>(
        [ring = std::move(ring)](const bool&) { return ring; }, { Geo::filled(palette().text) }, pixel);
    const uint32_t id = Forma::create_element<bool>(surface, form.geometry, false, form.topology).element.id;
    surface.layer().set_interactive(id, false);
    owned.push_back(id);
    return id;
}

struct Scrollbar::Held {
    std::shared_ptr<Kinesis::AABB2D> track { std::make_shared<Kinesis::AABB2D>() };
    glm::vec2 shown { 0.0F, 1.0F };
    std::function<void(float)> moved;
    std::function<void(int)> stepped;
    std::optional<Forma::Mapped<glm::vec2>> bar;
    bool visible { false };
};

namespace {

    float along_track(const Kinesis::AABB2D& track, glm::vec2 shown, float y)
    {
        const float length = std::clamp(shown.y, 0.0F, 1.0F) * track.height();
        const float room = std::max(track.height() - length, 1.0e-6F);
        return std::clamp((track.max.y - y - 0.5F * length) / room, 0.0F, 1.0F);
    }

}

void Scrollbar::place(Forma::Surface& surface, const Kinesis::AABB2D& track, glm::vec2 shown, std::function<void(float)> moved)
{
    if (!m_held) {
        m_held = std::make_shared<Held>();
    }
    Held& held = *m_held;
    const bool same = held.bar && held.visible && shown == held.shown
        && track.min == held.track->min && track.max == held.track->max;
    *held.track = track;
    held.shown = shown;
    held.moved = std::move(moved);
    held.stepped = nullptr;

    auto& layer = surface.layer();
    if (!held.bar) {
        const auto drawn = held.track;
        const glm::vec4 color = glm::mix(palette().chosen_wash, palette().chosen_edge, 0.5F);
        Forma::GeometryFn<glm::vec2> geometry = [drawn, color](glm::vec2 state, std::vector<uint8_t>& out, Forma::Element& element) {
            const Kinesis::AABB2D& area = *drawn;
            const float length = std::clamp(state.y, 0.0F, 1.0F) * area.height();
            const float top = area.max.y - std::clamp(state.x, 0.0F, 1.0F) * (area.height() - length);
            const Kinesis::AABB2D bar { .min = { area.min.x, top - length }, .max = { area.max.x, top } };
            Geo::write_verts(out, Kakshya::to_mesh_vertices(Kinesis::filled_rect(bar, color)));
            element.bounds_hint = area;
            element.contains = {};
        };
        held.bar = Forma::create<glm::vec2>(surface,
            Geo::Form<glm::vec2> { std::move(geometry), Portal::Graphics::PrimitiveTopology::TRIANGLE_STRIP,
                4 * sizeof(Kakshya::MeshVertex) },
            shown);
        const uint32_t id = held.bar->element.id;
        const std::weak_ptr<Held> weak = m_held;
        const auto pointed = [weak](uint32_t, glm::vec2 at) {
            if (const auto self = weak.lock(); self && self->moved) {
                self->moved(along_track(*self->track, self->shown, at.y));
            }
        };
        surface.ctx().on_press(id, IO::MouseButtons::Left, pointed);
        surface.ctx().on_drag(id, IO::MouseButtons::Left, pointed);
        surface.ctx().on_scroll(id, [weak](uint32_t, glm::vec2, double, double dy) {
            if (const auto self = weak.lock(); self && self->stepped) {
                self->stepped(dy > 0.0 ? -1 : 1);
            }
        });
    } else if (!same) {
        held.bar->state->write(shown);
        held.bar->sync(&layer);
    }
    held.visible = true;
    layer.set_visible(held.bar->element.id, true);
    layer.bring_to_front(held.bar->element.id);
}

void Scrollbar::place(Forma::Surface& surface, const Kinesis::AABB2D& track, size_t first, size_t count, size_t fit,
    std::function<void(size_t)> moved)
{
    if (count <= fit) {
        hide(surface);
        return;
    }
    const size_t most = count - fit;
    place(surface, track,
        { static_cast<float>(std::min(first, most)) / static_cast<float>(most), static_cast<float>(fit) / static_cast<float>(count) },
        [moved, most](float at) { moved(static_cast<size_t>(std::lround(at * static_cast<float>(most)))); });
    m_held->stepped = [moved, first, count, fit](int by) { moved(Kinesis::scroll_first(first, by, count, fit)); };
}

void Scrollbar::hide(Forma::Surface& surface)
{
    if (m_held && m_held->bar) {
        m_held->visible = false;
        surface.layer().set_visible(m_held->bar->element.id, false);
    }
}

void Scrollbar::remove(Forma::Surface& surface)
{
    if (m_held && m_held->bar) {
        surface.destroy(m_held->bar->element.id);
    }
    m_held.reset();
}

} // namespace MayaFlux::Yantra::Common::View
