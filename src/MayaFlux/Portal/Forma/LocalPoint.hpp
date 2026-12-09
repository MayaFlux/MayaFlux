#pragma once

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Kinesis/Viewport/ViewTransform.hpp"

namespace MayaFlux::Kakshya {
struct MeshData;
}

namespace MayaFlux::Kinesis {
class BoxHierarchy;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief An Element::to_local for the z = 0 plane of a placed model.
 *
 * The result's x and y are plane coordinates, matching a Surface drawn with
 * view * model, and z is the distance along the pointer ray. Only the
 * side local +z points to can be hit.
 *
 * @param view  View the plane is drawn with, read on each event.
 * @param model Placement of the plane, read on each event.
 */
[[nodiscard]] MAYAFLUX_API std::function<std::optional<glm::vec3>(glm::vec2)> plane_to_local(
    std::function<Kinesis::ViewTransform()> view,
    std::function<glm::mat4()> model);

/**
 * @brief An Element::to_local for a mesh that shows an image across its UVs.
 *
 * The hit UV is mapped into @p bounds, v running down, so for a host element
 * with those bounds Surface::route_input_from() lands on the texel the mesh
 * shows there. z is the distance along the pointer ray. Either face can
 * be hit.
 *
 * @param view   View the mesh is drawn with, read on each event.
 * @param model  Placement of the mesh, read on each event.
 * @param mesh   Mesh with the canonical 72 byte vertex layout, read on each
 *               event. Another layout is reported once and never hit.
 * @param bounds The host element's rectangle.
 */
[[nodiscard]] MAYAFLUX_API std::function<std::optional<glm::vec3>(glm::vec2)> mesh_to_local(
    std::function<Kinesis::ViewTransform()> view,
    std::function<glm::mat4()> model,
    const std::shared_ptr<const Kakshya::MeshData>& mesh,
    Kinesis::AABB2D bounds);

/**
 * @brief mesh_to_local for a large mesh that does not move, finding the
 *        triangle through a hierarchy instead of testing every one.
 *
 * @param hierarchy Built with Kinesis::triangle_boxes from this mesh. Rebuild it
 *                  and call again when the mesh changes. One built for another
 *                  number of triangles is never hit.
 */
[[nodiscard]] MAYAFLUX_API std::function<std::optional<glm::vec3>(glm::vec2)> mesh_to_local(
    std::function<Kinesis::ViewTransform()> view,
    std::function<glm::mat4()> model,
    const std::shared_ptr<const Kakshya::MeshData>& mesh,
    const std::shared_ptr<const Kinesis::BoxHierarchy>& hierarchy,
    Kinesis::AABB2D bounds);

/**
 * @brief An Element::to_local for a set of points: hits where the pointer's ray
 *        passes within a tolerance of one of them.
 *
 * The result's x and y are the screen position itself and z is the distance
 * along the pointer ray to the point found, so the set competes by depth with
 * every other element. A callback finds the point again with
 * Kinesis::ray_nearest() on the same ray. Give the host element bounds that
 * hold the whole screen, such as Surface::full().
 *
 * @code
 * host.with_bounds(surface.full())
 *     .with_to_local(points_to_local(view, [] { return glm::mat4(1.0F); }, positions, 0.05F));
 * @endcode
 *
 * @param view      View the points are seen with, read on each event.
 * @param model     Placement of the points, read on each event.
 * @param points    Positions before the placement, read on each event, so moving
 *                  them in place moves what is hit.
 * @param tolerance Farthest a point may be from the ray, in the units of the positions.
 */
[[nodiscard]] MAYAFLUX_API std::function<std::optional<glm::vec3>(glm::vec2)> points_to_local(
    std::function<Kinesis::ViewTransform()> view,
    std::function<glm::mat4()> model,
    const std::shared_ptr<const std::vector<glm::vec3>>& points,
    float tolerance);

} // namespace MayaFlux::Portal::Forma
