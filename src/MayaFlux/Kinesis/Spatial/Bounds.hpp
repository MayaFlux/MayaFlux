#pragma once

#include "HitTest.hpp"
#include "MayaFlux/Transitive/Reflect/Describe.hpp"

namespace MayaFlux::Kinesis {

// =============================================================================
// AABB1D
// =============================================================================

/**
 * @struct AABB1D
 * @brief Closed interval on a scalar axis.
 *
 * The one dimensional sibling of AABB2D and AABB3D, in double precision
 * because scalar streams (audio, control, analysis) are double throughout.
 * No vector type is involved, so a window of samples can be tested against
 * it without building one.
 */
struct AABB1D {
    double min { -1.0 };
    double max { 1.0 };

    [[nodiscard]] bool contains(double p) const noexcept
    {
        return p >= min && p <= max;
    }

    [[nodiscard]] bool overlaps(const AABB1D& other) const noexcept
    {
        return min <= other.max && max >= other.min;
    }

    [[nodiscard]] double width() const noexcept { return max - min; }

    [[nodiscard]] double center() const noexcept { return (min + max) * 0.5; }

    [[nodiscard]] AABB1D translated(double offset) const noexcept
    {
        return { .min = min + offset, .max = max + offset };
    }

    [[nodiscard]] AABB1D expanded(double margin) const noexcept
    {
        return { .min = min - margin, .max = max + margin };
    }

    /** @brief What both intervals cover, which is a single point where they only touch, or nothing. */
    [[nodiscard]] std::optional<AABB1D> intersection(const AABB1D& other) const noexcept
    {
        if (!overlaps(other)) {
            return std::nullopt;
        }
        return AABB1D { .min = std::max<double>(min, other.min), .max = std::min<double>(max, other.max) };
    }

    [[nodiscard]] bool operator==(const AABB1D&) const noexcept = default;
};

// =============================================================================
// PixelRect
// =============================================================================

/**
 * @struct PixelRect
 * @brief Half-open rectangle of whole pixels, [x0, x1) x [y0, y1), top-left origin.
 *
 * Pixel y runs downward, unlike NDC. The four members in this order are laid
 * out as shaders read them from a push constant block.
 */
struct PixelRect {
    uint32_t x0 {};
    uint32_t y0 {};
    uint32_t x1 {};
    uint32_t y1 {};

    [[nodiscard]] uint32_t width() const noexcept { return x1 - x0; }
    [[nodiscard]] uint32_t height() const noexcept { return y1 - y0; }
};

// =============================================================================
// AABB2D
// =============================================================================

/**
 * @struct AABB2D
 * @brief Axis-aligned bounding rectangle in a 2D coordinate space.
 *
 * Used as a fast-reject hint in Portal::Forma::Element. All coordinates
 * are in NDC by convention when used in Forma: x and y in [-1, +1],
 * center origin, +Y up, matching ViewTransform.hpp and Windowing.hpp.
 *
 * Named constructors convert from other coordinate spaces into NDC.
 */
struct AABB2D {
    glm::vec2 min;
    glm::vec2 max;

    [[nodiscard]] bool contains(glm::vec2 p) const noexcept
    {
        return p.x >= min.x && p.x <= max.x
            && p.y >= min.y && p.y <= max.y;
    }

    [[nodiscard]] bool overlaps(const AABB2D& other) const noexcept
    {
        return min.x <= other.max.x && max.x >= other.min.x
            && min.y <= other.max.y && max.y >= other.min.y;
    }

    [[nodiscard]] float width() const noexcept { return max.x - min.x; }
    [[nodiscard]] float height() const noexcept { return max.y - min.y; }
    [[nodiscard]] float area() const noexcept { return width() * height(); }

    [[nodiscard]] glm::vec2 center() const noexcept { return (min + max) * 0.5F; }

    /** @brief What both rectangles cover, which is a segment or point where they only touch, or nothing. */
    [[nodiscard]] std::optional<AABB2D> intersection(const AABB2D& other) const noexcept
    {
        if (!overlaps(other)) {
            return std::nullopt;
        }
        return AABB2D { .min = glm::max(min, other.min), .max = glm::min(max, other.max) };
    }

    /** @brief Area of the intersection over area of the union; 0 when either has no area or they share none. */
    [[nodiscard]] float intersection_over_union(const AABB2D& other) const noexcept
    {
        if (!(area() > 0.0F && other.area() > 0.0F)) {
            return 0.0F;
        }
        const auto shared = intersection(other);
        const float common = shared ? shared->area() : 0.0F;
        return common > 0.0F ? common / (area() + other.area() - common) : 0.0F;
    }

    [[nodiscard]] AABB2D translated(glm::vec2 offset) const noexcept
    {
        return { .min = min + offset, .max = max + offset };
    }

    [[nodiscard]] AABB2D expanded(float margin) const noexcept
    {
        return { .min = min - glm::vec2(margin), .max = max + glm::vec2(margin) };
    }

    [[nodiscard]] static AABB2D from_ndc(glm::vec2 center, glm::vec2 half) noexcept
    {
        return { .min = center - half, .max = center + half };
    }

    /**
     * @brief Construct from a minimum corner and a size.
     * @param origin Corner with the smallest coordinates.
     * @param size   Width and height, in the same units as origin.
     */
    [[nodiscard]] static AABB2D from_origin_size(glm::vec2 origin, glm::vec2 size) noexcept
    {
        return { .min = origin, .max = origin + size };
    }

    /**
     * @brief The point at a unit-space position: (0, 0) is min and (1, 1) is max.
     *
     * Positions outside [0, 1] extrapolate. A degenerate extent maps every
     * position to min along that axis.
     */
    [[nodiscard]] glm::vec2 point_at(glm::vec2 unit) const noexcept
    {
        return min + unit * (max - min);
    }

    /**
     * @brief Inverse of point_at: the unit-space position of a point.
     * @note An axis with zero extent yields a non-finite component.
     */
    [[nodiscard]] glm::vec2 unit_of(glm::vec2 point) const noexcept
    {
        return (point - min) / (max - min);
    }

    /**
     * @brief Construct from pixel-space top-left rect, converted to NDC.
     * @param x     Left edge in pixels.
     * @param y     Top edge in pixels (top-left origin, +Y down).
     * @param w     Width in pixels.
     * @param h     Height in pixels.
     * @param win_w Window width in pixels.
     * @param win_h Window height in pixels.
     */
    [[nodiscard]] static AABB2D from_pixel(
        float x, float y, float w, float h,
        uint32_t win_w, uint32_t win_h) noexcept
    {
        auto nx = [&](float px) {
            return (px / static_cast<float>(win_w)) * 2.0F - 1.0F;
        };
        auto ny = [&](float py) {
            return 1.0F - (py / static_cast<float>(win_h)) * 2.0F;
        };
        return { .min = glm::vec2(nx(x), ny(y + h)), .max = glm::vec2(nx(x + w), ny(y)) };
    }

    /**
     * @brief Construct from a TextureBuffer NDC position and scale.
     * @param ndc_position Center as returned by TextureBuffer::get_position().
     * @param ndc_scale    Extent as returned by TextureBuffer::get_scale().
     */
    [[nodiscard]] static AABB2D from_buffer_transform(
        glm::vec2 ndc_position, glm::vec2 ndc_scale) noexcept
    {
        glm::vec2 half = ndc_scale * 0.5F;
        return { .min = ndc_position - half, .max = ndc_position + half };
    }
};

MF_DESCRIBE(AABB2D)

// =============================================================================
// BoundingSphere
// =============================================================================

/**
 * @struct BoundingSphere
 * @brief Spherical fast-reject hint in world space.
 *
 * Used as the cheap pre-filter for 3D spatial predicates, analogous to
 * AABB2D in the 2D path. A sphere is a better pre-filter than an axis-aligned
 * box in 3D: rotation-invariant, one dot product to test a point, one
 * discriminant to test a ray.
 */
struct BoundingSphere {
    glm::vec3 center;
    float radius;

    [[nodiscard]] bool contains(const glm::vec3& p) const noexcept
    {
        glm::vec3 d = p - center;
        return glm::dot(d, d) <= radius * radius;
    }

    /**
     * @brief Returns true if the ray passes through or originates inside the sphere.
     * @param ray World-space ray with normalized direction.
     */
    [[nodiscard]] bool overlaps_ray(const Ray& ray) const noexcept
    {
        glm::vec3 oc = ray.origin - center;
        float b = glm::dot(oc, ray.direction);
        float c = glm::dot(oc, oc) - radius * radius;
        const float discriminant = b * b - c;
        if (discriminant < 0.0F)
            return false;
        return -b + std::sqrt(discriminant) >= 0.0F;
    }
};

// =============================================================================
// AABB3D
// =============================================================================

/**
 * @struct AABB3D
 * @brief Axis-aligned bounding box in 3D world space.
 *
 * Counterpart to AABB2D for three-dimensional geometry. Used by
 * Kinesis::aabb() to describe the extent of any PositionCarrying span,
 * and as a fast-reject pre-filter in 3D spatial predicates.
 *
 * No coordinate convention is enforced; the box is whatever the caller's
 * position data implies (world space, object space, NDC-extended, etc.).
 */
struct AABB3D {
    glm::vec3 min;
    glm::vec3 max;

    [[nodiscard]] bool contains(const glm::vec3& p) const noexcept
    {
        return p.x >= min.x && p.x <= max.x
            && p.y >= min.y && p.y <= max.y
            && p.z >= min.z && p.z <= max.z;
    }

    [[nodiscard]] bool overlaps(const AABB3D& other) const noexcept
    {
        return min.x <= other.max.x && max.x >= other.min.x
            && min.y <= other.max.y && max.y >= other.min.y
            && min.z <= other.max.z && max.z >= other.min.z;
    }

    [[nodiscard]] glm::vec3 center() const noexcept { return (min + max) * 0.5F; }
    [[nodiscard]] glm::vec3 extent() const noexcept { return max - min; }
    [[nodiscard]] glm::vec3 half_extent() const noexcept { return (max - min) * 0.5F; }

    /**
     * @brief Where a ray first lies inside the box.
     * @param ray Ray of any nonzero direction; it need not be normalized.
     * @return The ray parameter of the first point inside, in units of the
     *         direction, zero when the origin is inside; nullopt when the ray
     *         misses or the box is wholly behind it.
     */
    [[nodiscard]] std::optional<float> ray_entry(const Ray& ray) const noexcept
    {
        float enter = 0.0F;
        float exit = std::numeric_limits<float>::infinity();

        for (int axis = 0; axis < 3; ++axis) {
            const float origin = ray.origin[axis];
            const float direction = ray.direction[axis];
            if (direction == 0.0F) {
                if (origin < min[axis] || origin > max[axis]) {
                    return std::nullopt;
                }
                continue;
            }

            const float to_min = (min[axis] - origin) / direction;
            const float to_max = (max[axis] - origin) / direction;
            enter = std::max(enter, std::min(to_min, to_max));
            exit = std::min(exit, std::max(to_min, to_max));
            if (enter > exit) {
                return std::nullopt;
            }
        }

        return enter;
    }

    [[nodiscard]] AABB3D translated(const glm::vec3& offset) const noexcept
    {
        return { .min = min + offset, .max = max + offset };
    }

    [[nodiscard]] AABB3D expanded(float margin) const noexcept
    {
        return { .min = min - glm::vec3(margin), .max = max + glm::vec3(margin) };
    }

    /**
     * @brief Construct from a center point and half-extents.
     * @param c    Box centre.
     * @param half Half-size along each axis.
     */
    [[nodiscard]] static AABB3D from_center(const glm::vec3& c, const glm::vec3& half) noexcept
    {
        return { .min = c - half, .max = c + half };
    }

    /**
     * @brief Construct the tightest AABB enclosing a BoundingSphere.
     * @param s Source sphere.
     */
    [[nodiscard]] static AABB3D from_sphere(const BoundingSphere& s) noexcept
    {
        return { .min = s.center - glm::vec3(s.radius),
            .max = s.center + glm::vec3(s.radius) };
    }
};

/**
 * @brief The box in NDC that a box projects to under a view.
 *
 * The box is cut to what lies between the view's near and far planes before it
 * is projected, so a box around the eye or partly beyond the far plane gives
 * what of it lies within them. The result is not limited to [-1, 1]: a box
 * near the eye can reach far past it, and its extent there is how large it
 * appears. ndc_size_to_pixels() turns it into pixels.
 *
 * @param box  Box in the space the view takes points from.
 * @param view View and projection, depth from 0 at the near plane to 1 at the far.
 * @return Nothing when no part of the box lies between the two planes.
 */
[[nodiscard]] inline std::optional<AABB2D> projected_box(const AABB3D& box, const ViewTransform& view)
{
    const glm::mat4 clip = view.projection * view.view;
    std::array<glm::vec4, 8> corners {};
    for (size_t i = 0; i < corners.size(); ++i) {
        corners[i] = clip * glm::vec4((i & 1U) ? box.max.x : box.min.x, (i & 2U) ? box.max.y : box.min.y,
                                (i & 4U) ? box.max.z : box.min.z, 1.0F);
    }

    std::optional<AABB2D> covered;
    const auto take = [&covered](const glm::vec4& point) {
        if (point.w <= 0.0F)
            return;
        const glm::vec2 ndc = glm::vec2(point) / point.w;
        if (!covered) {
            covered = AABB2D { .min = ndc, .max = ndc };
            return;
        }
        covered->min = glm::min(covered->min, ndc);
        covered->max = glm::max(covered->max, ndc);
    };

    for (const auto& corner : corners) {
        if (corner.z >= 0.0F && corner.w - corner.z >= 0.0F)
            take(corner);
    }

    const auto crossing = [&take](const glm::vec4& a, const glm::vec4& b, float from, float to) {
        if ((from < 0.0F) != (to < 0.0F))
            take(glm::mix(a, b, from / (from - to)));
    };
    constexpr std::array<std::pair<size_t, size_t>, 12> edges { {
        { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 },
        { 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 },
        { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 },
    } };
    for (const auto& [a, b] : edges) {
        const glm::vec4& from = corners[a];
        const glm::vec4& to = corners[b];
        crossing(from, to, from.z, to.z);
        crossing(from, to, from.w - from.z, to.w - to.z);
    }
    return covered;
}

// =============================================================================
// Containment callables
// All functions return std::function<bool(glm::vec2)> suitable for
// direct assignment to Portal::Forma::Element::contains.
// =============================================================================

/**
 * @brief Containment test for a circle.
 * @param center NDC center.
 * @param radius Radius in NDC units.
 */
[[nodiscard]] inline std::function<bool(glm::vec2)>
circular_bounds(glm::vec2 center, float radius) noexcept
{
    float r2 = radius * radius;
    return [center, r2](glm::vec2 p) {
        glm::vec2 d = p - center;
        return d.x * d.x + d.y * d.y <= r2;
    };
}

/**
 * @brief Containment test for a convex or concave polygon.
 *
 * Uses the winding number algorithm, which handles both convex and
 * non-convex polygons correctly. Vertices are in NDC, ordered either
 * clockwise or counter-clockwise.
 *
 * @param vertices Polygon vertices. Copied into the closure.
 */
[[nodiscard]] inline std::function<bool(glm::vec2)>
polygon_bounds(std::span<const glm::vec2> vertices)
{
    std::vector<glm::vec2> verts(vertices.begin(), vertices.end());
    return [verts = std::move(verts)](glm::vec2 p) {
        int winding = 0;
        size_t n = verts.size();
        for (size_t i = 0; i < n; ++i) {
            glm::vec2 a = verts[i];
            glm::vec2 b = verts[(i + 1) % n];
            if (a.y <= p.y) {
                if (b.y > p.y) {
                    float cross = (b.x - a.x) * (p.y - a.y)
                        - (b.y - a.y) * (p.x - a.x);
                    if (cross > 0.0F)
                        ++winding;
                }
            } else {
                if (b.y <= p.y) {
                    float cross = (b.x - a.x) * (p.y - a.y)
                        - (b.y - a.y) * (p.x - a.x);
                    if (cross < 0.0F)
                        --winding;
                }
            }
        }
        return winding != 0;
    };
}

/**
 * @brief Containment test for a polyline with a uniform half-thickness.
 *
 * Covers open and closed curves equally. A point is inside if its
 * perpendicular distance to any segment is within @p half_thickness.
 * Suitable for stroke-based interactive regions and cable hit testing.
 *
 * @param points        Ordered polyline vertices in NDC.
 * @param half_thickness Distance threshold in NDC units.
 */
[[nodiscard]] inline std::function<bool(glm::vec2)>
stroke_bounds(std::span<const glm::vec2> points, float half_thickness)
{
    std::vector<glm::vec2> pts(points.begin(), points.end());
    float t2 = half_thickness * half_thickness;
    return [pts = std::move(pts), t2](glm::vec2 p) {
        for (size_t i = 0; i + 1 < pts.size(); ++i) {
            glm::vec2 a = pts[i];
            glm::vec2 b = pts[i + 1];
            glm::vec2 ab = b - a;
            float len2 = glm::dot(ab, ab);
            float d2 = 0.0F;
            if (len2 < 1e-12F) {
                glm::vec2 ap = p - a;
                d2 = glm::dot(ap, ap);
            } else {
                float t = glm::clamp(glm::dot(p - a, ab) / len2, 0.0F, 1.0F);
                glm::vec2 proj = a + t * ab;
                glm::vec2 diff = p - proj;
                d2 = glm::dot(diff, diff);
            }
            if (d2 <= t2)
                return true;
        }
        return false;
    };
}

/**
 * @brief Containment test for a set of points, each reaching @p radius around it.
 *
 * A point is inside when it lies within @p radius of any of them, so a press
 * between points that are farther apart than twice the radius misses and
 * reaches whatever lies under. nearest_point() says which one was hit.
 *
 * @param points Positions in NDC. Copied into the closure.
 * @param radius Reach of each in NDC units, inclusive. A negative one reaches nothing.
 */
[[nodiscard]] inline std::function<bool(glm::vec2)>
point_bounds(std::span<const glm::vec2> points, float radius)
{
    std::vector<glm::vec2> pts(points.begin(), points.end());
    const float r2 = radius >= 0.0F ? radius * radius : -1.0F;
    return [pts = std::move(pts), r2](glm::vec2 p) {
        return std::ranges::any_of(pts, [p, r2](glm::vec2 point) {
            const glm::vec2 d = p - point;
            return glm::dot(d, d) <= r2;
        });
    };
}

// =============================================================================
// 3D containment callables
// All functions return std::function<bool(glm::vec3)> suitable for
// direct use as spatial predicates in Nexus and NavigationState constraints.
// Pair with BoundingSphere for a cheap pre-filter where the predicate is
// expensive.
// =============================================================================

/**
 * @brief Containment test for a sphere.
 * @param center World-space center.
 * @param radius Radius in world units.
 */
[[nodiscard]] inline std::function<bool(glm::vec3)>
circular_bounds(glm::vec3 center, float radius) noexcept
{
    float r2 = radius * radius;
    return [center, r2](const glm::vec3& p) {
        glm::vec3 d = p - center;
        return glm::dot(d, d) <= r2;
    };
}

/**
 * @brief Containment test for a convex volume defined by inward-facing half-planes.
 *
 * A point is inside if it satisfies all half-planes: dot(normal, p) >= offset
 * for every plane. Normals must point inward. Suitable for authored rooms,
 * corridors, and any convex spatial zone. Non-convex volumes are composed
 * via union_region3 / subtract_region3.
 *
 * @param planes Pairs of (inward normal, signed offset). Copied into closure.
 */
[[nodiscard]] inline std::function<bool(glm::vec3)>
convex_region(std::span<const std::pair<glm::vec3, float>> planes)
{
    std::vector<std::pair<glm::vec3, float>> ps(planes.begin(), planes.end());
    return [ps = std::move(ps)](const glm::vec3& p) {
        return std::ranges::all_of(
            ps,
            [&p](const auto& plane) {
                const auto& [n, d] = plane;
                return glm::dot(n, p) >= d;
            });
    };
}

/**
 * @brief Containment test for a vertically extruded 2D polygon.
 *
 * The footprint is tested with the winding number algorithm in the XZ plane.
 * The Y axis is the vertical: the point must satisfy y_min <= p.y <= y_max.
 * Covers authored rooms, columns, corridors where the cross-section is
 * constant along Y.
 *
 * @param footprint Polygon vertices in XZ. Copied into closure.
 * @param y_min     Lower Y bound (inclusive).
 * @param y_max     Upper Y bound (inclusive).
 */
[[nodiscard]] inline std::function<bool(glm::vec3)>
extruded_polygon_region(
    std::span<const glm::vec2> footprint,
    float y_min,
    float y_max)
{
    std::vector<glm::vec2> verts(footprint.begin(), footprint.end());
    return [verts = std::move(verts), y_min, y_max](const glm::vec3& p) {
        if (p.y < y_min || p.y > y_max)
            return false;
        glm::vec2 q { p.x, p.z };
        int winding = 0;
        const size_t n = verts.size();
        for (size_t i = 0; i < n; ++i) {
            glm::vec2 a = verts[i];
            glm::vec2 b = verts[(i + 1) % n];
            if (a.y <= q.y) {
                if (b.y > q.y) {
                    float cross = (b.x - a.x) * (q.y - a.y)
                        - (b.y - a.y) * (q.x - a.x);
                    if (cross > 0.0F)
                        ++winding;
                }
            } else {
                if (b.y <= q.y) {
                    float cross = (b.x - a.x) * (q.y - a.y)
                        - (b.y - a.y) * (q.x - a.x);
                    if (cross < 0.0F)
                        --winding;
                }
            }
        }
        return winding != 0;
    };
}

// =============================================================================
// Combinators
// =============================================================================

/**
 * @brief Union of two containment tests. Point is inside if either returns true.
 */
[[nodiscard]] inline std::function<bool(glm::vec2)>
union_bounds(
    std::function<bool(glm::vec2)> a,
    std::function<bool(glm::vec2)> b)
{
    return [a = std::move(a), b = std::move(b)](glm::vec2 p) {
        return a(p) || b(p);
    };
}

/**
 * @brief Intersection of two containment tests. Point is inside only if both return true.
 */
[[nodiscard]] inline std::function<bool(glm::vec2)>
intersect_bounds(
    std::function<bool(glm::vec2)> a,
    std::function<bool(glm::vec2)> b)
{
    return [a = std::move(a), b = std::move(b)](glm::vec2 p) {
        return a(p) && b(p);
    };
}

/**
 * @brief Difference of two containment tests. Point is inside if @p a is true and @p b is false.
 *        Useful for donuts, cutouts, and exclusion zones.
 */
[[nodiscard]] inline std::function<bool(glm::vec2)>
subtract_bounds(
    std::function<bool(glm::vec2)> a,
    std::function<bool(glm::vec2)> b)
{
    return [a = std::move(a), b = std::move(b)](glm::vec2 p) {
        return a(p) && !b(p);
    };
}

/**
 * @brief Whether a point lies inside or on a triangle, whichever way it winds.
 * @note A degenerate triangle with collinear corners contains only points on its line.
 */
[[nodiscard]] inline bool triangle_contains(
    glm::vec2 p, glm::vec2 a, glm::vec2 b, glm::vec2 c) noexcept
{
    const auto cross = [](glm::vec2 u, glm::vec2 v) { return u.x * v.y - u.y * v.x; };
    const float d1 = cross(b - a, p - a);
    const float d2 = cross(c - b, p - b);
    const float d3 = cross(a - c, p - c);
    const bool negative = d1 < 0.0F || d2 < 0.0F || d3 < 0.0F;
    const bool positive = d1 > 0.0F || d2 > 0.0F || d3 > 0.0F;
    return !(negative && positive);
}

/**
 * @brief Containment test for a triangle list: inside any triangle.
 *
 * Consecutive groups of three positions are one triangle each; a trailing
 * partial group is ignored. Triangles with zero area are dropped, so a
 * degenerate triangle never makes the whole plane hit. For strips and fans see
 * triangle_strip_bounds and triangle_fan_bounds.
 *
 * @param positions Triangle corners in NDC. Copied into the closure.
 */
[[nodiscard]] inline std::function<bool(glm::vec2)>
triangle_list_bounds(std::span<const glm::vec2> positions)
{
    std::vector<std::array<glm::vec2, 3>> triangles;
    for (size_t i = 0; i + 2 < positions.size(); i += 3) {
        const glm::vec2 u = positions[i + 1] - positions[i];
        const glm::vec2 v = positions[i + 2] - positions[i];
        if (std::abs(u.x * v.y - u.y * v.x) > 1e-12F)
            triangles.push_back({ positions[i], positions[i + 1], positions[i + 2] });
    }
    return [triangles = std::move(triangles)](glm::vec2 p) {
        return std::ranges::any_of(triangles, [&](const std::array<glm::vec2, 3>& t) {
            return triangle_contains(p, t[0], t[1], t[2]);
        });
    };
}

/**
 * @brief Containment test for a triangle strip: inside any of its triangles.
 *
 * Degenerate triangles, such as those joining separate runs of a strip, are dropped.
 *
 * @param positions Strip vertices in NDC.
 */
[[nodiscard]] inline std::function<bool(glm::vec2)>
triangle_strip_bounds(std::span<const glm::vec2> positions)
{
    std::vector<glm::vec2> list;
    for (size_t i = 0; i + 2 < positions.size(); ++i) {
        list.insert(list.end(), { positions[i], positions[i + 1], positions[i + 2] });
    }
    return triangle_list_bounds(list);
}

/**
 * @brief Containment test for a triangle fan around its first vertex.
 *
 * @param positions Fan vertices in NDC, the shared one first.
 */
[[nodiscard]] inline std::function<bool(glm::vec2)>
triangle_fan_bounds(std::span<const glm::vec2> positions)
{
    std::vector<glm::vec2> list;
    for (size_t i = 1; i + 1 < positions.size(); ++i) {
        list.insert(list.end(), { positions[0], positions[i], positions[i + 1] });
    }
    return triangle_list_bounds(list);
}

/**
 * @brief Convert an NDC AABB's extent to integer pixel dimensions.
 *
 * Equivalent to ndc_size_to_pixels(region.max - region.min, width, height).
 *
 * @param region NDC axis-aligned bounding box.
 * @param width  Window width in pixels.
 * @param height Window height in pixels.
 * @return Integer pixel dimensions of the region's extent.
 */
[[nodiscard]] inline glm::uvec2 ndc_size_to_pixels(
    const AABB2D& region,
    uint32_t width, uint32_t height)
{
    return ndc_size_to_pixels(region.max - region.min, width, height);
}

// =============================================================================
// 3D combinators
// =============================================================================

/**
 * @brief Union of two 3D containment tests.
 */
[[nodiscard]] inline std::function<bool(glm::vec3)>
union_bounds(
    std::function<bool(glm::vec3)> a,
    std::function<bool(glm::vec3)> b)
{
    return [a = std::move(a), b = std::move(b)](const glm::vec3& p) {
        return a(p) || b(p);
    };
}

/**
 * @brief Intersection of two 3D containment tests.
 */
[[nodiscard]] inline std::function<bool(glm::vec3)>
intersect_bounds(
    std::function<bool(glm::vec3)> a,
    std::function<bool(glm::vec3)> b)
{
    return [a = std::move(a), b = std::move(b)](const glm::vec3& p) {
        return a(p) && b(p);
    };
}

/**
 * @brief Difference of two 3D containment tests. Inside @p a but not @p b.
 */
[[nodiscard]] inline std::function<bool(glm::vec3)>
subtract_bounds(
    std::function<bool(glm::vec3)> a,
    std::function<bool(glm::vec3)> b)
{
    return [a = std::move(a), b = std::move(b)](const glm::vec3& p) {
        return a(p) && !b(p);
    };
}

/**
 * @brief Direction of a placed region relative to its anchor.
 *
 * Over ignores the gap argument and centers the new region on the anchor.
 */
enum class Side : uint8_t {
    Right,
    Left,
    Above,
    Below,
    Over,
};

/**
 * @brief Cross-axis alignment of a placed region against its anchor.
 *
 * Start and End refer to the anchor's leading and trailing edge on the cross
 * axis: min.x and max.x for vertical placement, max.y and min.y for
 * horizontal placement, so Start is always the visually upper or leftward
 * edge in NDC. Span matches the anchor's full cross-axis extent and ignores
 * the corresponding size argument.
 */
enum class Align : uint8_t {
    Center,
    Start,
    End,
    Span,
};

/**
 * @brief Compute a region of size (@p w, @p h) positioned relative to @p anchor.
 *
 * @param anchor Region to place against.
 * @param side   Direction of placement.
 * @param w      Width in NDC units. Ignored when @p side is vertical and
 *               @p align is Span.
 * @param h      Height in NDC units. Ignored when @p side is horizontal and
 *               @p align is Span.
 * @param gap    Separation from the anchor edge. Ignored for Side::Over.
 * @param align  Cross-axis alignment.
 */
[[nodiscard]] inline AABB2D place(
    AABB2D anchor, Side side, float w, float h,
    float gap = 0.F, Align align = Align::Center) noexcept
{
    const glm::vec2 c = anchor.center();

    if (side == Side::Over) {
        return { .min = { c.x - w * 0.5F, c.y - h * 0.5F },
            .max = { c.x + w * 0.5F, c.y + h * 0.5F } };
    }

    if (side == Side::Below || side == Side::Above) {
        float x0 {};
        float x1 {};
        switch (align) {
        case Align::Center:
            x0 = c.x - w * 0.5F;
            x1 = c.x + w * 0.5F;
            break;
        case Align::Start:
            x0 = anchor.min.x;
            x1 = anchor.min.x + w;
            break;
        case Align::End:
            x0 = anchor.max.x - w;
            x1 = anchor.max.x;
            break;
        case Align::Span:
            x0 = anchor.min.x;
            x1 = anchor.max.x;
            break;
        }
        return side == Side::Below
            ? AABB2D { .min = { x0, anchor.min.y - gap - h }, .max = { x1, anchor.min.y - gap } }
            : AABB2D { .min = { x0, anchor.max.y + gap }, .max = { x1, anchor.max.y + gap + h } };
    }

    float y0 {};
    float y1 {};
    switch (align) {
    case Align::Center:
        y0 = c.y - h * 0.5F;
        y1 = c.y + h * 0.5F;
        break;
    case Align::Start:
        y0 = anchor.max.y - h;
        y1 = anchor.max.y;
        break;
    case Align::End:
        y0 = anchor.min.y;
        y1 = anchor.min.y + h;
        break;
    case Align::Span:
        y0 = anchor.min.y;
        y1 = anchor.max.y;
        break;
    }
    return side == Side::Right
        ? AABB2D { .min = { anchor.max.x + gap, y0 }, .max = { anchor.max.x + gap + w, y1 } }
        : AABB2D { .min = { anchor.min.x - gap - w, y0 }, .max = { anchor.min.x - gap, y1 } };
}

/**
 * @brief @p box moved the least distance that puts it inside @p within.
 *
 * An axis along which the box is larger than @p within has the box centred on it. A box already inside is returned as it is.
 */
[[nodiscard]] inline AABB2D shifted_into(const AABB2D& box, const AABB2D& within) noexcept
{
    const auto offset = [](float low, float high, float from, float to) {
        if (high - low > to - from) {
            return (from + to - low - high) * 0.5F;
        }
        if (low < from) {
            return from - low;
        }
        return high > to ? to - high : 0.F;
    };
    return box.translated({ offset(box.min.x, box.max.x, within.min.x, within.max.x),
        offset(box.min.y, box.max.y, within.min.y, within.max.y) });
}

/**
 * @brief place() kept inside @p within.
 *
 * The region goes on @p side of @p anchor. Where it would pass an edge of @p within along that axis, the opposite side
 * is used if the region lies inside there. Then it is shifted_into() @p within along both axes, so where neither side
 * has room it stays on @p side and is moved off the edge instead. Side::Over is only shifted.
 *
 * @param within Where the region may stand.
 */
[[nodiscard]] inline AABB2D place_within(
    AABB2D anchor, Side side, float w, float h, const AABB2D& within,
    float gap = 0.F, Align align = Align::Center) noexcept
{
    AABB2D region = place(anchor, side, w, h, gap, align);
    if (side != Side::Over) {
        const bool horizontal = side == Side::Right || side == Side::Left;
        const auto inside = [&](const AABB2D& box) {
            return horizontal ? box.min.x >= within.min.x && box.max.x <= within.max.x
                              : box.min.y >= within.min.y && box.max.y <= within.max.y;
        };
        if (!inside(region)) {
            const Side opposite = side == Side::Right ? Side::Left
                : side == Side::Left                  ? Side::Right
                : side == Side::Above                 ? Side::Below
                                                      : Side::Above;
            const AABB2D flipped = place(anchor, opposite, w, h, gap, align);
            if (inside(flipped)) {
                region = flipped;
            }
        }
    }
    return shifted_into(region, within);
}

// =============================================================================
// HasBounds
// =============================================================================

/**
 * @brief Any type carrying a spatial footprint usable as a placement anchor.
 *
 * Satisfied by Portal::Forma::Mapped<T>, Collapsible, Scrollable, EntryGroup,
 * and Entry. AABB2D itself does not satisfy it, so the overloads below
 * never collide with the AABB2D-taking primaries.
 */
template <typename T>
concept HasBounds = requires(const T& t) {
    { t.bounds() } -> std::convertible_to<AABB2D>;
};

/// @brief Extract the anchor region from any HasBounds object.
template <HasBounds T>
[[nodiscard]] AABB2D bounds_of(const T& obj)
{
    return obj.bounds();
}

/// @brief place() accepting any HasBounds anchor.
template <HasBounds A>
[[nodiscard]] AABB2D place(
    const A& anchor, Side side, float w, float h,
    float gap = 0.F, Align align = Align::Center)
{
    return place(bounds_of(anchor), side, w, h, gap, align);
}

} // namespace MayaFlux::Kinesis
#include "Bounds.describe.hpp"
