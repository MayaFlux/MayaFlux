#pragma once

#include "Features.hpp"

/**
 * @file OpticalFlow.hpp
 * @brief Sparse optical flow via Lucas-Kanade tracker.
 *
 * Pure functions. No MayaFlux type dependencies.
 *
 * ## Conventions
 * - All inputs are single-channel normalised float in [0, 1]
 * - w and h are pixel dimensions; caller ensures span size == w * h
 * - Keypoint positions are normalised to [0, 1]
 * - window_radius is the half-size of the tracking window in pixels
 * - Points that fail to track are returned at their previous position
 *   with tracked = false
 * - Parallelism handled internally via std::execution::par_unseq
 */

namespace MayaFlux::Kinesis::Vision {

/**
 * @brief Result for a single tracked point.
 */
struct TrackResult {
    glm::vec2 position; ///< Tracked position in normalised [0, 1] coordinates.
    float error; ///< Residual photometric error after convergence. A learned tracker gives 1 minus the probability that the point is visible.
    bool tracked; ///< False if tracking failed or diverged.
    glm::vec2 previous { 0.0F }; ///< Position of the point in the previous frame, normalised [0, 1].
    uint32_t id { 0 }; ///< Stable identifier of a persistent track. Zero for stateless trackers.
    uint32_t age { 0 }; ///< Frames the track was successfully followed before this one.
};

/**
 * @brief Track keypoints from prev_gray to curr_gray via Lucas-Kanade.
 *
 * For each input point, solves the Lucas-Kanade optical flow equation
 * within a window_radius x window_radius patch using iterative
 * Newton-Raphson refinement. Iteration stops when the displacement
 * update falls below 0.03 pixels or max_iterations is reached.
 *
 * A point is marked tracked=false if:
 *   - The structure tensor within its window is near-singular
 *     (min eigenvalue below eigen_threshold)
 *   - The tracked position moves outside the image boundary
 *   - The residual error after convergence exceeds error_threshold
 *   - An enabled backward check misses the source by more than
 *     forward_backward_threshold pixels
 *
 * prev_points and the returned vector have the same length and order.
 * Callers should discard points where tracked == false before passing
 * to subsequent frames.
 *
 * @param prev_gray       Previous frame, single-channel float, size w * h.
 * @param curr_gray       Current frame, single-channel float, size w * h.
 * @param w               Image width in pixels.
 * @param h               Image height in pixels.
 * @param prev_points     Points to track in normalised [0, 1] coordinates.
 * @param window_radius   Half-size of the tracking patch in pixels.
 * @param max_iterations  Maximum Newton-Raphson iterations per point.
 * @param eigen_threshold Minimum eigenvalue for structure tensor validity.
 * @param error_threshold Maximum residual error to accept a track.
 * @param forward_backward_threshold Maximum return error in pixels; zero disables the check.
 * @return                One point per input point, same order, as track_data lays it out.
 */
[[nodiscard]] MAYAFLUX_API Kakshya::SpatialData track_keypoints(
    std::span<const float> prev_gray,
    std::span<const float> curr_gray,
    uint32_t w, uint32_t h,
    std::span<const glm::vec2> prev_points,
    uint32_t window_radius = 7,
    uint32_t max_iterations = 20,
    float eigen_threshold = 1e-4F,
    float error_threshold = 0.3F,
    float forward_backward_threshold = 0.0F);

/**
 * @brief Track keypoints using a pre-computed Sobel gradient of prev_gray.
 *
 * Identical to the four-parameter overload but accepts caller-supplied dx
 * and dy of the previous frame, avoiding recomputation when the gradient
 * is already cached. dx and dy must be the Sobel gradient of prev_gray
 * at the same w x h resolution.
 *
 * @param prev_gray  Previous frame, single-channel float, size w * h.
 * @param curr_gray  Current frame, single-channel float, size w * h.
 * @param grad_dx    Horizontal Sobel gradient of prev_gray, size w * h.
 * @param grad_dy    Vertical Sobel gradient of prev_gray, size w * h.
 * @param w          Image width in pixels.
 * @param h          Image height in pixels.
 * @param prev_points Points to track in normalised [0, 1] coordinates.
 * @param window_radius   Half-size of the tracking patch in pixels.
 * @param max_iterations  Maximum Newton-Raphson iterations per point.
 * @param eigen_threshold Minimum eigenvalue for structure tensor validity.
 * @param error_threshold Maximum residual error to accept a track.
 * @param forward_backward_threshold Maximum return error in pixels; zero disables the check.
 * @return One point per input point, same order, as track_data lays it out.
 */
[[nodiscard]] MAYAFLUX_API Kakshya::SpatialData track_keypoints(
    std::span<const float> prev_gray,
    std::span<const float> curr_gray,
    std::span<const float> grad_dx,
    std::span<const float> grad_dy,
    uint32_t w, uint32_t h,
    std::span<const glm::vec2> prev_points,
    uint32_t window_radius = 7,
    uint32_t max_iterations = 20,
    float eigen_threshold = 1e-4F,
    float error_threshold = 0.3F,
    float forward_backward_threshold = 0.0F);

} // namespace MayaFlux::Kinesis::Vision
