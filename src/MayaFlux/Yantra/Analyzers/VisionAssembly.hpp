#pragma once

#include "MayaFlux/Kakshya/Semantic/MeshAssemblyContainer.hpp"
#include "MayaFlux/Kinesis/Vision/VisionContext.hpp"

/**
 * @file VisionAssembly.hpp
 * @brief The mesh assembly that holds a frame's Vision geometry: how it is written and read back.
 *
 * Positions are image coordinates, 0 to 1 with y down. Everything sits under the root row "frame",
 * whose transform maps image coordinates to view space, so drawing the assembly lands on the frame.
 * Numeric operations read the positions of every source as one stream.
 *
 * Rows and their sources, present when the operation that finds them ran:
 * - "boxes": a mesh with one quad per component, quad i being label i + 1. Its facets hold
 *   MeshAssemblyAttributes with one value per quad: compactness, aspect_ratio,
 *   neighbor_distance_px, and for a class mask class_id and class_confidence. Absent when no
 *   component was found.
 * - "contours": line strips closed by repeating their first point; area, perimeter, parent and
 *   label per strip.
 * - "keypoints": points, the response in Vertex::scalar.
 * - "tracks": points with ids, and velocities that are the movement since the previous frame;
 *   tracked, error and age per point.
 * - "person", one per pose, showing "joints": the points of joint_names in order, confidence in
 *   Vertex::scalar, visible per point, id and box (x, y, w, h) once. Its child "bones" is a line
 *   list of the bones whose two ends are visible.
 *
 * Every reader takes a null assembly and returns nothing.
 */

namespace MayaFlux::Yantra {

/** @brief An assembly holding the root row "frame" and nothing else. */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<Kakshya::MeshAssemblyContainer> make_vision_assembly();

/**
 * @brief Add components and their contours.
 * @param box_values Per quad values of the boxes, each as long as @p boxes.
 */
MAYAFLUX_API void add_vision_elements(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const Kinesis::Vision::BoundingBox> boxes,
    std::span<const Kinesis::Vision::Contour> contours,
    std::vector<Kakshya::SpatialAttribute> box_values = {});

/** @brief Add keypoints. Their scale and angle are not held. */
MAYAFLUX_API void add_vision_keypoints(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const Kinesis::Vision::Keypoint> keypoints);

/** @brief Add tracked points. */
MAYAFLUX_API void add_vision_tracks(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const Kinesis::Vision::TrackResult> tracks);

/** @brief Add one person per pose. */
MAYAFLUX_API void add_vision_poses(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const Kinesis::Vision::Pose> poses);

/** @brief A new assembly with everything @p assembly holds except its people. Null gives an empty one. */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<Kakshya::MeshAssemblyContainer> without_vision_poses(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly);

/** @brief The component boxes, box i with label_id i + 1. */
[[nodiscard]] MAYAFLUX_API std::vector<Kinesis::Vision::BoundingBox> vision_boxes(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly);

/** @brief The contours, without the repeated closing point. */
[[nodiscard]] MAYAFLUX_API std::vector<Kinesis::Vision::Contour> vision_contours(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly);

/** @brief The keypoints. */
[[nodiscard]] MAYAFLUX_API std::vector<Kinesis::Vision::Keypoint> vision_keypoints(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly);

/** @brief The tracked points. */
[[nodiscard]] MAYAFLUX_API std::vector<Kinesis::Vision::TrackResult> vision_tracks(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly);

/** @brief The people, in the order they were added. */
[[nodiscard]] MAYAFLUX_API std::vector<Kinesis::Vision::Pose> vision_poses(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly);

/**
 * @brief One per box value by name, such as "compactness" (float) or "class_id" (uint32_t).
 * @return One per box, or empty when the assembly has no such value of type T.
 */
template <typename T>
[[nodiscard]] std::vector<T> vision_box_values(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly, std::string_view name)
{
    if (!assembly) {
        return {};
    }
    for (const auto& source : assembly->get_data().sources) {
        if (source.name != "boxes") {
            continue;
        }
        const auto* held = source.facets.template get<Kakshya::MeshAssemblyAttributes>();
        if (!held) {
            break;
        }
        for (const auto& attribute : held->values) {
            if (attribute.name == name) {
                const auto* values = std::get_if<std::vector<T>>(&attribute.values);
                return values ? *values : std::vector<T> {};
            }
        }
    }
    return {};
}

} // namespace MayaFlux::Yantra
