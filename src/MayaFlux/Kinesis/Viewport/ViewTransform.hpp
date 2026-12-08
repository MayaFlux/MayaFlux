#pragma once

#include <glm/gtc/matrix_transform.hpp>

namespace MayaFlux::Kinesis {

/**
 * @struct ViewTransform
 * @brief View and projection matrices as a named push constant slot
 *
 * Two glm::mat4 fields (128 bytes total) that map directly to a vertex
 * shader push constant block. No Camera class, no scene graph, no
 * transform hierarchy. The third dimension is not special: it is a
 * push constant slot that the user may optionally supply, which
 * enables depth testing and provides view/projection matrices to the
 * vertex shader.
 *
 * Construction uses free functions (look_at, perspective, ortho) or
 * direct assignment. Both matrices can be driven by signal graph node
 * outputs for audio-reactive or algorithmically controlled viewpoints.
 */
struct ViewTransform {
    glm::mat4 view { 1.0F };
    glm::mat4 projection { 1.0F };
};

static_assert(sizeof(ViewTransform) == 128,
    "ViewTransform must be exactly 128 bytes (Vulkan minimum push constant size)");

/**
 * @brief Packed view, projection, and geometry matrices for rendering.
 *
 * Geometry acts first; all matrices default to identity.
 */
struct RenderTransform {
    ViewTransform view_transform {};
    glm::mat4 geometry { 1.0F };
};

static_assert(sizeof(RenderTransform) == 3 * sizeof(glm::mat4));

/**
 * @brief Construct view matrix from eye position, target, and up vector
 * @param eye Observer position in source space
 * @param target Point the observer is looking at
 * @param up Up direction (default: positive Y)
 * @return ViewTransform with view matrix set, projection identity
 */
[[nodiscard]] inline ViewTransform look_at(
    const glm::vec3& eye,
    const glm::vec3& target,
    const glm::vec3& up = glm::vec3(0.0F, 1.0F, 0.0F))
{
    return { .view = glm::lookAt(eye, target, up) };
}

/**
 * @brief Construct perspective projection matrix
 * @param fov_radians Vertical field of view in radians
 * @param aspect Width / height aspect ratio
 * @param near Near clip plane distance
 * @param far Far clip plane distance
 * @return ViewTransform with projection matrix set, view identity
 */
[[nodiscard]] inline ViewTransform perspective(
    float fov_radians,
    float aspect,
    float near,
    float far)
{
    return { .projection = glm::perspectiveRH_ZO(fov_radians, aspect, near, far) };
}

/**
 * @brief Construct orthographic projection matrix
 * @param left Left clipping plane
 * @param right Right clipping plane
 * @param bottom Bottom clipping plane
 * @param top Top clipping plane
 * @param near Near clipping plane (default: -1.0)
 * @param far Far clipping plane (default: 1.0)
 * @return ViewTransform with projection matrix set, view identity
 */
[[nodiscard]] inline ViewTransform ortho(
    float left, float right,
    float bottom, float top,
    float near = -1.0F, float far = 1.0F)
{
    return { .projection = glm::orthoRH_ZO(left, right, bottom, top, near, far) };
}

/**
 * @brief Construct complete ViewTransform from look-at and perspective parameters
 * @param eye Observer position in source space
 * @param target Point the observer is looking at
 * @param fov_radians Vertical field of view in radians
 * @param aspect Width / height aspect ratio
 * @param near Near clip plane distance
 * @param far Far clip plane distance
 * @param up Up direction (default: positive Y)
 * @return ViewTransform with both view and projection matrices set
 */
[[nodiscard]] inline ViewTransform look_at_perspective(
    const glm::vec3& eye,
    const glm::vec3& target,
    float fov_radians,
    float aspect,
    float near,
    float far,
    const glm::vec3& up = glm::vec3(0.0F, 1.0F, 0.0F))
{
    return {
        .view = glm::lookAt(eye, target, up),
        .projection = glm::perspectiveRH_ZO(fov_radians, aspect, near, far)
    };
}

/**
 * @brief A placement whose z = 0 plane faces a view, at a position.
 *
 * The plane lies parallel to the view's image plane, its x and y along the
 * view's right and up, so it is seen face on and upright from wherever the
 * view is; +z points back toward the viewer. Every plane placed this way under
 * one view is turned alike. Scale is the caller's: multiply the result by one.
 *
 * @param position Where the plane's origin goes, in the space the view takes points from.
 * @param view     The view it faces; its projection is not read.
 */
[[nodiscard]] inline glm::mat4 facing_placement(const glm::vec3& position, const ViewTransform& view)
{
    const glm::mat3 turned = glm::inverse(glm::mat3(view.view));
    return {
        glm::vec4(glm::normalize(turned[0]), 0.0F),
        glm::vec4(glm::normalize(turned[1]), 0.0F),
        glm::vec4(glm::normalize(turned[2]), 0.0F),
        glm::vec4(position, 1.0F),
    };
}

/**
 * @brief Convert window pixel coordinates to NDC.
 * @param window_x   X in window space [0, width]
 * @param window_y   Y in window space [0, height] (top-left origin)
 * @param width      Window width in pixels
 * @param height     Window height in pixels
 * @return NDC (x, y, 0) in [-1, +1], center origin, +Y up
 */
[[nodiscard]] inline glm::vec3 to_ndc(
    double window_x, double window_y,
    uint32_t width, uint32_t height)
{
    return {
        (static_cast<float>(window_x) / static_cast<float>(width)) * 2.0F - 1.0F,
        1.0F - (static_cast<float>(window_y) / static_cast<float>(height)) * 2.0F,
        0.0F
    };
}

/**
 * @brief Convert window pixel coordinates to NDC, corrected for aspect ratio.
 *
 * The shorter dimension maps to [-1, +1]; the longer dimension extends beyond.
 * Circles drawn in NDC space remain circular in window space.
 */
[[nodiscard]] inline glm::vec3 to_ndc_aspect(
    double window_x, double window_y,
    uint32_t width, uint32_t height)
{
    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    float x = (static_cast<float>(window_x) / static_cast<float>(width)) * 2.0F - 1.0F;
    float y = 1.0F - (static_cast<float>(window_y) / static_cast<float>(height)) * 2.0F;
    if (aspect >= 1.0F) {
        x *= aspect; // width is longer: extend X beyond [-1,+1]
    } else {
        y /= aspect; // height is longer: extend Y beyond [-1,+1]
    }
    return { x, y, 0.0F };
}

/**
 * @brief Convert NDC to window pixel coordinates.
 * @param ndc   NDC position (z ignored)
 * @param width  Window width in pixels
 * @param height Window height in pixels
 * @return Window coordinates (top-left origin, +Y down)
 */
[[nodiscard]] inline glm::vec2 to_window(
    const glm::vec3& ndc,
    uint32_t width, uint32_t height)
{
    return {
        (ndc.x + 1.0F) * 0.5F * static_cast<float>(width),
        (1.0F - ndc.y) * 0.5F * static_cast<float>(height)
    };
}

/**
 * @brief Aspect ratio from pixel dimensions.
 */
[[nodiscard]] inline float aspect_ratio(uint32_t width, uint32_t height)
{
    return static_cast<float>(width) / static_cast<float>(height);
}

/**
 * @brief Check if a window-space point is within bounds.
 */
[[nodiscard]] inline bool in_bounds(
    double window_x, double window_y,
    uint32_t width, uint32_t height)
{
    return window_x >= 0.0
        && window_x < static_cast<double>(width)
        && window_y >= 0.0
        && window_y < static_cast<double>(height);
}

/**
 * @brief Convert an NDC-space size (extent) to integer pixel dimensions.
 *
 * NDC spans 2.0 across each axis. An NDC size of (1.8, 0.1) on a 1280x720
 * window resolves to (1152, 36) pixels. Both components are clamped to at
 * least 1 pixel so degenerate textures and zero-extent images are avoided.
 *
 * Size counterpart to to_window(), which converts an NDC position. Use
 * to_window for positions, ndc_size_to_pixels for extents (text image
 * budgets, capture target dimensions, offscreen image sizes matched to
 * an on-screen NDC region).
 *
 * @param ndc_size NDC extent (each component in [0, 2]).
 * @param width    Window width in pixels.
 * @param height   Window height in pixels.
 * @return Integer pixel dimensions, each at least 1.
 */
[[nodiscard]] inline glm::uvec2 ndc_size_to_pixels(
    const glm::vec2& ndc_size,
    uint32_t width, uint32_t height)
{
    const auto px = static_cast<uint32_t>(ndc_size.x * 0.5F * static_cast<float>(width));
    const auto py = static_cast<uint32_t>(ndc_size.y * 0.5F * static_cast<float>(height));
    return { std::max(px, 1U), std::max(py, 1U) };
}

} // namespace MayaFlux::Kinesis
