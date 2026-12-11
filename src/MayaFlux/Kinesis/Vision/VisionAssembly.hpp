#pragma once

#include "MayaFlux/Kakshya/Semantic/MeshAssemblyContainer.hpp"
#include "VisionContext.hpp"

#include "MayaFlux/Kakshya/NDData/SpatialData.hpp"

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
 * - "person", one per pose, showing "joints": the pose's 17 or 133 points in joint_name order,
 *   confidence in Vertex::scalar, visible per point, id and box (min x, min y, max x, max y) once.
 *   Under it are one row per joint, named by joint_name, in the hierarchy of joint_parents and
 *   listed as a skeleton, and "bones", a line list of the bones whose two ends are visible. The
 *   joint rows are where the joints were found; the points are what readers and numeric operations
 *   take.
 *
 * Every reader takes a null assembly and returns nothing.
 */

namespace MayaFlux::Kinesis::Vision {

/**
 * @brief The transform of the root row "frame": image coordinates, 0 to 1 with y down, to view space, -1 to 1 with y up.
 *
 * What a geometry holder is placed by (RecordedGeometryBuffer::set_placement) to draw the assembly's positions on
 * the frame they were found in.
 */
[[nodiscard]] MAYAFLUX_API glm::mat4 vision_image_to_view();

/**
 * @brief The points or curves source called @p name as a frame any line or point holder takes, without a copy.
 *
 * "contours", "keypoints", "tracks", "joints" and "bones" are the names the layout above gives. The frame keeps the
 * assembly alive, and the assembly is not changed once an analysis has answered it.
 *
 * @code
 * points->write_frame(vision_source(result, "keypoints"));
 * @endcode
 *
 * @return Null for a null assembly, a source that is not points or curves, or no such source.
 */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<const Kakshya::SpatialData> vision_source(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly, std::string_view name);

/** @brief As above, for what a step left in @p result. Null when the step did not run. */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<const Kakshya::SpatialData> vision_source(
    const VisionResult& result, std::string_view name);

/** @brief The contours a step left in @p result. Empty when it did not run or found none. */
[[nodiscard]] MAYAFLUX_API std::vector<Kinesis::Vision::Contour> vision_contours(const VisionResult& result);

/** @brief The keypoints a step left in @p result. Empty when it did not run or found none. */
[[nodiscard]] MAYAFLUX_API std::vector<Kinesis::Vision::Keypoint> vision_keypoints(const VisionResult& result);

/** @brief The tracks a step left in @p result. Empty when it did not run or found none. */
[[nodiscard]] MAYAFLUX_API std::vector<Kinesis::Vision::TrackResult> vision_tracks(const VisionResult& result);

/** @brief An assembly holding the root row "frame" and nothing else. */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<Kakshya::MeshAssemblyContainer> make_vision_assembly();

/**
 * @brief Add the components' boxes, one quad each, quad i being label i + 1.
 * @param box_values Per quad values of the boxes, each as long as @p boxes. Nothing is added for no boxes.
 */
MAYAFLUX_API void add_vision_boxes(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const AABB2D> boxes,
    std::vector<Kakshya::SpatialAttribute> box_values = {});

/** @brief Add contours. The source is added even when there are none, so a run that found none can be told from none that ran. */
MAYAFLUX_API void add_vision_contours(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const Kinesis::Vision::Contour> contours);

/**
 * @brief Contours as one curves frame, closed by repeating each first point, with area, perimeter, parent and label
 *        per curve.
 */
[[nodiscard]] MAYAFLUX_API Kakshya::SpatialData contour_data(std::span<const Kinesis::Vision::Contour> contours);

/** @brief Keypoints as one points frame, the response in Vertex::scalar. */
[[nodiscard]] MAYAFLUX_API Kakshya::SpatialData keypoint_data(std::span<const Kinesis::Vision::Keypoint> keypoints);

/** @brief Tracks as one points frame: ids, velocities that are the movement since the previous frame, tracked, error and age. */
[[nodiscard]] MAYAFLUX_API Kakshya::SpatialData track_data(std::span<const Kinesis::Vision::TrackResult> tracks);

/** @brief The contours of a frame contour_data made, without the repeated closing point. */
[[nodiscard]] MAYAFLUX_API std::vector<Kinesis::Vision::Contour> contours_of(const Kakshya::SpatialData& data);

/** @brief The keypoints of a frame keypoint_data made. */
[[nodiscard]] MAYAFLUX_API std::vector<Kinesis::Vision::Keypoint> keypoints_of(const Kakshya::SpatialData& data);

/** @brief The tracks of a frame track_data made. */
[[nodiscard]] MAYAFLUX_API std::vector<Kinesis::Vision::TrackResult> tracks_of(const Kakshya::SpatialData& data);

/**
 * @brief Show a points or curves frame in the assembly under @p name, below the frame row.
 *
 * What the algorithms and the executors answer goes in as it is: "contours", "keypoints" and "tracks" are
 * the names the readers look for.
 */
MAYAFLUX_API void add_vision_points(Kakshya::MeshAssemblyContainer& assembly, Kakshya::SpatialData data, const std::string& name);

/** @brief Add keypoints. */
MAYAFLUX_API void add_vision_keypoints(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const Kinesis::Vision::Keypoint> keypoints);

/** @brief Add tracked points. */
MAYAFLUX_API void add_vision_tracks(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const Kinesis::Vision::TrackResult> tracks);

/**
 * @brief One person's joints as a points frame, as the layout above says, with id 0 and no box.
 * @param joints Position x and y in image coordinates, and confidence.
 * @param min_confidence Least confidence at which a joint is visible.
 */
[[nodiscard]] MAYAFLUX_API Kakshya::SpatialData person_data(std::span<const glm::vec3> joints, float min_confidence);

/** @brief Set the id and box of a frame person_data made. */
MAYAFLUX_API void set_person(Kakshya::SpatialData& person, uint32_t id, const AABB2D& box);

/** @brief Add one person per frame: its points, its joint rows and their skeleton, and its bones. */
MAYAFLUX_API void add_vision_poses(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const Kakshya::SpatialData> people);

/** @brief Whether @p assembly holds a source called @p name, even an empty one. */
[[nodiscard]] MAYAFLUX_API bool has_vision_source(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly, std::string_view name);

/** @brief Add every source of @p from to @p assembly, each shown under the frame row. A null @p from adds nothing. */
MAYAFLUX_API void add_vision_sources(Kakshya::MeshAssemblyContainer& assembly,
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& from);

/** @brief A new assembly with everything @p assembly holds except its people. Null gives an empty one. */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<Kakshya::MeshAssemblyContainer> without_vision_poses(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly);

/** @brief The component boxes, box i being label i + 1. */
[[nodiscard]] MAYAFLUX_API std::vector<AABB2D> vision_boxes(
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

/** @brief The joint points of each person, in the order they were added, without a copy. */
[[nodiscard]] MAYAFLUX_API std::vector<std::shared_ptr<const Kakshya::SpatialData>> vision_poses(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly);

/** @brief The values of a frame's attribute @p name, such as "visible" (uint32_t). Empty when it has none of type T. */
template <typename T>
[[nodiscard]] std::span<const T> vision_values(const Kakshya::SpatialData& data, std::string_view name)
{
    for (const auto& attribute : data.attributes) {
        if (attribute.name == name) {
            const auto* values = std::get_if<std::vector<T>>(&attribute.values);
            return values ? std::span<const T>(*values) : std::span<const T> {};
        }
    }
    return {};
}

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

} // namespace MayaFlux::Kinesis::Vision
