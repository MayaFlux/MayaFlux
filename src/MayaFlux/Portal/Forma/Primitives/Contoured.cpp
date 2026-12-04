#include "Contoured.hpp"


#include "MayaFlux/Kinesis/Geometry2D.hpp"

namespace MayaFlux::Portal::Forma::Geometry {

namespace {

    std::vector<glm::vec2> shifted(std::span<const glm::vec2> ring, glm::vec2 by)
    {
        std::vector<glm::vec2> out(ring.begin(), ring.end());
        for (auto& point : out)
            point += by;
        return out;
    }

}

RingDraw filled(glm::vec4 color, glm::vec2 shift)
{
    return [color, shift](std::span<const glm::vec2> ring, glm::vec2 unit, std::vector<Kakshya::Vertex>& out) {
        const auto verts = Kinesis::fill_polygon(shifted(ring, shift * unit), color);
        out.insert(out.end(), verts.begin(), verts.end());
    };
}

RingDraw banded(float from, float to, std::function<glm::vec4(glm::vec2, float)> shade, glm::vec2 shift)
{
    return [from, to, shade = std::move(shade), shift](
               std::span<const glm::vec2> ring, glm::vec2 unit, std::vector<Kakshya::Vertex>& out) {
        const auto normals = Kinesis::ring_normals(ring, unit);
        if (!shade || normals.empty())
            return;

        std::vector<glm::vec4> first(normals.size());
        std::vector<glm::vec4> second(normals.size());
        for (size_t i = 0; i < normals.size(); ++i) {
            first[i] = shade(normals[i], 0.F);
            second[i] = shade(normals[i], 1.F);
        }

        const auto moved = shifted(ring, shift * unit);
        const auto verts = Kinesis::ring_band(
            Kinesis::offset_ring(moved, from, unit), Kinesis::offset_ring(moved, to, unit), first, second);
        out.insert(out.end(), verts.begin(), verts.end());
    };
}

void draw_contour(std::span<const glm::vec2> ring, std::span<const RingDraw> draws,
    glm::vec2 unit, std::vector<uint8_t>& out, Element& element)
{
    std::vector<Kakshya::Vertex> verts;
    for (const auto& draw : draws) {
        if (draw)
            draw(ring, unit, verts);
    }
    write_verts(out, Kakshya::to_mesh_vertices(verts, { 0.F, 0.F }));

    element.contains = [held = std::vector<glm::vec2>(ring.begin(), ring.end())](glm::vec2 point) {
        return Kinesis::ring_contains(held, point);
    };
    if (ring.empty()) {
        element.bounds_hint.reset();
        return;
    }

    Kinesis::AABB2D box { .min = ring.front(), .max = ring.front() };
    for (const auto& point : ring) {
        box.min = glm::min(box.min, point);
        box.max = glm::max(box.max, point);
    }
    element.bounds_hint = box;
}

} // namespace MayaFlux::Portal::Forma::Geometry
