#pragma once

#include "VisionInsight.hpp"

namespace MayaFlux::Kakshya {
struct SpatialData;
}

/**
 * @file VisionOverlay.hpp
 * @brief What an analysis found, as coloured line segments any geometry holder can draw.
 */

namespace MayaFlux::Kinesis::Vision {

/** @brief The colour each kind of result is drawn in by vision_overlay. */
struct VisionOverlayColors {
    glm::vec4 boxes { 1.0F, 1.0F, 0.0F, 1.0F };
    glm::vec4 contours { 0.0F, 1.0F, 1.0F, 1.0F };
    glm::vec4 tracked { 0.0F, 1.0F, 0.0F, 1.0F };
    glm::vec4 lost { 1.0F, 0.0F, 0.0F, 1.0F };
    glm::vec4 keypoints { 1.0F, 0.0F, 1.0F, 1.0F };
    glm::vec4 summary { 1.0F, 1.0F, 1.0F, 1.0F };
    glm::vec4 pose { 1.0F, 0.5F, 0.0F, 1.0F };
};

/**
 * @brief Everything @p analysis found, as one LINE_LIST of segments with a colour on each vertex.
 *
 * Drawn: the outline of every box and the closed outline of every contour, each track from where it was to
 * where it is with a cross on it, a cross on every keypoint, the bones between a person's visible joints and
 * a cross on each of them, and the bounds and centroid of the track and keypoint summaries. A kind with no
 * result adds nothing, so a frame that found nothing has no vertices.
 *
 * Positions are image coordinates, 0 to 1 with y down, as the analysis's assembly holds them, so the
 * assembly's frame row places the segments on a view. The crosses are 3 pixels from their centre.
 *
 * It is the frame VisionExtractor draws for Annotate, and it passes to any holder of line geometry whenever
 * the geometry is wanted live:
 * @code
 * lines->write_frame(vision_overlay(analysis, { width, height }));
 * @endcode
 * where lines is a RecordedGeometryBuffer of topology LINE_LIST, whose set_placement takes the frame row's
 * world transform. Other sources of the assembly pass the same way: MeshAssemblyAccess::spatial(source) is a
 * frame for write_frame, and mesh(source) is the mesh of a mesh buffer.
 *
 * @param frame Pixels across and down of the picture the analysis was taken on, which size the crosses.
 * @param colors The colour of each kind.
 */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<Kakshya::SpatialData> vision_overlay(
    const VisionAnalysis& analysis, glm::uvec2 frame, const VisionOverlayColors& colors = {});

} // namespace MayaFlux::Kinesis::Vision
