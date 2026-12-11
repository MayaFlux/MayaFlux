#include "VisionOverlay.hpp"

#include "VisionAssembly.hpp"

#include "MayaFlux/Kakshya/NDData/SpatialData.hpp"
#include "MayaFlux/Kakshya/Semantic/MeshAssemblyContainer.hpp"
#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"

namespace MayaFlux::Kinesis::Vision {

namespace {

    using Kakshya::Vertex;

    class Segments {
    public:
        explicit Segments(glm::vec2 half)
            : m_half(half)
        {
        }

        void line(glm::vec2 a, glm::vec2 b, const glm::vec4& color)
        {
            m_vertices.push_back({ .position = { a.x, a.y, 0.0F }, .color = color });
            m_vertices.push_back({ .position = { b.x, b.y, 0.0F }, .color = color });
        }

        void rect(const AABB2D& box, const glm::vec4& color)
        {
            const glm::vec2 top_left = box.min;
            const glm::vec2 top_right { box.max.x, box.min.y };
            const glm::vec2 bottom_right = box.max;
            const glm::vec2 bottom_left { box.min.x, box.max.y };
            line(top_left, top_right, color);
            line(top_right, bottom_right, color);
            line(bottom_right, bottom_left, color);
            line(bottom_left, top_left, color);
        }

        void cross(glm::vec2 centre, const glm::vec4& color)
        {
            line({ centre.x - m_half.x, centre.y }, { centre.x + m_half.x, centre.y }, color);
            line({ centre.x, centre.y - m_half.y }, { centre.x, centre.y + m_half.y }, color);
        }

        [[nodiscard]] std::vector<Vertex> take() { return std::move(m_vertices); }

    private:
        glm::vec2 m_half;
        std::vector<Vertex> m_vertices;
    };

} // namespace

std::shared_ptr<Kakshya::SpatialData> vision_overlay(
    const VisionAnalysis& analysis, glm::uvec2 frame, const VisionOverlayColors& colors)
{
    Segments segments({ 3.0F / static_cast<float>(std::max(frame.x, 1U)), 3.0F / static_cast<float>(std::max(frame.y, 1U)) });

    for (const auto& box : vision_boxes(analysis.assembly)) {
        segments.rect(box, colors.boxes);
    }

    for (const auto& contour : vision_contours(analysis.assembly)) {
        const auto count = contour.points.size();
        for (size_t i = 0; count > 1 && i < count; ++i) {
            segments.line(contour.points[i], contour.points[(i + 1) % count], colors.contours);
        }
    }

    if (const auto tracks = vision_tracks(analysis.assembly); !tracks.empty()) {
        for (const auto& track : tracks) {
            const auto& color = track.tracked ? colors.tracked : colors.lost;
            segments.line(track.previous, track.position, color);
            segments.cross(track.position, color);
        }
        if (analysis.track_objects) {
            segments.rect(analysis.track_objects->bounds, colors.summary);
            segments.cross(analysis.track_objects->centroid, colors.summary);
        }
    }

    if (const auto keypoints = vision_keypoints(analysis.assembly); !keypoints.empty()) {
        for (const auto& keypoint : keypoints) {
            segments.cross(keypoint.position, colors.keypoints);
        }
        if (analysis.detect_features) {
            segments.rect(analysis.detect_features->bounds, colors.summary);
        }
    }

    if (analysis.assembly) {
        for (const auto& source : analysis.assembly->get_data().sources) {
            const auto* held = source.name == "bones" ? std::get_if<Kakshya::SpatialData>(&source.geometry) : nullptr;
            for (size_t i = 0; held && i + 1 < held->vertices.size(); i += 2) {
                segments.line(glm::vec2(held->vertices[i].position), glm::vec2(held->vertices[i + 1].position), colors.pose);
            }
        }
    }

    for (const auto& person : vision_poses(analysis.assembly)) {
        const auto visible = vision_values<uint32_t>(*person, "visible");
        for (size_t i = 0; i < person->vertices.size() && i < visible.size(); ++i) {
            if (visible[i] != 0U) {
                segments.cross(glm::vec2(person->vertices[i].position), colors.pose);
            }
        }
    }

    auto out = std::make_shared<Kakshya::SpatialData>();
    out->topology = Portal::Graphics::PrimitiveTopology::LINE_LIST;
    out->vertices = segments.take();
    out->vertex_counts_per_curve.assign(out->vertices.size() / 2, 2);
    for (const auto& column : Kakshya::VertexLayout::for_raw().attributes) {
        if (column.offset_in_vertex == offsetof(Vertex, color)) {
            out->layout.attributes.push_back(column);
            out->layout.stride_bytes = sizeof(Vertex);
        }
    }
    return out;
}

} // namespace MayaFlux::Kinesis::Vision
