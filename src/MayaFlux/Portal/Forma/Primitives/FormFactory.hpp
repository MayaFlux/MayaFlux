#pragma once

#include "Geometry.hpp"
#include "MayaFlux/Portal/Forma/Target.hpp"

#include "MayaFlux/Portal/Forma/Context.hpp"

#include "MayaFlux/Kinesis/Spatial/Projection.hpp"

namespace MayaFlux::Portal::Forma::Geometry {

/**
 * @brief Register a drag handler writing a projected cursor position to @p state.
 *
 * The projection carries the geometry-specific mapping.
 * Kinesis::Projection supplies the inverses matching the geometry functions
 * above: axis_fraction for the faders, unit_square for position_picker,
 * angle_fraction for radial, path_fraction for stroke_slider.
 *
 * @param ctx     Context owning the element's callbacks.
 * @param id      Element id returned from create_element.
 * @param state   MappedState written on each drag event.
 * @param project NDC to value mapping.
 * @param btn     Mouse button that must be held.
 */
template <typename T>
void wire_drag(
    Context& ctx,
    uint32_t id,
    std::shared_ptr<MappedState<T>> state,
    std::function<T(glm::vec2)> project,
    IO::MouseButtons btn = IO::MouseButtons::Left)
{
    if (!state || !project)
        return;

    ctx.wire_drag(
        id,
        [state = std::move(state), project = std::move(project)](glm::vec2 ndc) {
            state->write(project(ndc));
        },
        btn);
}

/**
 * @brief Wire drag interaction for a drawable canvas element.
 *
 * Registers a left-button drag callback on @p ctx that maps NDC cursor
 * position to a sample index and amplitude, writes into @p state, and
 * increments the version. Linear interpolation fills the range between the
 * previously touched index and the current one, preventing sparse samples
 * under fast drag.
 *
 * @param ctx     Context owning the element.
 * @param id      Element id from the Mapped.
 * @param state   MappedState<vector<float>> to write into.
 * @param bounds  Canvas NDC bounds — must match those passed to drawable_canvas().
 */
MAYAFLUX_API void wire_canvas_drag(
    Context& ctx,
    uint32_t id,
    const std::shared_ptr<MappedState<std::vector<float>>>& state,
    Kinesis::AABB2D bounds);

/**
 * @brief Produce a Form::wire that registers a drag writing a projected
 *        cursor position.
 *
 * @param project NDC to value mapping, from Kinesis::Projection.
 * @param btn     Mouse button that must be held.
 */
template <typename T>
[[nodiscard]] auto drag_with(
    std::function<T(glm::vec2)> project,
    IO::MouseButtons btn = IO::MouseButtons::Left)
{
    return [project = std::move(project), btn](
               Context& ctx, uint32_t id, std::shared_ptr<MappedState<T>> state) {
        wire_drag<T>(ctx, id, std::move(state), project, btn);
    };
}

/**
 * @brief Produce a Form::wire that registers a press flipping a bool state.
 */
[[nodiscard]] inline auto press_flip(IO::MouseButtons btn = IO::MouseButtons::Left)
{
    return [btn](Context& ctx, uint32_t id, std::shared_ptr<MappedState<bool>> state) {
        ctx.on_press(id, btn, [state = std::move(state)](uint32_t, glm::vec2) {
            state->write(!state->value);
        });
    };
}

/**
 * @brief Produce a Form::wire that registers canvas painting over @p bounds.
 */
[[nodiscard]] inline auto paint_over(Kinesis::AABB2D bounds)
{
    return [bounds](Context& ctx, uint32_t id,
               const std::shared_ptr<MappedState<std::vector<float>>>& state) {
        wire_canvas_drag(ctx, id, state, bounds);
    };
}

/**
 * @brief Produce a Form::wire that moves one of a set of points held in the unit square of @p bounds.
 *
 * A press grabs the point nearest it within @p radius, the earlier on a tie, a
 * drag moves that point clamped to @p bounds, and the release lets go. A press
 * that reaches none grabs nothing. Whatever draws the points is the caller's.
 *
 * @param bounds      NDC region the unit square is mapped onto.
 * @param radius      Farthest NDC distance from a point at which a press grabs it.
 * @param picked      Told on every press which point it grabbed, or nothing.
 * @param live_offset Optional. Current translation of the drawn area.
 * @param btn         Mouse button that grabs.
 */
[[nodiscard]] MAYAFLUX_API Form<std::vector<glm::vec2>>::Wire grab_nearest(
    Kinesis::AABB2D bounds,
    float radius,
    std::function<void(std::optional<size_t>)> picked = {},
    const std::function<glm::vec2()>& live_offset = {},
    IO::MouseButtons btn = IO::MouseButtons::Left);

/**
 * @brief Produce a Form::wire that writes the cursor position on hover.
 *
 * No button held. For geometry whose value is an NDC position rather than
 * a normalized parameter.
 */
[[nodiscard]] inline auto follow_move()
{
    return [](Context& ctx, uint32_t id, std::shared_ptr<MappedState<glm::vec2>> state) {
        ctx.on_move(id, [state = std::move(state)](uint32_t, glm::vec2 ndc) {
            state->write(ndc);
        });
    };
}

// =============================================================================
// Horizontal fader
//
// Value in [0, 1] moves a handle quad along a track quad.
// Two quads: track (static) and handle (value-driven).
// Both written as TRIANGLE_STRIP pairs into a single buffer.
//
// Track: full extent of bounds.
// Handle: small square at x = bounds.min.x + value * bounds.width().
//
// =============================================================================

/**
 * @brief Geometry function for a horizontal fader in NDC space.
 * The whole bounds receive a press, which moves the value there; a drag continues it.
 * @param bounds       Full extent of the fader in NDC.
 * @param handle_w     Handle width in NDC units.
 * @param track_color  Track quad color.
 * @param handle_color Handle quad color.
 * @param live_offset  Optional. Current translation of the drawn fader,
 *                      e.g. a Scrollable's live scroll offset. Shifts both
 *                      the rendered geometry and the drag's cursor mapping.
 */
[[nodiscard]] MAYAFLUX_API Form<float> horizontal_fader(
    Kinesis::AABB2D bounds,
    float handle_w,
    glm::vec3 track_color = glm::vec3(0.3F),
    glm::vec3 handle_color = glm::vec3(0.9F),
    const std::function<glm::vec2()>& live_offset = {});

// =============================================================================
// Vertical fader
//
// Symmetric counterpart to horizontal_fader. Value in [0, 1] moves a handle
// quad upward along a track quad.
//
// Track: thin vertical band through the center of bounds.
// Handle: small square at y = bounds.min.y + value * (bounds.height() - handle_h).
//
// Topology: TRIANGLE_STRIP (two quad pairs via to_mesh_vertices).
// =============================================================================

/**
 * @brief Geometry function for a vertical fader in NDC space.
 * The whole bounds receive a press, which moves the value there; a drag continues it.
 * @param bounds       Full extent of the fader in NDC.
 * @param handle_h     Handle height in NDC units.
 * @param track_color  Track quad color.
 * @param handle_color Handle quad color.
 * @param live_offset  Optional. Current translation of the drawn fader.
 */
[[nodiscard]] MAYAFLUX_API Form<float> vertical_fader(
    Kinesis::AABB2D bounds,
    float handle_h,
    glm::vec3 track_color = glm::vec3(0.3F),
    glm::vec3 handle_color = glm::vec3(0.9F),
    const std::function<glm::vec2()>& live_offset = {});

// =============================================================================
// Radial / arc
//
// Value in [0, 1] sweeps an indicator line around the centre of a region.
// angle_start and angle_end in radians, measured from +X, CCW.
// Produces a LINE_LIST of two vertices: centre to indicator tip.
//
// The radius is the region's smaller half-extent, so the sweep is inscribed
// regardless of aspect. For a centre and radius, build the region with
// Kinesis::AABB2D::from_ndc(centre, glm::vec2(radius)).
// =============================================================================

/**
 * @brief Geometry function for a radial indicator in NDC space.
 * @param region      NDC region the arc is inscribed in.
 * @param angle_start Start angle in radians (value = 0).
 * @param angle_end   End angle in radians (value = 1).
 * @param color       Line color.
 * @param live_offset Optional. Current translation of the drawn indicator.
 * @param line_width  Width of the drawn line in pixels.
 */
[[nodiscard]] MAYAFLUX_API Form<float> radial(
    Kinesis::AABB2D region,
    float angle_start,
    float angle_end,
    glm::vec3 color = glm::vec3(0.9F),
    const std::function<glm::vec2()>& live_offset = {},
    float line_width = 3.0F);

// =============================================================================
// Point
//
// Value is glm::vec2 in NDC space. Produces a single POINT_LIST vertex.
// Hit region is a circle centered on the point.
// Use as a cursor follower, node handle, or any positioned point primitive.
// =============================================================================

/**
 * @brief Geometry function for a positioned point in NDC space.
 *
 * Value type is glm::vec2 (NDC position). Renders a single PointVertex
 * and sets a circular hit region centered on the position. Suitable as
 * a cursor follower, node handle, or any draggable point primitive.
 *
 * @param color      Point color.
 * @param size       Point size in pixels.
 * @param hit_radius Hit region radius in NDC units.
 */
[[nodiscard]] MAYAFLUX_API Form<glm::vec2> point(
    glm::vec3 color = glm::vec3(1.0F),
    float size = 10.0F,
    float hit_radius = 0.04F);

// =============================================================================
// 2D position picker
//
// Value is glm::vec2 in [0,1]x[0,1], mapped to a point inside bounds.
// Produces a single POINT_LIST vertex at the mapped position.
// =============================================================================

/**
 * @brief Geometry function for a 2D position picker in NDC space.
 * @param bounds      Full extent of the pick area in NDC.
 * @param color       Point color.
 * @param size        Point size in pixels.
 * @param live_offset Optional. Current translation of the drawn area.
 */
[[nodiscard]] MAYAFLUX_API Form<glm::vec2> position_picker(
    Kinesis::AABB2D bounds,
    glm::vec3 color = glm::vec3(0.9F),
    float size = 8.0F,
    const std::function<glm::vec2()>& live_offset = {});

// =============================================================================
// Stroke slider
//
// Value in [0, 1] positions a handle point along a user-supplied polyline.
// Renders two layers: the full path as a LINE_LIST in track_color, a
// highlighted prefix segment from path start to the handle position in
// fill_color, and a PointVertex handle on a caller-supplied secondary buffer.
//
// The secondary buffer must be a POINT_LIST FormaBuffer registered with the
// same BufferManager and window before this function is called. The caller
// adds it as a separate Element and relates it to the path element via
// Layer::relate_to so removal and visibility cascade.
//
// Hit region: stroke_bounds over the full path at half_thickness.
// bounds_hint: tight AABB enclosing all path points.
//
// Topology for the path buffer: LINE_LIST.
// Topology for the handle buffer: POINT_LIST.
// =============================================================================

/**
 * @brief Geometry function for a value scrubber along an arbitrary polyline.
 *
 * Value in [0, 1] maps to arc-length position along @p path. The full path
 * is rendered as a LINE_LIST in @p track_color; the prefix from the path
 * start to the handle position is rendered in @p fill_color. The handle
 * itself is a PointVertex submitted to @p handle_buf each sync.
 *
 * @param path           Ordered polyline vertices in NDC. Copied into closure.
 * @param handle_buf     POINT_LIST FormaBuffer for the handle point.
 *                       Must be registered and have setup_rendering called.
 * @param half_thickness Hit region half-thickness in NDC units.
 * @param track_color    Color of the full path.
 * @param fill_color     Color of the prefix segment up to the handle.
 * @param handle_color   Color of the handle point.
 * @param handle_size    Handle point size in pixels.
 * @param live_offset    Optional. Current translation of the drawn path.
 * @param line_width     Width of the drawn path in pixels.
 */
[[nodiscard]] MAYAFLUX_API Form<float> stroke_slider(
    std::span<const glm::vec2> path,
    FormaTarget handle_buf,
    float half_thickness = 0.02F,
    glm::vec3 track_color = glm::vec3(0.3F),
    glm::vec3 fill_color = glm::vec3(0.2F, 0.6F, 1.0F),
    glm::vec3 handle_color = glm::vec3(0.95F),
    float handle_size = 10.0F,
    const std::function<glm::vec2()>& live_offset = {},
    float line_width = 3.0F);

// =============================================================================
// Toggle
//
// Value type: bool. Renders a filled rect in one of two colors.
// The geometry function is purely visual — it carries no interaction.
// The caller wires on_press to flip state->value:
//
//   surface.ctx().on_press(el.element.id, IO::MouseButtons::Left,
//       [state = el.state](uint32_t, glm::vec2) {
//           state->write(!state->value);
//       });
//
// Topology: TRIANGLE_STRIP (4 MeshVertex via to_mesh_vertices).
// =============================================================================

/**
 * @brief Geometry function for a boolean toggle in NDC space.
 *
 * Renders @p region as a filled rect in @p color_off or @p color_on based
 * on the current bool value. Interaction is the caller's responsibility.
 *
 * @param region      NDC bounds of the toggle.
 * @param color_off   Fill color when false.
 * @param color_on    Fill color when true.
 * @param live_offset Optional. Current translation of the drawn toggle -
 *                     the wire (press_flip) does no coordinate math itself,
 *                     so only the geometry needs this.
 */
[[nodiscard]] MAYAFLUX_API Form<bool> toggle(
    Kinesis::AABB2D region,
    glm::vec3 color_off = glm::vec3(0.25F),
    glm::vec3 color_on = glm::vec3(0.2F, 0.7F, 0.4F),
    const std::function<glm::vec2()>& live_offset = {});

/**
 * @brief A box with a tick in it when the value is true. A press flips it.
 *
 * @param region      NDC bounds of the box. Give it the same width and height in pixels.
 * @param box_color   Inside of the box.
 * @param edge_color  Its rim.
 * @param tick_color  The tick.
 * @param live_offset Optional. Current translation of the drawn box.
 */
[[nodiscard]] MAYAFLUX_API Form<bool> tick_box(
    Kinesis::AABB2D region,
    glm::vec3 box_color = glm::vec3(0.12F),
    glm::vec3 edge_color = glm::vec3(0.55F),
    glm::vec3 tick_color = glm::vec3(0.3F, 0.8F, 0.5F),
    const std::function<glm::vec2()>& live_offset = {});

/**
 * @brief A toggle that is true only while the left button holds it.
 *
 * True on press, false on release, and false when the pointer leaves, since a
 * release elsewhere is not delivered to the element.
 */
[[nodiscard]] MAYAFLUX_API Form<bool> momentary(
    Kinesis::AABB2D region,
    glm::vec3 color_off = glm::vec3(0.25F),
    glm::vec3 color_on = glm::vec3(0.9F, 0.55F, 0.2F),
    const std::function<glm::vec2()>& live_offset = {});

/**
 * @brief A horizontal track with two handles, for a low and a high value.
 *
 * The value is x low and y high, both in [0, 1]. A press takes the nearer
 * handle, which then follows the drag and does not pass the other.
 *
 * @param region       NDC bounds of the track.
 * @param handle_width Width of each handle in NDC units.
 */
[[nodiscard]] MAYAFLUX_API Form<glm::vec2> range_fader(
    Kinesis::AABB2D region,
    float handle_width = 0.03F,
    glm::vec3 track_color = glm::vec3(0.25F),
    glm::vec3 fill_color = glm::vec3(0.2F, 0.6F, 1.0F),
    glm::vec3 handle_color = glm::vec3(0.95F),
    const std::function<glm::vec2()>& live_offset = {});

// =============================================================================
// Level meter
//
// Value type: float in [0, 1]. Renders a filled bar from the origin edge of
// bounds proportional to the value, with the remainder as a second color.
// No handle, no hit region. Suitable for audio level, progress, any scalar readout.
//
// Orientation:
//   horizontal = true  - bar grows left to right
//   horizontal = false - bar grows bottom to top
//
// Topology: TRIANGLE_STRIP (two quad pairs via to_mesh_vertices).
// =============================================================================

/**
 * @brief Geometry function for a level meter in NDC space.
 *
 * No interaction. Drive from a node via bridge().at(el.state).bind(node).
 *
 * @param bounds      Full extent of the meter in NDC.
 * @param horizontal  True for left-to-right fill, false for bottom-to-top.
 * @param fill_color  Color of the active (filled) portion.
 * @param track_color Color of the inactive remainder.
 * @param live_offset Optional. Current translation of the drawn meter.
 */
[[nodiscard]] MAYAFLUX_API Form<float> level_meter(
    Kinesis::AABB2D bounds,
    bool horizontal = true,
    glm::vec3 fill_color = glm::vec3(0.2F, 0.7F, 0.3F),
    glm::vec3 track_color = glm::vec3(0.15F),
    const std::function<glm::vec2()>& live_offset = {});

// =============================================================================
// Crosshair
//
// Value type: glm::vec2 (NDC position). Renders two LINE_LIST segments —
// horizontal and vertical — crossing at the value position.
// Hit region: circle centered on the position.
//
// Pairs naturally with position_picker sharing the same MappedState<glm::vec2>.
// Topology: LINE_LIST (4 LineVertex).
// =============================================================================

/**
 * @brief Geometry function for a crosshair indicator in NDC space.
 *
 * @param arm_len    Half-length of each arm in NDC units.
 * @param color      Line color.
 * @param thickness  Line thickness (maps to LineVertex::thickness).
 * @param hit_radius Hit region radius in NDC units.
 */
[[nodiscard]] MAYAFLUX_API Form<glm::vec2> crosshair(
    float arm_len = 0.04F,
    glm::vec3 color = glm::vec3(0.9F),
    float thickness = 1.F,
    float hit_radius = 0.05F);

// =============================================================================
// Drawable canvas
//
// value is vector<float> of N samples in [0, 1] mapped to the Y axis.
// X positions are distributed evenly across bounds.
// Renders as LINE_LIST: N-1 segments connecting adjacent samples.
//
// on_drag callback pattern:
//   ctx->on_drag(el.element.id, IO::MouseButtons::Left,
//       [&el, bounds](uint32_t, glm::vec2 ndc) {
//           auto& v = el.state->value;
//           const float t = (ndc.x - bounds.min.x) / bounds.width();
//           const size_t i = static_cast<size_t>(
//               std::clamp(t, 0.F, 1.F) * (v.size() - 1));
//           const float a = (ndc.y - bounds.min.y) / bounds.height();
//           v[i] = std::clamp(a, 0.F, 1.F);
//           ++el.state->version;
//       });
//
// For sparse-sample prevention at high drag speed, interpolate between the
// previous and current index before calling state->write().
//
// Topology: LINE_LIST.
// =============================================================================

/**
 * @brief Geometry function for a drawable curve canvas in NDC space.
 *
 * Renders the sample vector as a LINE_LIST polyline. Each adjacent sample
 * pair becomes one segment. The hit region covers the full canvas bounds.
 *
 * @param bounds      Canvas extent in NDC.
 * @param color       Line color.
 * @param thickness   LineVertex thickness value.
 * @param live_offset Optional. Current translation of the drawn canvas -
 *                     geometry only. paint_over()/wire_canvas_drag() do
 *                     their own inline cursor math, not routed through
 *                     Kinesis::Projection, and are not offset-aware here.
 * @param samples     Sample count the canvas will hold. Sizes the buffer so
 *                     the first draw does not reallocate. Zero keeps the
 *                     default capacity.
 */
[[nodiscard]] MAYAFLUX_API Form<std::vector<float>> drawable_canvas(
    Kinesis::AABB2D bounds,
    glm::vec3 color = glm::vec3(0.8F),
    float thickness = 1.5F,
    const std::function<glm::vec2()>& live_offset = {},
    size_t samples = 0);

// =============================================================================
// Handle path
//
// Value is a vector of glm::vec2 in [0,1]x[0,1], each mapped to a point
// inside bounds. The points are drawn as a connected open stroke with a small
// box at each one. A press grabs the nearest point within grab_radius, a
// drag moves it clamped to bounds, and the release lets go.
//
// Hit region: bounds, so a press anywhere in the area reaches the wire.
// Topology: LINE_LIST (LineVertex).
// =============================================================================

/**
 * @brief Geometry function for a path of draggable points in NDC space.
 *
 * The state holds the points in unit space, so any writer sees positions
 * independent of where the area sits on the surface.
 *
 * @param bounds       NDC region the unit square is mapped onto.
 * @param handles      Point count the buffer is sized for.
 * @param path_color   Stroke color.
 * @param handle_color Color of the box drawn at each point.
 * @param thickness    LineVertex thickness of the stroke and the boxes.
 * @param handle_size  Side of each box in NDC units.
 * @param grab_radius  Largest NDC distance from a point at which a press grabs it.
 * @param live_offset  Optional. Current translation of the drawn area.
 */
[[nodiscard]] MAYAFLUX_API Form<std::vector<glm::vec2>> handle_path(
    Kinesis::AABB2D bounds,
    size_t handles,
    glm::vec3 path_color = glm::vec3(0.3F, 0.7F, 1.F),
    glm::vec3 handle_color = glm::vec3(0.95F),
    float thickness = 1.5F,
    float handle_size = 0.03F,
    float grab_radius = 0.1F,
    const std::function<glm::vec2()>& live_offset = {});

// =============================================================================
// Scroll indicator
//
// Value type: glm::vec2, matching Scrollable::indicator()'s
// (position_frac, extent_frac) contract exactly. x is 0 at the top of
// content, 1 at the fully scrolled bottom; y is the viewport/content
// height ratio. Renders a single filled bar within track: length is
// extent_frac of track's height, position slides from track's top to its
// bottom as position_frac goes 0 -> 1.
//
// bounds_hint is the full, fixed track rather than the (small, moving)
// bar itself, so Scrollable::indicator()'s drag wiring accepts a grab
// anywhere along the track, not just precisely on the current bar.
//
// The obvious default, not a privileged one: any GeometryFn<glm::vec2>
// reacting to the same pair works identically with
// Scrollable::indicator(). A squiggle, a sampled texture, anything
// computable.
//
// Topology: TRIANGLE_STRIP (4 MeshVertex via to_mesh_vertices).
// =============================================================================

/**
 * @brief Geometry function for Scrollable's default scroll indicator visual.
 *
 * @param track NDC region the bar travels within, the same region passed
 *              to Scrollable::indicator()'s own track parameter.
 * @param color Bar fill color.
 */
[[nodiscard]] MAYAFLUX_API Form<glm::vec2> scroll_indicator(
    Kinesis::AABB2D track,
    glm::vec3 color = glm::vec3(0.5F, 0.5F, 0.55F));

/**
 * @brief Segments of one thickness, each its own colour. LINE_LIST.
 *
 * The state is seven floats a segment: the two ends as x, y, x, y, then red,
 * green and blue. An empty state draws nothing.
 */
[[nodiscard]] MAYAFLUX_API GeometryFn<std::vector<float>> tinted_lines(float thickness);

/**
 * @brief Rounded boxes, each its own colour. TRIANGLE_LIST.
 *
 * The state is seven floats a box: left, right, bottom, top, then red, green and
 * blue. An empty state draws nothing.
 *
 * @param pixel Size of a pixel in the surface's units.
 * @param radius Corner radius in pixels.
 */
[[nodiscard]] MAYAFLUX_API GeometryFn<std::vector<float>> tinted_boxes(glm::vec2 pixel, float radius);

/**
 * @brief Boxes that each show part of an image bound with Layer::bind_picture. TRIANGLE_LIST.
 *
 * The state is twelve floats a box: left, right, bottom, top, then the part of the
 * image shown as left, right, top and bottom in the image's own 0 to 1 (so 0, 1, 0, 1
 * is the whole of it, with its top edge up), then the index bind_picture gave, and
 * last red, green and blue, which the image is multiplied by (1, 1, 1 shows it as it
 * is). The image's own alpha is kept. An empty state draws nothing.
 *
 * Draws only on a surface's own batch, where the slots are, and shares it with every other
 * shape of the layer.
 */
[[nodiscard]] MAYAFLUX_API GeometryFn<std::vector<float>> pictured_boxes();

} // namespace MayaFlux::Portal::Forma::Geometry
