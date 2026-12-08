#pragma once

#include "SpatialIndex.hpp"

#include "MayaFlux/Kinesis/Viewport/ViewTransform.hpp"

namespace MayaFlux::Kinesis {

// =========================================================================
// Ray
// =========================================================================

/**
 * @struct Ray
 * @brief Origin and direction. A ray in world space has a normalized direction;
 *        one taken into another space by transform_ray keeps the scale it had there.
 */
struct Ray {
    glm::vec3 origin;
    glm::vec3 direction;
};

// =========================================================================
// Hit result
// =========================================================================

/**
 * @struct HitResult
 * @brief Entity id and perpendicular distance from the ray axis.
 */
struct HitResult {
    uint32_t id;
    float distance;
    float t;
};

// =========================================================================
// Ray construction
// =========================================================================

/**
 * @brief Ray under a screen position, in the space the view takes points from.
 *
 * The origin is the point of NDC depth 0 and the direction is normalized, so a
 * parameter along the ray is a distance from that origin.
 *
 * @param ndc Position on screen, x and y in [-1, 1], +y up.
 * @param vt  Active ViewTransform.
 */
[[nodiscard]] inline Ray ray_through(glm::vec2 ndc, const ViewTransform& vt)
{
    const glm::mat4 inv_vp = glm::inverse(vt.projection * vt.view);

    const glm::vec4 near_h = inv_vp * glm::vec4(ndc.x, ndc.y, 0.0F, 1.0F);
    const glm::vec4 far_h = inv_vp * glm::vec4(ndc.x, ndc.y, 1.0F, 1.0F);

    const glm::vec3 near_w = glm::vec3(near_h) / near_h.w;
    const glm::vec3 far_w = glm::vec3(far_h) / far_h.w;

    return { .origin = near_w, .direction = glm::normalize(far_w - near_w) };
}

/**
 * @brief ray_through for a position in window pixels.
 * @param window_x  X in window space [0, width]
 * @param window_y  Y in window space [0, height] (top-left origin)
 * @param width     Window width in pixels.
 * @param height    Window height in pixels.
 * @param vt        Active ViewTransform (view + projection matrices).
 */
[[nodiscard]] inline Ray screen_to_ray(
    double window_x, double window_y,
    uint32_t width, uint32_t height,
    const ViewTransform& vt)
{
    return ray_through(
        { (static_cast<float>(window_x) / static_cast<float>(width)) * 2.0F - 1.0F,
            1.0F - (static_cast<float>(window_y) / static_cast<float>(height)) * 2.0F },
        vt);
}

/**
 * @brief The point of the z = 0 plane that shows at an NDC position through a view.
 *
 * The inverse of drawing a flat point with projection * view, so a pointer can
 * be tested against geometry that was placed in that plane.
 *
 * @param ndc Position on screen, x and y in [-1, 1], +y up.
 * @param vt  The view the plane is drawn with.
 * @return std::nullopt when the view sees the plane edge on, or the point
 *         lies behind the eye.
 */
[[nodiscard]] inline std::optional<glm::vec2> view_plane_point(
    glm::vec2 ndc, const ViewTransform& vt)
{
    const Ray ray = ray_through(ndc, vt);

    if (std::abs(ray.direction.z) < 1e-6F) {
        return std::nullopt;
    }

    const glm::vec3 met = ray.origin - ray.direction * (ray.origin.z / ray.direction.z);
    const glm::vec4 clip = vt.projection * vt.view * glm::vec4(met.x, met.y, 0.0F, 1.0F);
    if (clip.w <= 0.0F) {
        return std::nullopt;
    }

    return glm::vec2(met.x, met.y);
}

// =========================================================================
// Ray in another space
// =========================================================================

/**
 * @brief Take a ray through an affine transform without renormalizing.
 *
 * The point at parameter t of the result is the image of the point at t of
 * @p ray, so a parameter found against geometry in the other space is the
 * parameter on the original ray.
 *
 * @param transform Affine transform into the other space.
 * @param ray       Ray to take there.
 */
[[nodiscard]] inline Ray transform_ray(const glm::mat4& transform, const Ray& ray)
{
    return {
        .origin = glm::vec3(transform * glm::vec4(ray.origin, 1.0F)),
        .direction = glm::vec3(transform * glm::vec4(ray.direction, 0.0F)),
    };
}

// =========================================================================
// Intersections
// =========================================================================

/**
 * @brief Parameter at which a ray meets a plane.
 * @param ray    Ray of any nonzero direction.
 * @param point  A point of the plane.
 * @param normal Normal of the plane, any nonzero length.
 * @return std::nullopt when the ray is parallel to the plane or the plane is
 *         behind the origin.
 */
[[nodiscard]] inline std::optional<float> ray_plane_parameter(
    const Ray& ray, const glm::vec3& point, const glm::vec3& normal)
{
    const float rate = glm::dot(ray.direction, normal);
    if (std::abs(rate) <= 1e-7F * glm::length(ray.direction) * glm::length(normal)) {
        return std::nullopt;
    }

    const float t = glm::dot(point - ray.origin, normal) / rate;
    if (t < 0.0F) {
        return std::nullopt;
    }
    return t;
}

/**
 * @brief Where a ray meets a triangle, from either side.
 * @return t, u and v, the point being (1 - u - v) a + u b + v c, or
 *         std::nullopt on a miss, a degenerate triangle or a hit behind.
 */
[[nodiscard]] inline std::optional<glm::vec3> ray_triangle_parameter(
    const Ray& ray, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c)
{
    const glm::vec3 ab = b - a;
    const glm::vec3 ac = c - a;
    const glm::vec3 p = glm::cross(ray.direction, ac);
    const float det = glm::dot(ab, p);
    if (std::abs(det) <= 1e-7F * glm::length(ab) * glm::length(p)) {
        return std::nullopt;
    }

    const float inv = 1.0F / det;
    const glm::vec3 from_a = ray.origin - a;
    const float u = glm::dot(from_a, p) * inv;
    if (u < 0.0F || u > 1.0F) {
        return std::nullopt;
    }

    const glm::vec3 q = glm::cross(from_a, ab);
    const float v = glm::dot(ray.direction, q) * inv;
    if (v < 0.0F || u + v > 1.0F) {
        return std::nullopt;
    }

    const float t = glm::dot(ac, q) * inv;
    if (t < 0.0F) {
        return std::nullopt;
    }
    return glm::vec3(t, u, v);
}

/**
 * @brief Nearest triangle of an indexed set that a ray meets.
 *
 * Tests every triangle. Triangles naming a vertex out of range are skipped.
 *
 * @param ray      Ray in the space of the vertices.
 * @param vertices Vertex records.
 * @param indices  Three per triangle.
 * @param position Projection from a record to its position.
 * @return The triangle's number and its t, u, v as ray_triangle_parameter gives them.
 */
template <std::ranges::random_access_range R, typename Proj = std::identity>
[[nodiscard]] std::optional<std::pair<uint32_t, glm::vec3>> ray_triangles_parameter(
    const Ray& ray, const R& vertices, std::span<const uint32_t> indices, Proj position = {})
{
    const auto count = static_cast<size_t>(std::ranges::size(vertices));
    const auto first = std::ranges::begin(vertices);
    std::optional<std::pair<uint32_t, glm::vec3>> best;

    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        const uint32_t a = indices[i];
        const uint32_t b = indices[i + 1];
        const uint32_t c = indices[i + 2];
        if (a >= count || b >= count || c >= count) {
            continue;
        }

        const auto hit = ray_triangle_parameter(ray,
            std::invoke(position, first[a]),
            std::invoke(position, first[b]),
            std::invoke(position, first[c]));
        if (hit && (!best || hit->x < best->second.x)) {
            best.emplace(static_cast<uint32_t>(i / 3), *hit);
        }
    }

    return best;
}

/**
 * @brief Where along a segment it comes nearest to a ray's line.
 * @return Parameter in [0, 1] from @p a to @p b, or std::nullopt when the
 *         segment is parallel to the ray or has no length.
 */
[[nodiscard]] inline std::optional<float> nearest_segment_parameter(
    const Ray& ray, const glm::vec3& a, const glm::vec3& b)
{
    const glm::vec3 along = b - a;
    const glm::vec3 between = ray.origin - a;

    const float dd = glm::dot(ray.direction, ray.direction);
    const float da = glm::dot(ray.direction, along);
    const float aa = glm::dot(along, along);
    const float denom = dd * aa - da * da;
    if (denom <= 1e-7F * dd * aa) {
        return std::nullopt;
    }

    const float s = (dd * glm::dot(along, between) - da * glm::dot(ray.direction, between)) / denom;
    return std::clamp(s, 0.0F, 1.0F);
}

// =========================================================================
// Point-to-ray distance
// =========================================================================

/**
 * @brief Squared perpendicular distance from a point to an infinite ray.
 * @param ray  World-space ray.
 * @param point World-space position.
 * @param out_t If non-null, receives the projection parameter along the ray.
 *              Negative values indicate the point is behind the origin.
 * @return Squared perpendicular distance.
 */
[[nodiscard]] inline float point_ray_distance_sq(
    const Ray& ray,
    const glm::vec3& point,
    float* out_t = nullptr)
{
    glm::vec3 op = point - ray.origin;
    float t = glm::dot(op, ray.direction);
    glm::vec3 closest = ray.origin + ray.direction * t;
    glm::vec3 diff = point - closest;
    if (out_t) {
        *out_t = t;
    }
    return glm::dot(diff, diff);
}

// =========================================================================
// Hit testing
// =========================================================================

/**
 * @brief Find the closest entity to a ray within a tolerance radius.
 * @param index    Published SpatialIndex3D to query.
 * @param ray      World-space ray (from screen_to_ray or constructed manually).
 * @param tolerance Maximum perpendicular distance from the ray axis for a hit.
 * @return Closest entity within tolerance, or std::nullopt if nothing was hit.
 *
 * Iterates all entities in the published snapshot. Entities behind the ray
 * origin (t < 0) are rejected. Among forward candidates within tolerance,
 * returns the one with the smallest perpendicular distance. Ties broken by
 * smaller t (closer to camera).
 */
[[nodiscard]] inline std::optional<HitResult> ray_cast(
    const SpatialIndex3D& index,
    const Ray& ray,
    float tolerance)
{
    float tol_sq = tolerance * tolerance;
    std::optional<HitResult> best;

    for (const auto& [id, pos] : index.all()) {
        float t = 0.0F;
        float d_sq = point_ray_distance_sq(ray, pos, &t);

        if (t < 0.0F || d_sq > tol_sq) {
            continue;
        }

        float d = std::sqrt(d_sq);

        if (!best || d < best->distance || (d == best->distance && t < best->t)) {
            best = HitResult { .id = id, .distance = d, .t = t };
        }
    }

    return best;
}

/**
 * @brief Find all entities within tolerance of a ray, sorted by distance.
 * @param index     Published SpatialIndex3D to query.
 * @param ray       World-space ray.
 * @param tolerance Maximum perpendicular distance from the ray axis.
 * @return All hits sorted by ascending perpendicular distance. Empty if none.
 */
[[nodiscard]] inline std::vector<HitResult> ray_cast_all(
    const SpatialIndex3D& index,
    const Ray& ray,
    float tolerance)
{
    float tol_sq = tolerance * tolerance;
    std::vector<HitResult> results;

    for (const auto& [id, pos] : index.all()) {
        float t = 0.0F;
        float d_sq = point_ray_distance_sq(ray, pos, &t);

        if (t < 0.0F || d_sq > tol_sq) {
            continue;
        }

        results.push_back(HitResult {
            .id = id,
            .distance = std::sqrt(d_sq),
            .t = t });
    }

    std::ranges::sort(results, [](const HitResult& a, const HitResult& b) {
        return a.distance < b.distance;
    });

    return results;
}

// =========================================================================
// Nearest point of a set
// =========================================================================

namespace detail {

    template <typename Point>
    [[nodiscard]] std::optional<size_t> nearest_of(std::span<const Point> points, const Point& at, float radius) noexcept
    {
        if (!(radius >= 0.0F))
            return std::nullopt;

        float best = radius * radius;
        std::optional<size_t> found;
        for (size_t i = 0; i < points.size(); ++i) {
            const Point d = points[i] - at;
            const float squared = glm::dot(d, d);
            if (found ? squared < best : squared <= best) {
                best = squared;
                found = i;
            }
        }
        return found;
    }

}

/**
 * @brief The index of the point nearest a position, within a radius.
 *
 * The span form for a set held as a plain list, such as one a drag rewrites
 * every frame; SpatialIndex::k_nearest serves a set kept in an index.
 *
 * @param points Positions to search.
 * @param at     Position to search from.
 * @param radius Farthest a point may be, inclusive. A negative one finds nothing.
 * @return The nearest within reach, the earlier on a tie; nothing when none is.
 */
[[nodiscard]] inline std::optional<size_t> nearest_point(std::span<const glm::vec2> points, glm::vec2 at, float radius) noexcept
{
    return detail::nearest_of(points, at, radius);
}

/** @copydoc nearest_point(std::span<const glm::vec2>, glm::vec2, float) */
[[nodiscard]] inline std::optional<size_t> nearest_point(std::span<const glm::vec3> points, const glm::vec3& at, float radius) noexcept
{
    return detail::nearest_of(points, at, radius);
}

/**
 * @brief The point of a set nearest a ray's axis, within a tolerance, ahead of its origin.
 *
 * ray_cast() for a set held as a plain list. Among points within @p tolerance
 * of the axis and not behind the origin, the one nearest the axis wins, and
 * on a tie the one nearer the origin.
 *
 * @param points    Positions in the space of the ray.
 * @param ray       Ray of any nonzero direction; it need not be normalized.
 * @param tolerance Farthest a point may be from the axis, inclusive. A negative one finds nothing.
 * @return HitResult whose id is the index in @p points and whose t is in units
 *         of the direction; nothing when no point is within reach.
 */
[[nodiscard]] inline std::optional<HitResult> ray_nearest(
    std::span<const glm::vec3> points, const Ray& ray, float tolerance) noexcept
{
    const float along = glm::dot(ray.direction, ray.direction);
    if (!(tolerance >= 0.0F) || !(along > 0.0F))
        return std::nullopt;

    const float tol_sq = tolerance * tolerance;
    std::optional<HitResult> best;
    for (size_t i = 0; i < points.size(); ++i) {
        const glm::vec3 op = points[i] - ray.origin;
        const float t = glm::dot(op, ray.direction) / along;
        const glm::vec3 off = op - ray.direction * t;
        const float d_sq = glm::dot(off, off);
        if (t < 0.0F || d_sq > tol_sq)
            continue;

        const float d = std::sqrt(d_sq);
        if (!best || d < best->distance || (d == best->distance && t < best->t))
            best = HitResult { .id = static_cast<uint32_t>(i), .distance = d, .t = t };
    }
    return best;
}

/**
 * @brief Recover the world-space position at a known depth for a given pixel.
 *
 * Unprojects a window pixel and a Vulkan NDC depth value [0, 1] back into
 * world space by inverting the full view-projection transform. This is the
 * inverse of what the vertex shader does: given the depth the GPU wrote into
 * the depth attachment at (window_x, window_y), return the world position
 * that produced it.
 *
 * The depth value must be in Vulkan's [0, 1] range (not OpenGL's [-1, 1]).
 * Pass 0.0 to recover the near-plane position, 1.0 for the far plane.
 * A value sampled from the depth attachment is valid directly.
 *
 * @param window_x  X in window space [0, width] (top-left origin).
 * @param window_y  Y in window space [0, height] (top-left origin).
 * @param width     Window width in pixels.
 * @param height    Window height in pixels.
 * @param ndc_depth Depth in [0, 1] (Vulkan convention).
 * @param vt        Active ViewTransform (view + projection matrices).
 * @return World-space position corresponding to the pixel at that depth.
 */
[[nodiscard]] inline glm::vec3 ray_at_depth(
    double window_x, double window_y,
    uint32_t width, uint32_t height,
    float ndc_depth,
    const ViewTransform& vt)
{
    float ndc_x = (static_cast<float>(window_x) / static_cast<float>(width)) * 2.0F - 1.0F;
    float ndc_y = 1.0F - (static_cast<float>(window_y) / static_cast<float>(height)) * 2.0F;

    glm::mat4 inv_vp = glm::inverse(vt.projection * vt.view);
    glm::vec4 h = inv_vp * glm::vec4(ndc_x, ndc_y, ndc_depth, 1.0F);
    return glm::vec3(h) / h.w;
}

} // namespace MayaFlux::Kinesis
