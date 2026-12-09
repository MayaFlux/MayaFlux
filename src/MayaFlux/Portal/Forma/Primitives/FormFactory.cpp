#include "FormFactory.hpp"

#include "Contoured.hpp"

#include "MayaFlux/Kinesis/Geometry2D.hpp"
#include "MayaFlux/Kinesis/GeometryPrimitives.hpp"
#include "MayaFlux/Kinesis/Spatial/Stroke.hpp"

namespace MayaFlux::Portal::Forma::Geometry {

namespace {
    void join_strip(std::vector<Kakshya::MeshVertex>& strip, const std::vector<Kakshya::MeshVertex>& quad)
    {
        strip.push_back(strip.back());
        strip.push_back(quad.front());
        strip.insert(strip.end(), quad.begin(), quad.end());
    }

    Form<float>::Wire seek_with(std::function<float(glm::vec2)> project)
    {
        return [project = std::move(project)](
                   Context& ctx, uint32_t id, std::shared_ptr<MappedState<float>> state) {
            if (!state || !project)
                return;
            ctx.on_press(id, IO::MouseButtons::Left,
                [state, project](uint32_t, glm::vec2 ndc) {
                    state->write(project(ndc));
                });
            wire_drag<float>(ctx, id, std::move(state), project);
        };
    }
}

Form<float> horizontal_fader(
    Kinesis::AABB2D bounds,
    float handle_w,
    glm::vec3 track_color,
    glm::vec3 handle_color,
    const std::function<glm::vec2()>& live_offset)
{
    GeometryFn<float> fn = [bounds, handle_w, track_color, handle_color, live_offset](
                               float v, std::vector<uint8_t>& out, Element& el) {
        const glm::vec2 shift = live_offset ? live_offset() : glm::vec2(0.F);
        const Kinesis::AABB2D live = bounds.translated(shift);

        float x = live.min.x + v * (live.width() - handle_w);
        float yt = live.min.y + live.height() * 0.35F;
        float yb = live.min.y + live.height() * 0.65F;

        Kinesis::AABB2D track { .min = glm::vec2(live.min.x, yt), .max = glm::vec2(live.max.x, yb) };
        Kinesis::AABB2D handle { .min = glm::vec2(x, live.min.y), .max = glm::vec2(x + handle_w, live.max.y) };

        const Kinesis::AABB2D fill { .min = track.min, .max = { x + handle_w * 0.5F, track.max.y } };

        auto verts = Kakshya::to_mesh_vertices(Kinesis::filled_rect(track, glm::vec4(track_color, 1.F)));
        join_strip(verts, Kakshya::to_mesh_vertices(Kinesis::filled_rect(fill, glm::vec4(glm::mix(track_color, handle_color, 0.5F), 1.F))));
        join_strip(verts, Kakshya::to_mesh_vertices(Kinesis::filled_rect(handle, glm::vec4(handle_color, 1.F))));

        write_verts(out, verts);

        el.bounds_hint = live;
        el.contains = {};
    };

    return { std::move(fn),
        Graphics::PrimitiveTopology::TRIANGLE_STRIP,
        static_cast<size_t>(16) * sizeof(Kakshya::MeshVertex),
        seek_with(Kinesis::axis_fraction(bounds, handle_w, true, live_offset)) };
}

Form<float> vertical_fader(
    Kinesis::AABB2D bounds,
    float handle_h,
    glm::vec3 track_color,
    glm::vec3 handle_color,
    const std::function<glm::vec2()>& live_offset)
{
    GeometryFn<float> fn = [bounds, handle_h, track_color, handle_color, live_offset](
                               float v, std::vector<uint8_t>& out, Element& el) {
        const glm::vec2 shift = live_offset ? live_offset() : glm::vec2(0.F);
        const Kinesis::AABB2D live = bounds.translated(shift);

        const float y = live.min.y + v * (live.height() - handle_h);
        const float xl = live.min.x + live.width() * 0.35F;
        const float xr = live.min.x + live.width() * 0.65F;

        const Kinesis::AABB2D track { .min = { xl, live.min.y }, .max = { xr, live.max.y } };
        const Kinesis::AABB2D handle { .min = { live.min.x, y }, .max = { live.max.x, y + handle_h } };

        const Kinesis::AABB2D fill { .min = track.min, .max = { track.max.x, y + handle_h * 0.5F } };

        auto verts = Kakshya::to_mesh_vertices(Kinesis::filled_rect(track, glm::vec4(track_color, 1.F)));
        join_strip(verts, Kakshya::to_mesh_vertices(Kinesis::filled_rect(fill, glm::vec4(glm::mix(track_color, handle_color, 0.5F), 1.F))));
        join_strip(verts, Kakshya::to_mesh_vertices(Kinesis::filled_rect(handle, glm::vec4(handle_color, 1.F))));

        write_verts(out, verts);

        el.bounds_hint = live;
        el.contains = {};
    };

    return { std::move(fn),
        Graphics::PrimitiveTopology::TRIANGLE_STRIP,
        static_cast<size_t>(16) * sizeof(Kakshya::MeshVertex),
        seek_with(Kinesis::axis_fraction(bounds, handle_h, false, live_offset)) };
}

Form<float> radial(
    Kinesis::AABB2D region,
    float angle_start,
    float angle_end,
    glm::vec3 color,
    const std::function<glm::vec2()>& live_offset,
    float line_width)
{
    const glm::vec2 center = region.center();
    const float radius = std::min(region.width(), region.height()) * 0.5F;

    GeometryFn<float> fn = [center, radius, angle_start, angle_end, color, live_offset, line_width](
                               float v, std::vector<uint8_t>& out, Element& el) {
        const glm::vec2 shift = live_offset ? live_offset() : glm::vec2(0.F);
        const glm::vec2 live_center = center + shift;

        const float angle = angle_start + v * (angle_end - angle_start);
        const glm::vec2 tip = live_center + radius * glm::vec2(std::cos(angle), std::sin(angle));

        using V = Kakshya::LineVertex;
        const std::vector<V> verts = {
            { .position = { live_center.x, live_center.y, 0 }, .color = glm::vec4(color, 1.F), .thickness = line_width },
            { .position = { tip.x, tip.y, 0 }, .color = glm::vec4(color, 1.F), .thickness = line_width },
        };

        write_verts(out, verts);

        el.bounds_hint = Kinesis::AABB2D::from_ndc(live_center, glm::vec2(radius));
        el.contains = Kinesis::circular_bounds(live_center, radius);
    };

    return { std::move(fn),
        Graphics::PrimitiveTopology::LINE_LIST,
        static_cast<size_t>(2) * sizeof(Kakshya::LineVertex),
        drag_with<float>(Kinesis::angle_fraction(center, angle_start, angle_end, live_offset)) };
}

Form<glm::vec2> point(
    glm::vec3 color,
    float size,
    float hit_radius)
{
    GeometryFn<glm::vec2> fn = [color, size, hit_radius](glm::vec2 pos, std::vector<uint8_t>& out, Element& el) {
        write_verts(out, Kakshya::PointVertex {
                             .position = { pos.x, pos.y, 0.0F },
                             .color = glm::vec4(color, 1.F),
                             .size = size,
                         });
        el.bounds_hint = Kinesis::AABB2D::from_ndc(pos, glm::vec2(hit_radius));
        el.contains = Kinesis::circular_bounds(pos, hit_radius);
    };

    return { std::move(fn),
        Graphics::PrimitiveTopology::POINT_LIST,
        sizeof(Kakshya::PointVertex),
        follow_move() };
}

Form<glm::vec2> position_picker(
    Kinesis::AABB2D bounds,
    glm::vec3 color,
    float size,
    const std::function<glm::vec2()>& live_offset)
{
    GeometryFn<glm::vec2> fn = [bounds, color, size, live_offset](
                                   glm::vec2 v, std::vector<uint8_t>& out, Element& el) {
        const glm::vec2 shift = live_offset ? live_offset() : glm::vec2(0.F);
        const Kinesis::AABB2D live = bounds.translated(shift);

        float x = live.min.x + v.x * live.width();
        float y = live.min.y + v.y * live.height();

        using V = Kakshya::PointVertex;
        std::vector<V> verts = {
            { .position = { x, y, 0 }, .color = glm::vec4(color, 1.F), .size = size },
        };

        write_verts(out, verts);

        el.bounds_hint = live;
        el.contains = Kinesis::polygon_bounds(std::span<const glm::vec2> {
            std::array<glm::vec2, 4> {
                live.min,
                glm::vec2(live.max.x, live.min.y),
                live.max,
                glm::vec2(live.min.x, live.max.y) } });
    };

    return { std::move(fn),
        Graphics::PrimitiveTopology::POINT_LIST,
        sizeof(Kakshya::PointVertex),
        drag_with<glm::vec2>(Kinesis::unit_square(bounds, live_offset)) };
}

Form<float> stroke_slider(
    std::span<const glm::vec2> path,
    FormaTarget handle_buf,
    float half_thickness,
    glm::vec3 track_color,
    glm::vec3 fill_color,
    glm::vec3 handle_color,
    float handle_size,
    const std::function<glm::vec2()>& live_offset,
    float line_width)
{
    std::vector<glm::vec2> pts(path.begin(), path.end());

    std::vector<float> seg_lengths;
    seg_lengths.reserve(pts.size() > 0 ? pts.size() - 1 : 0);
    float total_len = 0.0F;
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        float l = glm::length(pts[i + 1] - pts[i]);
        seg_lengths.push_back(l);
        total_len += l;
    }

    Kinesis::AABB2D aabb { .min = pts.empty() ? glm::vec2(0.F) : pts[0],
        .max = pts.empty() ? glm::vec2(0.F) : pts[0] };
    for (const auto& p : pts) {
        aabb.min = glm::min(aabb.min, p);
        aabb.max = glm::max(aabb.max, p);
    }
    aabb = aabb.expanded(half_thickness);

    auto project = Kinesis::path_fraction(path, live_offset);
    const size_t cap = pts.size() * 4 * sizeof(Kakshya::LineVertex);

    GeometryFn<float> fn = [pts = std::move(pts),
                               seg_lengths = std::move(seg_lengths),
                               total_len,
                               aabb,
                               handle_buf = std::move(handle_buf),
                               half_thickness,
                               track_color,
                               fill_color,
                               handle_color,
                               handle_size,
                               live_offset,
                               line_width](float v, std::vector<uint8_t>& out, Element& el) {
        if (pts.size() < 2) {
            out.clear();
            return;
        }

        const glm::vec2 shift = live_offset ? live_offset() : glm::vec2(0.F);

        const float target = std::clamp(v, 0.0F, 1.0F) * total_len;

        // Arc-length interpolation is translation-invariant. It is computed
        // in pts' own (unshifted) frame, and the shift is applied once to
        // the result.
        glm::vec2 handle_pos = pts.front();
        float accumulated = 0.0F;
        size_t split_seg = 0;
        float split_t = 0.0F;
        for (size_t i = 0; i < seg_lengths.size(); ++i) {
            if (accumulated + seg_lengths[i] >= target || i + 1 == seg_lengths.size()) {
                split_t = seg_lengths[i] > 0.0F
                    ? (target - accumulated) / seg_lengths[i]
                    : 0.0F;
                split_t = std::clamp(split_t, 0.0F, 1.0F);
                handle_pos = glm::mix(pts[i], pts[i + 1], split_t);
                split_seg = i;
                break;
            }
            accumulated += seg_lengths[i];
        }
        handle_pos += shift;

        std::vector<glm::vec2> live_pts;
        live_pts.reserve(pts.size());
        for (const auto& p : pts)
            live_pts.push_back(p + shift);

        auto verts = Kinesis::polyline(live_pts, glm::vec4(track_color, 1.F), line_width);

        auto fill = Kinesis::polyline(
            std::span<const glm::vec2>(live_pts).subspan(0, split_seg + 1),
            glm::vec4(fill_color, 1.F), line_width);
        verts.insert(verts.end(), fill.begin(), fill.end());

        if (split_t > 0.0F) {
            verts.push_back({ .position = { live_pts[split_seg].x, live_pts[split_seg].y, 0.0F }, .color = glm::vec4(fill_color, 1.F), .thickness = line_width });
            verts.push_back({ .position = { handle_pos.x, handle_pos.y, 0.0F }, .color = glm::vec4(fill_color, 1.F), .thickness = line_width });
        }

        write_verts(out, verts);

        el.bounds_hint = aabb.translated(shift);
        el.contains = Kinesis::stroke_bounds(live_pts, half_thickness);

        if (handle_buf) {
            Kakshya::PointVertex hv {
                .position = { handle_pos.x, handle_pos.y, 0.0F },
                .color = glm::vec4(handle_color, 1.F),
                .size = handle_size,
            };
            std::vector<uint8_t> hbytes(sizeof(hv));
            std::memcpy(hbytes.data(), &hv, sizeof(hv));
            handle_buf.submit(hbytes);
        }
    };

    return { std::move(fn),
        Graphics::PrimitiveTopology::LINE_LIST,
        cap,
        drag_with<float>(std::move(project)) };
}

Form<bool> momentary(
    Kinesis::AABB2D region,
    glm::vec3 color_off,
    glm::vec3 color_on,
    const std::function<glm::vec2()>& live_offset)
{
    Form<bool> form = toggle(region, color_off, color_on, live_offset);
    form.wire = [](Context& ctx, uint32_t id, std::shared_ptr<MappedState<bool>> state) {
        const auto write = [state](bool held) {
            if (state->value != held)
                state->write(held);
        };
        ctx.on_press(id, IO::MouseButtons::Left, [write](uint32_t, glm::vec2) { write(true); });
        ctx.on_release(id, IO::MouseButtons::Left, [write](uint32_t, glm::vec2) { write(false); });
        ctx.on_leave(id, [write](uint32_t) { write(false); });
    };
    return form;
}

Form<glm::vec2> range_fader(
    Kinesis::AABB2D region,
    float handle_width,
    glm::vec3 track_color,
    glm::vec3 fill_color,
    glm::vec3 handle_color,
    const std::function<glm::vec2()>& live_offset)
{
    GeometryFn<glm::vec2> fn = [region, handle_width, track_color, fill_color, handle_color, live_offset](
                                   glm::vec2 value, std::vector<uint8_t>& out, Element& el) {
        const glm::vec2 shift = live_offset ? live_offset() : glm::vec2(0.F);
        const Kinesis::AABB2D live = region.translated(shift);
        const auto at = [&live](float unit) {
            return live.min.x + std::clamp(unit, 0.F, 1.F) * live.width();
        };

        std::vector<Kakshya::MeshVertex> vertices;
        const auto quad = [&vertices](float left, float right, float bottom, float top, glm::vec3 color) {
            const auto corner = [color](float x, float y) {
                return Kakshya::MeshVertex { .position = { x, y, 0.F }, .color = glm::vec4(color, 1.F) };
            };
            vertices.insert(vertices.end(),
                { corner(left, bottom), corner(right, bottom), corner(right, top),
                    corner(left, bottom), corner(right, top), corner(left, top) });
        };

        const float low = at(value.x);
        const float high = at(value.y);
        quad(live.min.x, live.max.x, live.min.y, live.max.y, track_color);
        quad(low, high, live.min.y, live.max.y, fill_color);
        for (const float handle : { low, high })
            quad(handle - handle_width * 0.5F, handle + handle_width * 0.5F, live.min.y, live.max.y, handle_color);

        write_verts(out, vertices);
        el.bounds_hint = live.expanded(handle_width * 0.5F);
        el.contains = {};
    };

    Form<glm::vec2>::Wire wire = [region, live_offset](
                                     Context& ctx, uint32_t id, std::shared_ptr<MappedState<glm::vec2>> state) {
        const auto unit_of = [region, live_offset](glm::vec2 ndc) {
            const float shift = live_offset ? live_offset().x : 0.F;
            return region.width() > 0.F
                ? std::clamp((ndc.x - region.min.x - shift) / region.width(), 0.F, 1.F)
                : 0.F;
        };
        const auto upper = std::make_shared<bool>(false);
        const auto move = [state, upper, unit_of](glm::vec2 ndc) {
            glm::vec2 value = state->value;
            const float unit = unit_of(ndc);
            if (*upper)
                value.y = std::max(unit, value.x);
            else
                value.x = std::min(unit, value.y);
            state->write(value);
        };

        ctx.on_press(id, IO::MouseButtons::Left, [state, upper, unit_of, move](uint32_t, glm::vec2 ndc) {
            const float unit = unit_of(ndc);
            const float to_low = std::abs(unit - state->value.x);
            const float to_high = std::abs(unit - state->value.y);
            *upper = to_high < to_low || (to_high == to_low && unit > state->value.y);
            move(ndc);
        });
        ctx.on_drag(id, IO::MouseButtons::Left, [move](uint32_t, glm::vec2 ndc) { move(ndc); });
    };

    return { std::move(fn),
        Graphics::PrimitiveTopology::TRIANGLE_LIST,
        static_cast<size_t>(24) * sizeof(Kakshya::MeshVertex),
        std::move(wire) };
}

Form<bool> toggle(
    Kinesis::AABB2D region,
    glm::vec3 color_off,
    glm::vec3 color_on,
    const std::function<glm::vec2()>& live_offset)
{
    GeometryFn<bool> fn = [region, color_off, color_on, live_offset](
                              bool v, std::vector<uint8_t>& out, Element& el) {
        const glm::vec2 shift = live_offset ? live_offset() : glm::vec2(0.F);
        const Kinesis::AABB2D live = region.translated(shift);

        write_verts(out, Kakshya::to_mesh_vertices(Kinesis::filled_rect(live, glm::vec4(v ? color_on : color_off, 1.F))));
        el.bounds_hint = live;
        el.contains = {};
    };

    return { std::move(fn),
        Graphics::PrimitiveTopology::TRIANGLE_STRIP,
        static_cast<size_t>(4) * sizeof(Kakshya::MeshVertex),
        press_flip() };
}

Form<bool> tick_box(
    Kinesis::AABB2D region,
    glm::vec3 box_color,
    glm::vec3 edge_color,
    glm::vec3 tick_color,
    const std::function<glm::vec2()>& live_offset)
{
    GeometryFn<bool> fn = [region, box_color, edge_color, tick_color, live_offset](
                              bool v, std::vector<uint8_t>& out, Element& el) {
        const glm::vec2 shift = live_offset ? live_offset() : glm::vec2(0.F);
        const Kinesis::AABB2D live = region.translated(shift);
        const glm::vec2 size = live.max - live.min;
        const glm::vec2 rim = size * 0.08F;

        auto verts = Kakshya::to_mesh_vertices(Kinesis::filled_rect(live, glm::vec4(edge_color, 1.F)));
        join_strip(verts, Kakshya::to_mesh_vertices(Kinesis::filled_rect(
                              { .min = live.min + rim, .max = live.max - rim }, glm::vec4(box_color, 1.F))));

        if (v) {
            const auto stroke = [&](glm::vec2 from, glm::vec2 to) {
                const glm::vec2 along = glm::normalize(to - from);
                const glm::vec2 across = glm::vec2(-along.y, along.x) * 0.07F;
                auto quad = Kakshya::to_mesh_vertices(Kinesis::filled_rect(live, glm::vec4(tick_color, 1.F)));
                const std::array<glm::vec2, 4> corners { from - across, from + across, to - across, to + across };
                for (size_t i = 0; i < corners.size(); ++i) {
                    quad[i].position = glm::vec3(live.min + corners[i] * size, 0.F);
                }
                join_strip(verts, quad);
            };
            stroke({ 0.20F, 0.52F }, { 0.43F, 0.29F });
            stroke({ 0.39F, 0.29F }, { 0.81F, 0.75F });
        }

        write_verts(out, verts);
        el.bounds_hint = live;
        el.contains = {};
    };

    return { std::move(fn),
        Graphics::PrimitiveTopology::TRIANGLE_STRIP,
        static_cast<size_t>(22) * sizeof(Kakshya::MeshVertex),
        press_flip() };
}

Form<float> level_meter(
    Kinesis::AABB2D bounds,
    bool horizontal,
    glm::vec3 fill_color,
    glm::vec3 track_color,
    const std::function<glm::vec2()>& live_offset)
{
    GeometryFn<float> fn = [bounds, horizontal, fill_color, track_color, live_offset](
                               float v, std::vector<uint8_t>& out, Element& el) {
        const glm::vec2 shift = live_offset ? live_offset() : glm::vec2(0.F);
        const Kinesis::AABB2D live = bounds.translated(shift);

        const float t = std::clamp(v, 0.F, 1.F);

        Kinesis::AABB2D fill {}, remainder {};
        if (horizontal) {
            const float split = live.min.x + t * live.width();
            fill = { .min = live.min, .max = { split, live.max.y } };
            remainder = { .min = { split, live.min.y }, .max = live.max };
        } else {
            const float split = live.min.y + t * live.height();
            fill = { .min = live.min, .max = { live.max.x, split } };
            remainder = { .min = { live.min.x, split }, .max = live.max };
        }

        auto verts = Kakshya::to_mesh_vertices(Kinesis::filled_rect(fill, glm::vec4(fill_color, 1.F)));
        auto rest = Kakshya::to_mesh_vertices(Kinesis::filled_rect(remainder, glm::vec4(track_color, 1.F)));
        verts.insert(verts.end(), rest.begin(), rest.end());

        write_verts(out, verts);

        el.bounds_hint = live;
        el.contains = {};
    };

    return { std::move(fn),
        Graphics::PrimitiveTopology::TRIANGLE_STRIP,
        static_cast<size_t>(8) * sizeof(Kakshya::MeshVertex) };
}

Form<glm::vec2> crosshair(
    float arm_len,
    glm::vec3 color,
    float thickness,
    float hit_radius)
{
    GeometryFn<glm::vec2> fn = [arm_len, color, thickness, hit_radius](
                                   glm::vec2 pos, std::vector<uint8_t>& out, Element& el) {
        using V = Kakshya::LineVertex;
        const std::array<V, 4> verts { {
            { .position = { pos.x - arm_len, pos.y, 0.F }, .color = glm::vec4(color, 1.F), .thickness = thickness },
            { .position = { pos.x + arm_len, pos.y, 0.F }, .color = glm::vec4(color, 1.F), .thickness = thickness },
            { .position = { pos.x, pos.y - arm_len, 0.F }, .color = glm::vec4(color, 1.F), .thickness = thickness },
            { .position = { pos.x, pos.y + arm_len, 0.F }, .color = glm::vec4(color, 1.F), .thickness = thickness },
        } };
        write_verts(out, verts);
        el.bounds_hint = Kinesis::AABB2D::from_ndc(pos, glm::vec2(arm_len));
        el.contains = Kinesis::circular_bounds(pos, hit_radius);
    };

    return { std::move(fn),
        Graphics::PrimitiveTopology::LINE_LIST,
        static_cast<size_t>(4) * sizeof(Kakshya::LineVertex),
        follow_move() };
}

Form<std::vector<float>> drawable_canvas(
    Kinesis::AABB2D bounds,
    glm::vec3 color,
    float thickness,
    const std::function<glm::vec2()>& live_offset,
    size_t samples)
{
    GeometryFn<std::vector<float>> fn = [bounds, color, thickness, live_offset](
                                            const std::vector<float>& v, std::vector<uint8_t>& out, Element& el) {
        const glm::vec2 shift = live_offset ? live_offset() : glm::vec2(0.F);
        const Kinesis::AABB2D live = bounds.translated(shift);

        if (v.size() < 2) {
            out.clear();
            el.bounds_hint = live;
            el.contains = Kinesis::polygon_bounds(std::span<const glm::vec2> {
                std::array<glm::vec2, 4> {
                    live.min,
                    glm::vec2(live.max.x, live.min.y),
                    live.max,
                    glm::vec2(live.min.x, live.max.y) } });
            return;
        }

        const auto n = v.size();
        const float x_step = live.width() / static_cast<float>(n - 1);

        std::vector<Kakshya::LineVertex> verts;
        verts.reserve((n - 1) * 2);

        for (size_t i = 0; i + 1 < n; ++i) {
            const float xa = live.min.x + static_cast<float>(i) * x_step;
            const float xb = live.min.x + static_cast<float>(i + 1) * x_step;
            const float ya = live.min.y + std::clamp(v[i], 0.F, 1.F) * live.height();
            const float yb = live.min.y + std::clamp(v[i + 1], 0.F, 1.F) * live.height();

            verts.push_back({ .position = { xa, ya, 0.F }, .color = glm::vec4(color, 1.F), .thickness = thickness });
            verts.push_back({ .position = { xb, yb, 0.F }, .color = glm::vec4(color, 1.F), .thickness = thickness });
        }

        write_verts(out, verts);

        el.bounds_hint = live;
        el.contains = Kinesis::polygon_bounds(std::span<const glm::vec2> {
            std::array<glm::vec2, 4> {
                live.min,
                glm::vec2(live.max.x, live.min.y),
                live.max,
                glm::vec2(live.min.x, live.max.y) } });
    };

    Form<std::vector<float>> form { std::move(fn) };
    form.topology = Graphics::PrimitiveTopology::LINE_LIST;
    if (samples > 1)
        form.capacity = (samples - 1) * 2 * sizeof(Kakshya::LineVertex);
    form.wire = paint_over(bounds);
    return form;
}

Form<std::vector<glm::vec2>> handle_path(
    Kinesis::AABB2D bounds,
    size_t handles,
    glm::vec3 path_color,
    glm::vec3 handle_color,
    float thickness,
    float handle_size,
    float grab_radius,
    const std::function<glm::vec2()>& live_offset)
{
    using Points = std::vector<glm::vec2>;

    GeometryFn<Points> fn = [bounds, path_color, handle_color, thickness, handle_size, live_offset](
                                const Points& v, std::vector<uint8_t>& out, Element& el) {
        const glm::vec2 shift = live_offset ? live_offset() : glm::vec2(0.F);
        const Kinesis::AABB2D live = bounds.translated(shift);

        std::vector<glm::vec2> ndc;
        ndc.reserve(v.size());
        for (const glm::vec2 p : v)
            ndc.push_back(live.point_at(p));

        auto verts = Kinesis::polyline(ndc, glm::vec4(path_color, 1.F), thickness);
        for (const glm::vec2 c : ndc) {
            const auto box = Kinesis::rect_outline(
                Kinesis::AABB2D::from_ndc(c, glm::vec2(handle_size * 0.5F)),
                glm::vec4(handle_color, 1.F), thickness);
            verts.insert(verts.end(), box.begin(), box.end());
        }

        write_verts(out, verts);

        el.bounds_hint = live;
        el.contains = {};
    };

    Form<Points> form { std::move(fn) };
    form.topology = Graphics::PrimitiveTopology::LINE_LIST;
    form.capacity = (handles > 0 ? (handles - 1) * 2 + handles * 8 : 0) * sizeof(Kakshya::LineVertex);
    form.wire = grab_nearest(bounds, grab_radius, {}, live_offset);
    return form;
}

Form<std::vector<glm::vec2>>::Wire grab_nearest(
    Kinesis::AABB2D bounds,
    float radius,
    std::function<void(std::optional<size_t>)> picked,
    const std::function<glm::vec2()>& live_offset,
    IO::MouseButtons btn)
{
    using Points = std::vector<glm::vec2>;

    return [bounds, radius, picked = std::move(picked), live_offset, btn](
               Context& ctx, uint32_t id, const std::shared_ptr<MappedState<Points>>& state) {
        const auto held = std::make_shared<std::optional<size_t>>();
        const auto project = Kinesis::unit_square(bounds, live_offset);

        ctx.on_press(id, btn,
            [state, held, bounds, radius, picked, live_offset](uint32_t, glm::vec2 ndc) {
                const glm::vec2 shift = live_offset ? live_offset() : glm::vec2(0.F);
                const Kinesis::AABB2D live = bounds.translated(shift);
                std::vector<glm::vec2> placed;
                placed.reserve(state->value.size());
                for (const glm::vec2 p : state->value)
                    placed.push_back(live.point_at(p));
                *held = Kinesis::nearest_point(placed, ndc, radius);
                if (picked)
                    picked(*held);
            });

        ctx.on_drag(id, btn,
            [state, held, project](uint32_t, glm::vec2 ndc) {
                if (!*held || **held >= state->value.size())
                    return;
                Points moved = state->value;
                moved[**held] = project(ndc);
                state->write(std::move(moved));
            });

        ctx.on_release(id, btn, [held](uint32_t, glm::vec2) {
            held->reset();
        });
    };
}

void wire_canvas_drag(
    Context& ctx,
    uint32_t id,
    const std::shared_ptr<MappedState<std::vector<float>>>& state,
    Kinesis::AABB2D bounds)
{
    struct DragState {
        std::optional<size_t> prev_index;
    };
    auto ds = std::make_shared<DragState>();

    ctx.on_drag(id, IO::MouseButtons::Left,
        [state, bounds, ds](uint32_t, glm::vec2 ndc) {
            auto& v = state->value;
            if (v.empty())
                return;

            const float t = (ndc.x - bounds.min.x) / bounds.width();
            const float a = (ndc.y - bounds.min.y) / bounds.height();

            Kinesis::stroke_samples(v, ds->prev_index, t, a);
            ++state->version;
        });

    ctx.on_release(id, IO::MouseButtons::Left, [ds](uint32_t, glm::vec2) {
        ds->prev_index = std::nullopt;
    });
}

Form<glm::vec2> scroll_indicator(
    Kinesis::AABB2D track,
    glm::vec3 color)
{
    GeometryFn<glm::vec2> fn = [track, color](
                                   glm::vec2 extent, std::vector<uint8_t>& out, Element& el) {
        const float len = std::clamp(extent.y, 0.F, 1.F) * track.height();
        const float top = track.max.y - std::clamp(extent.x, 0.F, 1.F) * (track.height() - len);
        const Kinesis::AABB2D bar { .min = { track.min.x, top - len }, .max = { track.max.x, top } };

        write_verts(out, Kakshya::to_mesh_vertices(Kinesis::filled_rect(bar, glm::vec4(color, 1.F))));

        el.bounds_hint = track;
        el.contains = {};
    };

    return { std::move(fn),
        Graphics::PrimitiveTopology::TRIANGLE_STRIP,
        static_cast<size_t>(4) * sizeof(Kakshya::MeshVertex) };
}

GeometryFn<std::vector<float>> tinted_lines(float thickness)
{
    return [thickness](const std::vector<float>& state, std::vector<uint8_t>& out, Element&) {
        std::vector<Kakshya::LineVertex> verts;
        verts.reserve(state.size() / 7 * 2);
        for (size_t i = 0; i + 6 < state.size(); i += 7) {
            const glm::vec4 color { state[i + 4], state[i + 5], state[i + 6], 1.0F };
            verts.push_back({ .position = { state[i], state[i + 1], 0.0F }, .color = color, .thickness = thickness });
            verts.push_back({ .position = { state[i + 2], state[i + 3], 0.0F }, .color = color, .thickness = thickness });
        }
        if (verts.empty()) {
            verts.assign(2, { .position = { -2.0F, -2.0F, 0.0F }, .color = glm::vec4(0.0F), .thickness = 0.0F });
        }
        write_verts(out, verts);
    };
}

GeometryFn<std::vector<float>> tinted_boxes(glm::vec2 pixel, float radius)
{
    return [pixel, radius](const std::vector<float>& state, std::vector<uint8_t>& out, Element&) {
        std::vector<Kakshya::Vertex> verts;
        for (size_t i = 0; i + 6 < state.size(); i += 7) {
            const Kinesis::AABB2D box { .min = { state[i], state[i + 2] }, .max = { state[i + 1], state[i + 3] } };
            filled({ state[i + 4], state[i + 5], state[i + 6], 1.0F })(
                Kinesis::rounded_rect_ring(box, radius * pixel, 6), pixel, verts);
        }
        if (verts.empty()) {
            verts.assign(3, Kakshya::Vertex { .position = { -2.0F, -2.0F, 0.0F }, .color = glm::vec4(0.0F) });
        }
        write_verts(out, Kakshya::to_mesh_vertices(verts, { 0.0F, 0.0F }));
    };
}

GeometryFn<std::vector<float>> pictured_boxes()
{
    /// The tangent.w forma_plot.frag reads as a picture (PICTURE_CODE there); tangent.x is its index.
    constexpr float k_picture_code = -3.0F;

    return [](const std::vector<float>& state, std::vector<uint8_t>& out, Element&) {
        using V = Kakshya::MeshVertex;
        std::vector<V> verts;
        for (size_t i = 0; i + 11 < state.size(); i += 12) {
            const glm::vec4 tint { state[i + 9], state[i + 10], state[i + 11], 1.0F };
            const glm::vec4 tangent { state[i + 8], 0.0F, 0.0F, k_picture_code };
            const auto corner = [&](float x, float y, float u, float v) {
                return V { .position = { x, y, 0.0F }, .color = tint, .uv = { u, v }, .tangent = tangent };
            };
            const float left = state[i];
            const float right = state[i + 1];
            const float bottom = state[i + 2];
            const float top = state[i + 3];
            const float u0 = state[i + 4];
            const float u1 = state[i + 5];
            const float v_top = state[i + 6];
            const float v_bottom = state[i + 7];
            verts.insert(verts.end(), {
                                          corner(left, bottom, u0, v_bottom),
                                          corner(right, bottom, u1, v_bottom),
                                          corner(left, top, u0, v_top),
                                          corner(right, bottom, u1, v_bottom),
                                          corner(right, top, u1, v_top),
                                          corner(left, top, u0, v_top),
                                      });
        }
        if (verts.empty()) {
            verts.assign(3, V { .position = { -2.0F, -2.0F, 0.0F }, .color = glm::vec4(0.0F) });
        }
        write_verts(out, verts);
    };
}

} // namespace MayaFlux::Portal::Forma::Geometry
