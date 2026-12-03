#pragma once

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"

/**
 * @file ViewAxis.hpp
 * @brief Which part of some one dimensional content a stretch of a surface shows.
 *
 * Pure arithmetic. Content may be records, values, texels, seconds or anything
 * else along a line. Two axes make a two dimensional view, one makes a timeline.
 */

namespace MayaFlux::Kinesis {

/**
 * @struct ViewAxis
 * @brief Maps between a stretch of a surface and the visible part of some content, with zoom and pan.
 *
 * surface.min shows visible.min and surface.max shows visible.max, so an axis
 * that runs downwards or leftwards is written with min above max in surface.
 * full and visible are ordered. A stretch chosen on the surface is returned in
 * content, so it stays on the same content however the axis is zoomed or
 * panned afterwards.
 *
 * @code
 * auto across = Kinesis::ViewAxis::over({ bounds.min.x, bounds.max.x }, { 0.0, double(records) });
 * across.zoom(pointer.x, 2.0, 8.0);
 * const auto chosen = across.between(pressed.x, released.x);
 * const auto drawn = across.area(chosen);
 * @endcode
 */
struct ViewAxis {
    /** Where the axis lies on the surface. */
    AABB1D surface {};
    /** The whole content. */
    AABB1D full {};
    /** The part shown, inside full. */
    AABB1D visible {};

    /** @brief An axis showing all of @p content across @p stretch. */
    [[nodiscard]] static ViewAxis over(const AABB1D& stretch, const AABB1D& content) noexcept
    {
        return { .surface = stretch, .full = content, .visible = content };
    }

    /** @brief The content at a surface position. A position outside the axis reads as the nearest visible content. */
    [[nodiscard]] double to_content(double position) const noexcept
    {
        return std::clamp(along(position), visible.min, visible.max);
    }

    /** @brief Where content is on the surface, which is off the axis when it is not visible. */
    [[nodiscard]] double to_surface(double content) const noexcept
    {
        const double shown = visible.width();
        return shown != 0.0 ? surface.min + (content - visible.min) / shown * surface.width() : surface.min;
    }

    /** @brief The content between two surface positions, whichever way round they are given. */
    [[nodiscard]] AABB1D between(double from, double to) const noexcept
    {
        return ordered(to_content(from), to_content(to));
    }

    /**
     * @brief The surface stretch of the visible part of some content, ordered.
     * @return Nothing when none of it is visible.
     */
    [[nodiscard]] std::optional<AABB1D> area(const AABB1D& content) const noexcept
    {
        const auto wanted = ordered(content.min, content.max);
        const auto seen = visible.intersection(wanted);
        if (!seen || (seen->width() == 0.0 && wanted.width() > 0.0)) {
            return std::nullopt;
        }
        return ordered(to_surface(seen->min), to_surface(seen->max));
    }

    /** @brief Show some content, moved and shrunk as needed to lie inside full. */
    void show(const AABB1D& content) noexcept
    {
        const auto wanted = ordered(content.min, content.max);
        fit(wanted.min, wanted.width());
    }

    /** @brief Show all of the content. */
    void reset() noexcept { visible = full; }

    /**
     * @brief Magnify about a surface position, which keeps the content under it where it is.
     * @param about    Surface position.
     * @param factor   Magnification; above 1 zooms in. Anything but a positive finite number changes nothing.
     * @param smallest Smallest extent of content the axis may show.
     */
    void zoom(double about, double factor, double smallest) noexcept
    {
        const double shown = visible.width();
        if (!std::isfinite(factor) || factor <= 0.0 || shown <= 0.0) {
            return;
        }
        const double anchor = to_content(about);
        const double next = std::clamp(shown / factor, std::min<double>(smallest, full.width()), full.width());
        fit(anchor - (anchor - visible.min) / shown * next, next);
    }

    /** @brief Drag the content so that what was at @p from comes to @p to, stopping at the ends of full. */
    void pan(double from, double to) noexcept
    {
        fit(visible.min + along(from) - along(to), visible.width());
    }

private:
    [[nodiscard]] static AABB1D ordered(double a, double b) noexcept
    {
        return { .min = std::min<double>(a, b), .max = std::max<double>(a, b) };
    }

    [[nodiscard]] double along(double position) const noexcept
    {
        const double span = surface.width();
        return span != 0.0 ? visible.min + (position - surface.min) / span * visible.width() : visible.min;
    }

    void fit(double start, double extent) noexcept
    {
        const double size = std::min<double>(extent, full.width());
        const double first = std::clamp(start, full.min, std::max<double>(full.min, full.max - size));
        visible = { .min = first, .max = first + size };
    }
};

/**
 * @brief The surface rectangle of a stretch across and a stretch up.
 */
[[nodiscard]] inline AABB2D area_of(const AABB1D& across, const AABB1D& up) noexcept
{
    return {
        .min = { static_cast<float>(across.min), static_cast<float>(up.min) },
        .max = { static_cast<float>(across.max), static_cast<float>(up.max) },
    };
}

} // namespace MayaFlux::Kinesis
