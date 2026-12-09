#pragma once

#include "Frustum.hpp"

namespace MayaFlux::Kinesis {

/**
 * @brief Rotate a viewpoint rigidly about a point.
 *
 * The centre keeps its image and its distance from the eye. Elevation stops
 * 1 degree short of looking along @p axis.
 *
 * @param view      Viewpoint to start from.
 * @param centre    Point held fixed.
 * @param azimuth   Radians about @p axis, by the right hand rule.
 * @param elevation Radians toward @p axis.
 * @param axis      Reference direction, any nonzero length.
 */
[[nodiscard]] MAYAFLUX_API Viewpoint rotate_viewpoint_about(
    const Viewpoint& view, const glm::vec3& centre,
    float azimuth, float elevation,
    const glm::vec3& axis = { 0.0F, 1.0F, 0.0F });

/** @brief rotate_viewpoint_about the eye itself, which stays where it is. */
[[nodiscard]] MAYAFLUX_API Viewpoint rotate_viewpoint(
    const Viewpoint& view, float azimuth, float elevation,
    const glm::vec3& axis = { 0.0F, 1.0F, 0.0F });

/**
 * @brief Translate parallel to the image plane until a point has a given image.
 *
 * An aspect or frustum that cannot be imaged leaves the viewpoint unchanged, as
 * it does for scale_viewpoint_window.
 *
 * @param view   Viewpoint to start from.
 * @param point  Point. Behind a perspective eye the viewpoint is returned unchanged.
 * @param ndc    Image to give it, x and y in [-1, 1], +y up.
 * @param aspect Width over height of the destination.
 */
[[nodiscard]] MAYAFLUX_API Viewpoint translate_viewpoint_to_image(
    const Viewpoint& view, const glm::vec3& point, glm::vec2 ndc, float aspect);

/**
 * @brief Move the eye a fraction of the way to a point, keeping orientation.
 *
 * A negative fraction moves away. A fraction of 1 or more returns the
 * viewpoint unchanged.
 */
[[nodiscard]] MAYAFLUX_API Viewpoint translate_viewpoint_toward(
    const Viewpoint& view, const glm::vec3& point, float fraction);

/**
 * @brief Scale the eye's distance from a point, within limits, keeping orientation.
 *
 * The eye moves along the line to @p centre until its distance is @p factor
 * times the present one, held to [nearest, farthest]; nearest wins if the limits
 * cross, and a factor of 0 or less goes to nearest. The eye never reaches the
 * point, so nearest must be positive. The frustum is untouched, so an orthographic
 * window is scaled by the returned ratio, as scale_viewpoint_window does.
 *
 * @param view     Viewpoint to start from.
 * @param centre   Point the distance is measured to.
 * @param factor   New distance over the present one.
 * @param nearest  Least distance allowed.
 * @param farthest Greatest distance allowed.
 * @return The moved viewpoint, and the new distance over the old (1 if nothing
 *         moved, including when the eye is at @p centre).
 */
[[nodiscard]] MAYAFLUX_API std::pair<Viewpoint, float> scale_viewpoint_distance(
    const Viewpoint& view, const glm::vec3& centre,
    float factor, float nearest, float farthest);

/**
 * @brief Scale the frustum window, keeping what is imaged at @p ndc there.
 *
 * @param view   Viewpoint to start from.
 * @param factor Ratio of new size to old. Non-positive returns the viewpoint unchanged.
 * @param ndc    Fixed point of the scaling on screen.
 * @param aspect Width over height of the destination.
 */
[[nodiscard]] MAYAFLUX_API Viewpoint scale_viewpoint_window(
    const Viewpoint& view, float factor, glm::vec2 ndc, float aspect);

/**
 * @brief Translate by a displacement in the viewpoint's own frame.
 * @param view         Viewpoint to start from.
 * @param displacement Distances along right, up and backward.
 */
[[nodiscard]] MAYAFLUX_API Viewpoint translate_viewpoint(
    const Viewpoint& view, const glm::vec3& displacement);

/**
 * @brief Look along a direction at a point, keeping its distance.
 *
 * The result is level with respect to @p axis. Along the axis itself the
 * present right direction is kept.
 *
 * @param view      Viewpoint to start from.
 * @param centre    Point to put straight ahead.
 * @param direction View direction wanted. Zero returns the viewpoint unchanged.
 * @param axis      Reference direction, any nonzero length.
 */
[[nodiscard]] MAYAFLUX_API Viewpoint align_viewpoint(
    const Viewpoint& view, const glm::vec3& centre, const glm::vec3& direction,
    const glm::vec3& axis = { 0.0F, 1.0F, 0.0F });

/**
 * @brief The viewpoint a fraction of the way from one to another.
 *
 * The position moves in a straight line and the orientation turns the short way
 * round at a constant rate. The window, near and far of the frustum are mixed;
 * its fit and whether it is orthographic change at the halfway point.
 *
 * @param from Viewpoint at 0.
 * @param to   Viewpoint at 1.
 * @param t    Fraction, clamped to [0, 1].
 */
[[nodiscard]] MAYAFLUX_API Viewpoint mix_viewpoints(const Viewpoint& from, const Viewpoint& to, float t);

} // namespace MayaFlux::Kinesis
