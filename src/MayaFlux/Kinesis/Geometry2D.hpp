#pragma once

#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"

namespace MayaFlux::Kinesis {

// =============================================================================
// Filled shapes — Kakshya::Vertex, TRIANGLE_LIST topology
//
// All coordinates are 2D NDC (z = 0). These produce vertex arrays suitable
// for direct use with write_verts / FormaBuffer::submit / create_buffer.
// No index buffer is required; triangle fan decomposition is inlined.
// =============================================================================

/**
 * @brief Filled circle as a TRIANGLE_LIST triangle fan.
 *
 * Decomposes into (segments) triangles sharing a common center vertex.
 * Minimum @p segments is 3; values below are clamped.
 *
 * @param center   Circle center in NDC.
 * @param radius   Radius in NDC units.
 * @param segments Triangle count around the circumference.
 * @param color    Uniform fill color.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::Vertex> filled_circle(
    glm::vec2 center,
    float radius,
    uint32_t segments,
    glm::vec4 color = glm::vec4(1.F));

/**
 * @brief Filled annulus (ring) as a TRIANGLE_LIST quad strip.
 *
 * Produces two triangles per angular segment between @p inner_r and
 * @p outer_r. Minimum @p segments is 3.
 *
 * @param center   Ring center in NDC.
 * @param inner_r  Inner radius in NDC units.
 * @param outer_r  Outer radius in NDC units.
 * @param segments Quad count around the circumference.
 * @param color    Uniform fill color.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::Vertex> filled_ring(
    glm::vec2 center,
    float inner_r,
    float outer_r,
    uint32_t segments,
    glm::vec4 color = glm::vec4(1.F));

/**
 * @brief Filled regular n-gon as a TRIANGLE_LIST triangle fan.
 *
 * Vertices are placed on a circle of @p radius, starting at
 * @p rotation_rad from +X, CCW. Minimum @p sides is 3.
 *
 * @param center       Polygon center in NDC.
 * @param radius       Circumradius in NDC units.
 * @param sides        Number of sides. Clamped to minimum 3.
 * @param rotation_rad Starting angle in radians from +X axis.
 * @param color        Uniform fill color.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::Vertex> filled_polygon(
    glm::vec2 center,
    float radius,
    uint32_t sides,
    float rotation_rad = 0.F,
    glm::vec4 color = glm::vec4(1.F));

/**
 * @brief Ear-clipping triangulation of a polygon with optional holes, as index triples.
 *
 * @p pts holds the outer ring first, then each hole ring in turn. @p hole_starts
 * gives the index of the first point of each hole, in increasing order. Each
 * triple indexes @p pts. Depends only on the point positions, so the result can
 * be cached and reused while the positions are unchanged, or scaled along one
 * axis by a positive factor. Winding may be either direction.
 *
 * Every ring must be simple, rings must not cross or touch one another, and
 * each hole must lie inside the outer ring and outside the others. Holes are
 * joined to the outer ring by bridges to visible vertices, then the merged ring
 * is clipped. Work is O(n^2) per clipped ear, plus O(n^2) per hole for bridging.
 * Any violation, or fewer than three points in a ring, yields an empty vector.
 *
 * @param pts         Ring points in NDC: outer ring, then holes.
 * @param hole_starts Index of the first point of each hole. Empty for no holes.
 */
[[nodiscard]] MAYAFLUX_API std::vector<std::array<uint32_t, 3>> triangulate_polygon(
    std::span<const glm::vec2> pts,
    std::span<const uint32_t> hole_starts = {});

/**
 * @brief Filled simple polygon from an arbitrary point list, TRIANGLE_LIST.
 *
 * Triangulates by ear clipping, so concave outlines are supported. Winding
 * may be either direction. Work is O(n^2) per clipped ear, so large outlines
 * cost more. Fewer than three points, or an outline that cannot be
 * triangulated (self-intersecting or collinear), yields an empty vector.
 *
 * @param pts   Outline vertices in NDC, in order around the polygon.
 * @param color Uniform fill color.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::Vertex> fill_polygon(
    std::span<const glm::vec2> pts,
    glm::vec4 color = glm::vec4(1.F));

/**
 * @brief Filled triangles over a point list with a color at each point, TRIANGLE_LIST.
 *
 * For a triangulation already made, such as by triangulate_polygon, so it can be
 * kept while colors or a positive scale along an axis change.
 *
 * @param pts       Points the triangles index.
 * @param triangles Index triples. One that reaches past @p pts or @p colors is left out.
 * @param colors    One for each point.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::Vertex> fill_polygon(
    std::span<const glm::vec2> pts,
    std::span<const std::array<uint32_t, 3>> triangles,
    std::span<const glm::vec4> colors);

/**
 * @brief Filled rect with per-corner colors, TRIANGLE_STRIP (4 vertices).
 *
 * Vertex order matches filled_rect: BL, BL-top, BR, BR-top (TRIANGLE_STRIP).
 * Drop-in replacement for filled_rect when a gradient fill is needed.
 *
 * @param region   NDC axis-aligned bounds.
 * @param color_bl Bottom-left corner color.
 * @param color_br Bottom-right corner color.
 * @param color_tl Top-left corner color.
 * @param color_tr Top-right corner color.
 */
[[nodiscard]] MAYAFLUX_API std::array<Kakshya::Vertex, 4> filled_rect_gradient(
    AABB2D region,
    glm::vec4 color_bl,
    glm::vec4 color_br,
    glm::vec4 color_tl,
    glm::vec4 color_tr);

/**
 * @brief Filled rounded rectangle as a TRIANGLE_LIST mesh.
 *
 * Composed of a center rect, four edge rects, and four corner fans.
 * @p corner_radius is clamped to half the shorter axis to prevent overlap.
 * Minimum @p corner_segments is 1.
 *
 * @param region          NDC axis-aligned bounds.
 * @param corner_radius   Radius of each rounded corner in NDC units.
 * @param corner_segments Triangle count per quarter-circle corner arc.
 * @param color           Uniform fill color.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::Vertex> filled_rounded_rect(
    AABB2D region,
    float corner_radius,
    uint32_t corner_segments,
    glm::vec4 color = glm::vec4(1.F));

/**
 * @brief Filled circular arc sector (pie slice) as a TRIANGLE_LIST fan.
 *
 * @p angle_start and @p angle_end are in radians, measured from +X CCW.
 * Minimum @p segments is 1.
 *
 * @param center      Arc center in NDC.
 * @param radius      Radius in NDC units.
 * @param angle_start Start angle in radians.
 * @param angle_end   End angle in radians.
 * @param segments    Triangle count over the arc span.
 * @param color       Uniform fill color.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::Vertex> filled_arc(
    glm::vec2 center,
    float radius,
    float angle_start,
    float angle_end,
    uint32_t segments,
    glm::vec4 color = glm::vec4(1.F));

/**
 * @brief Sample a circular arc as ordered NDC positions.
 *
 * Produces @p segments + 1 points along the arc from @p angle_start to
 * @p angle_end, suitable as path input to stroke_slider or any other
 * function consuming a @c span<const glm::vec2> path.
 *
 * @param center      Arc center in NDC.
 * @param radius_x    Horizontal radius in NDC units.
 * @param radius_y    Vertical radius in NDC units (use == radius_x for a circle).
 * @param angle_start Start angle in radians from +X, CCW.
 * @param angle_end   End angle in radians from +X, CCW.
 * @param segments    Number of segments; produces segments+1 points.
 */
[[nodiscard]] MAYAFLUX_API std::vector<glm::vec2> arc_path(
    glm::vec2 center,
    float radius_x,
    float radius_y,
    float angle_start,
    float angle_end,
    uint32_t segments);

// =============================================================================
// Outlines — Kakshya::LineVertex, LINE_LIST topology
//
// Each function produces adjacent vertex pairs for LINE_LIST draw.
// LINE_STRIP callers can use every other vertex as the strip is equivalent
// for these closed/open forms, but LINE_LIST is the canonical output to
// match the existing Forma pipeline (radial, stroke_slider precedent).
// =============================================================================

/**
 * @brief Circle outline as a LINE_LIST (closed loop, 2 * segments vertices).
 *
 * Each segment is one line: [ring[i], ring[(i+1) % segments]].
 * Minimum @p segments is 3.
 *
 * @param center    Circle center in NDC.
 * @param radius    Radius in NDC units.
 * @param segments  Edge count around the circumference.
 * @param color     Uniform line color.
 * @param thickness Line thickness (maps to LineVertex::thickness).
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::LineVertex> circle_outline(
    glm::vec2 center,
    float radius,
    uint32_t segments,
    glm::vec4 color = glm::vec4(1.F),
    float thickness = 1.F);

/**
 * @brief Arc outline as a LINE_LIST (open curve, 2 * segments vertices).
 *
 * @p angle_start and @p angle_end are in radians from +X, CCW.
 * Minimum @p segments is 1.
 *
 * @param center      Arc center in NDC.
 * @param radius      Radius in NDC units.
 * @param angle_start Start angle in radians.
 * @param angle_end   End angle in radians.
 * @param segments    Edge count over the arc span.
 * @param color       Uniform line color.
 * @param thickness   Line thickness.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::LineVertex> arc_outline(
    glm::vec2 center,
    float radius,
    float angle_start,
    float angle_end,
    uint32_t segments,
    glm::vec4 color = glm::vec4(1.F),
    float thickness = 1.F);

/**
 * @brief Rectangle outline as a LINE_LIST (4 edges, 8 vertices).
 *
 * @param region    NDC axis-aligned bounds.
 * @param color     Uniform line color.
 * @param thickness Line thickness.
 */
[[nodiscard]] MAYAFLUX_API std::array<Kakshya::LineVertex, 8> rect_outline(
    AABB2D region,
    glm::vec4 color = glm::vec4(1.F),
    float thickness = 1.F);

/**
 * @brief Polyline as a LINE_LIST (open path, 2 * (pts.size() - 1) vertices).
 *
 * Converts a span of NDC vec2 positions into adjacent LineVertex pairs.
 * Suitable for waveform traces, cable routes, and arbitrary open curves.
 *
 * @param pts       Ordered path vertices in NDC.
 * @param color     Uniform line color.
 * @param thickness Line thickness.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::LineVertex> polyline(
    std::span<const glm::vec2> pts,
    glm::vec4 color = glm::vec4(1.F),
    float thickness = 1.F);

/**
 * @brief Polyline with per-vertex colors as a LINE_LIST.
 *
 * @p pts and @p colors must have equal length. Each line segment blends
 * from the color at its start vertex to the color at its end vertex.
 *
 * @param pts    Ordered path vertices in NDC.
 * @param colors Per-vertex colors. Must match @p pts in size.
 * @param thickness Line thickness applied uniformly.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::LineVertex> polyline_colored(
    std::span<const glm::vec2> pts,
    std::span<const glm::vec4> colors,
    float thickness = 1.F);

/**
 * @brief Closed outlines of one or more rings as a LINE_LIST, such as a polygon and its holes.
 *
 * Rings are laid out as for triangulate_polygon.
 *
 * @param pts         Ring points: the first ring, then each further one.
 * @param ring_starts Index of the first point of each ring after the first, increasing.
 * @param colors      One for each point. A mismatch yields an empty vector.
 * @param thickness   Line thickness.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::LineVertex> ring_outlines(
    std::span<const glm::vec2> pts,
    std::span<const uint32_t> ring_starts,
    std::span<const glm::vec4> colors,
    float thickness = 1.F);

/**
 * @brief Regular n-gon outline as a LINE_LIST (closed loop, 2 * sides vertices).
 *
 * @param center       Polygon center in NDC.
 * @param radius       Circumradius in NDC units.
 * @param sides        Side count. Clamped to minimum 3.
 * @param rotation_rad Starting angle in radians from +X axis.
 * @param color        Uniform line color.
 * @param thickness    Line thickness.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::LineVertex> polygon_outline(
    glm::vec2 center,
    float radius,
    uint32_t sides,
    float rotation_rad = 0.F,
    glm::vec4 color = glm::vec4(1.F),
    float thickness = 1.F);

/**
 * @brief Boundary of a rectangle with elliptic corners, in order, counter clockwise.
 *
 * A radius of zero on either axis gives the four corners.
 *
 * @param region          Axis aligned bounds.
 * @param radius          Corner radius on each axis, clamped to half the side.
 * @param corner_segments Segments of each quarter arc, at least 1.
 */
[[nodiscard]] MAYAFLUX_API std::vector<glm::vec2> rounded_rect_ring(
    AABB2D region,
    glm::vec2 radius,
    uint32_t corner_segments);

/**
 * @brief Outward unit normal at each point of a closed ring, whichever way it winds.
 *
 * @param ring Points in order around a simple polygon. Repeated points are allowed.
 * @param unit Length on each axis that counts as 1, to measure where the axes differ.
 * @return One normal for each point, in that measure. Empty for fewer than 3 points.
 */
[[nodiscard]] MAYAFLUX_API std::vector<glm::vec2> ring_normals(
    std::span<const glm::vec2> ring,
    glm::vec2 unit = glm::vec2(1.F));

/**
 * @brief A closed ring moved a distance along its normals, with mitred corners.
 *
 * Point i of the result belongs to point i of the ring, so the two bound a band.
 * Moving inward past a corner's radius, or into a narrow part, crosses itself.
 *
 * @param ring     Points in order around a simple polygon.
 * @param distance Positive outward, negative inward, in multiples of @p unit.
 *                 A mitre is no longer than four times it.
 * @param unit     Length on each axis that counts as 1.
 */
[[nodiscard]] MAYAFLUX_API std::vector<glm::vec2> offset_ring(
    std::span<const glm::vec2> ring,
    float distance,
    glm::vec2 unit = glm::vec2(1.F));

/**
 * @brief Whether a point is inside a closed ring, by the even odd rule.
 *
 * Decided from the edges alone, so no interior point falls between pieces.
 */
[[nodiscard]] MAYAFLUX_API bool ring_contains(std::span<const glm::vec2> ring, glm::vec2 point);

/**
 * @brief The surface between two closed rings of equal size, TRIANGLE_LIST.
 *
 * @param first         One ring.
 * @param second        The other, point for point.
 * @param first_colors  One color, or one for each point of @p first.
 * @param second_colors One color, or one for each point of @p second.
 * @return Six vertices for each point, empty when the sizes do not agree.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Kakshya::Vertex> ring_band(
    std::span<const glm::vec2> first,
    std::span<const glm::vec2> second,
    std::span<const glm::vec4> first_colors,
    std::span<const glm::vec4> second_colors);

} // namespace MayaFlux::Kinesis
