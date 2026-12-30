#include "Scrollbar.hpp"

#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Kinesis/GeometryPrimitives.hpp"
#include "MayaFlux/Kinesis/Viewport/ScrollState.hpp"
#include "MayaFlux/Portal/Forma/Context.hpp"
#include "MayaFlux/Portal/Forma/Layer.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Palette.hpp"
#include "MayaFlux/Portal/Forma/Tend.hpp"

namespace MayaFlux::Portal::Forma {

struct Scrollbar::Held {
    std::shared_ptr<Kinesis::AABB2D> track { std::make_shared<Kinesis::AABB2D>() };
    glm::vec2 shown { 0.0F, 1.0F };
    std::function<void(float)> moved;
    std::function<void(int)> stepped;
    std::optional<Mapped<glm::vec2>> bar;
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

void Scrollbar::place(Surface& surface, const Kinesis::AABB2D& track, glm::vec2 shown, std::function<void(float)> moved)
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
        const auto look = Pastelle::make_palette();
        const glm::vec4 color = m_color.value_or(glm::mix(look.chosen_wash, look.chosen_edge, 0.5F));
        GeometryFn<glm::vec2> geometry = [drawn, color](glm::vec2 state, std::vector<uint8_t>& out, Element& element) {
            const Kinesis::AABB2D& area = *drawn;
            const float length = std::clamp(state.y, 0.0F, 1.0F) * area.height();
            const float top = area.max.y - std::clamp(state.x, 0.0F, 1.0F) * (area.height() - length);
            const Kinesis::AABB2D bar { .min = { area.min.x, top - length }, .max = { area.max.x, top } };
            Geometry::write_verts(out, Kakshya::to_mesh_vertices(Kinesis::filled_rect(bar, color)));
            element.bounds_hint = area;
            element.contains = {};
        };
        held.bar = create<glm::vec2>(surface,
            Geometry::Form<glm::vec2> { std::move(geometry), Graphics::PrimitiveTopology::TRIANGLE_STRIP,
                4 * sizeof(Kakshya::MeshVertex) },
            shown);
        const uint32_t id = held.bar->element.id;
        if (auto* placed = layer.get(id)) {
            placed->name = "scrollbar";
        }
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

void Scrollbar::place(Surface& surface, const Kinesis::AABB2D& track, size_t first, size_t count, size_t fit,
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

void Scrollbar::hide(Surface& surface)
{
    if (m_held && m_held->bar) {
        m_held->visible = false;
        surface.layer().set_visible(m_held->bar->element.id, false);
    }
}

void Scrollbar::remove(Surface& surface)
{
    if (m_held && m_held->bar) {
        surface.destroy(m_held->bar->element.id);
    }
    m_held.reset();
}

} // namespace MayaFlux::Portal::Forma
