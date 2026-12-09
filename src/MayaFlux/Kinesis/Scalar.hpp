#pragma once

namespace MayaFlux::Kinesis {

// =============================================================================
// Range mapping
// =============================================================================

/**
 * @brief Map @p x from [in_lo, in_hi] to [out_lo, out_hi], unclamped.
 *
 * Values outside [in_lo, in_hi] extrapolate linearly. Use map_clamped()
 * when the output must stay within [out_lo, out_hi].
 *
 * Degenerate input range (in_lo == in_hi) returns out_lo.
 */
template <typename T>
[[nodiscard]] constexpr T map(T x, T in_lo, T in_hi, T out_lo, T out_hi) noexcept
{
    const T in_range = in_hi - in_lo;
    if (in_range == T { 0 })
        return out_lo;
    return out_lo + (x - in_lo) / in_range * (out_hi - out_lo);
}

/**
 * @brief Map @p x from [in_lo, in_hi] to [out_lo, out_hi], clamped to
 *        [out_lo, out_hi].
 */
template <typename T>
[[nodiscard]] constexpr T map_clamped(T x, T in_lo, T in_hi, T out_lo, T out_hi) noexcept
{
    const T v = map(x, in_lo, in_hi, out_lo, out_hi);
    return std::clamp(v, std::min(out_lo, out_hi), std::max(out_lo, out_hi));
}

/**
 * @brief Normalize @p x in [lo, hi] to [0, 1], unclamped.
 *
 * Distinct from Kinesis::Discrete::normalize, which operates in-place on
 * a span and computes its own min/max. This is the scalar equivalent.
 *
 * Degenerate range (lo == hi) returns 0.
 */
template <typename T>
[[nodiscard]] constexpr T normalize(T x, T lo, T hi) noexcept
{
    const T range = hi - lo;
    if (range == T { 0 })
        return T { 0 };
    return (x - lo) / range;
}

/**
 * @brief Denormalize @p t from [0, 1] to [lo, hi].
 *
 * Equivalent to glm::mix(lo, hi, t) but named for legibility at call sites
 * where the intent is range reconstruction rather than interpolation.
 */
template <typename T>
[[nodiscard]] constexpr T denormalize(T t, T lo, T hi) noexcept
{
    return lo + t * (hi - lo);
}

/**
 * @brief Soft knee limit: identity below @p threshold, then eases toward @p ceiling.
 *
 * Magnitudes above the threshold follow threshold + headroom * tanh(excess / headroom),
 * where headroom is ceiling - threshold. The curve is continuous and monotonic,
 * and never exceeds the ceiling. It approaches the ceiling asymptotically, so in
 * double precision it reaches it exactly for large inputs. Sign is preserved.
 */
[[nodiscard]] inline double soft_limit(double x, double threshold = 0.95, double ceiling = 1.0) noexcept
{
    const double abs_x = std::abs(x);
    if (abs_x <= threshold)
        return x;

    const double headroom = ceiling - threshold;
    const double limited = threshold + headroom * std::tanh((abs_x - threshold) / headroom);
    return std::copysign(limited, x);
}

// =============================================================================
// Tables
// =============================================================================

/**
 * @brief Read an evenly spaced table at a position in [0, 1], interpolating linearly.
 * @param table Samples spread evenly from position 0 (first) to 1 (last)
 * @param t Position, clamped to [0, 1]
 * @return Interpolated value; zero for an empty table, the entry for a single one
 *
 * The lookup under TimeMaps::piecewise_linear and the table kernels in
 * Discrete/Kernels.
 */
[[nodiscard]] inline double sample_table(std::span<const double> table, double t) noexcept
{
    const size_t n = table.size();
    if (n == 0)
        return 0.0;
    if (n == 1)
        return table.front();

    const double x = std::clamp(t, 0.0, 1.0) * static_cast<double>(n - 1);
    const auto i = std::min(static_cast<size_t>(x), n - 2);
    const double f = x - static_cast<double>(i);
    return table[i] + (table[i + 1] - table[i]) * f;
}

/**
 * @brief Weights that place a position on a cycle of equally spaced points, their squares summing to one.
 *
 * Point k sits at position k / n, and the cycle closes, so a position and the
 * same position plus any whole number are one place. A position between two
 * points is shared between them by a quarter cosine and sine; one on a point
 * weighs it alone. Every other weight is zero.
 *
 * @param position Place on the cycle, one turn per unit. One that is not finite places nothing: every weight is zero.
 * @param weights  One per point, overwritten. A single point takes the whole weight; none is left as it is.
 */
inline void cyclic_weights(double position, std::span<double> weights) noexcept
{
    const size_t n = weights.size();
    if (n == 0)
        return;
    std::ranges::fill(weights, 0.0);
    if (!std::isfinite(position))
        return;
    if (n == 1) {
        weights[0] = 1.0;
        return;
    }

    const double place = (position - std::floor(position)) * static_cast<double>(n);
    const double between = place - std::floor(place);
    const auto nearest = static_cast<size_t>(place) % n;
    weights[nearest] += std::cos(0.5 * std::numbers::pi * between);
    weights[(nearest + 1) % n] += std::sin(0.5 * std::numbers::pi * between);
}

/**
 * @brief The place on a cycle that cyclic_weights gives these weights: its inverse.
 *
 * The two neighbouring points that weigh most give the place between them by the
 * angle their weights make, so every place from 0 up to but not including 1 is
 * given back as cyclic_weights took it, to within rounding. Two points cannot say
 * which side of the pair a place lies on, so a place and 1 minus it weigh alike
 * and the lesser is given.
 *
 * @param weights One per point, as cyclic_weights fills them.
 * @return A place from 0 up to but not including 1, one turn per unit; 0 for
 *         fewer than two points or for weights none of which is above 0.
 */
[[nodiscard]] inline double cyclic_place(std::span<const double> weights) noexcept
{
    const size_t n = weights.size();
    if (n < 2) {
        return 0.0;
    }
    size_t nearest = 0;
    for (size_t k = 1; k < n; ++k) {
        if (weights[k] > weights[nearest]) {
            nearest = k;
        }
    }
    if (!(weights[nearest] > 0.0)) {
        return 0.0;
    }
    const size_t next = (nearest + 1) % n;
    const size_t before = (nearest + n - 1) % n;
    const bool forward = weights[next] >= weights[before];
    const size_t first = forward ? nearest : before;
    const size_t second = forward ? next : nearest;
    const double between = (2.0 / std::numbers::pi) * std::atan2(weights[second], weights[first]);
    const double place = (static_cast<double>(first) + between) / static_cast<double>(n);
    return place - std::floor(place);
}

// =============================================================================
// Smoothing
// =============================================================================

/**
 * @brief GLSL smoothstep: Hermite interpolation in [lo, hi].
 *
 * Returns 0 when x <= lo, 1 when x >= hi, and a smooth cubic curve
 * in between. Equivalent to GLSL smoothstep(lo, hi, x).
 *
 * GLM provides this as glm::smoothstep but requires glm/gtx/compatibility.hpp
 * and a vector type. This overload accepts any scalar T.
 */
template <typename T>
[[nodiscard]] constexpr T smoothstep(T lo, T hi, T x) noexcept
{
    const T t = std::clamp((x - lo) / (hi - lo), T { 0 }, T { 1 });
    return t * t * (T { 3 } - T { 2 } * t);
}

/**
 * @brief Ken Perlin's quintic smootherstep: C2-continuous in [lo, hi].
 *
 * Derivative is zero at both endpoints (unlike smoothstep which has zero
 * first derivative only). Use when second-derivative continuity matters:
 * camera motion, envelope transitions, SDF blending weights.
 */
template <typename T>
[[nodiscard]] constexpr T smootherstep(T lo, T hi, T x) noexcept
{
    const T t = std::clamp((x - lo) / (hi - lo), T { 0 }, T { 1 });
    return t * t * t * (t * (t * T { 6 } - T { 15 }) + T { 10 });
}

/**
 * @brief Exponential smoothing: move @p current toward @p target at rate
 *        @p smoothing over time step @p dt.
 *
 * @p smoothing is a time constant in seconds: the distance to target falls
 * by a factor of e (to about 37 percent) every @p smoothing seconds, and
 * halves every 0.69 * @p smoothing seconds. At smoothing = 0.1 the value
 * tracks quickly; at smoothing = 2.0 it lags heavily.
 *
 * Framerate-independent. Equivalent to the "lerp every frame" pattern
 * done correctly:
 *   current = lerp(current, target, 1 - exp(-dt / smoothing))
 *
 * Degenerate case (smoothing <= 0) snaps to target immediately.
 */
template <typename T>
[[nodiscard]] inline T damp(T current, T target, T smoothing, T dt) noexcept
{
    if (smoothing <= T { 0 })
        return target;
    return current + (target - current) * (T { 1 } - std::exp(-dt / smoothing));
}

/**
 * @brief damp with separate time constants for rising and falling.
 *
 * Moves @p current toward @p target using @p rise when the target is above
 * it and @p fall when below, both on the same scale as the single value of
 * damp. A level that swells slowly and fades quickly, or the reverse, is one
 * pair of numbers.
 */
template <typename T>
[[nodiscard]] inline T damp_asymmetric(T current, T target, T rise, T fall, T dt) noexcept
{
    return damp(current, target, target > current ? rise : fall, dt);
}

/**
 * @brief damp_asymmetric over arrays, in place.
 * @param current Levels, updated
 * @param target Where each level is heading
 * @param rise Rise time constant per level
 * @param fall Fall time constant per level
 * @param dt Time step
 *
 * Runs over the shortest of the four spans. Each level has its own pair of
 * numbers, so levels given different values move independently.
 */
inline void damp_asymmetric(
    std::span<double> current,
    std::span<const double> target,
    std::span<const double> rise,
    std::span<const double> fall,
    double dt) noexcept
{
    const size_t count = std::min({ current.size(), target.size(), rise.size(), fall.size() });
    for (size_t i = 0; i < count; ++i)
        current[i] = damp_asymmetric(current[i], target[i], rise[i], fall[i], dt);
}

// =============================================================================
// Bounding
// =============================================================================

/**
 * @brief Smooth bound to (-limit, limit): limit * tanh(x / limit).
 *
 * Close to the identity for small |x|, approaches +-limit for large |x|.
 * A non-positive limit gives zero.
 */
template <typename T>
[[nodiscard]] inline T soft_clip(T x, T limit = T { 1 }) noexcept
{
    if (limit <= T { 0 })
        return T { 0 };
    return limit * std::tanh(x / limit);
}

// =============================================================================
// Wrapping and folding
// =============================================================================

/**
 * @brief Wrap @p x into [lo, hi) with modulo semantics.
 *
 * Unlike std::fmod, handles negative values and arbitrary lo correctly.
 * Equivalent to the GLSL mod() applied after shifting by lo.
 *
 * Example: wrap(-0.1F, 0.F, 1.F) -> 0.9F
 */
template <typename T>
[[nodiscard]] inline T wrap(T x, T lo, T hi) noexcept
{
    const T range = hi - lo;
    if (range <= T { 0 })
        return lo;
    return x - range * std::floor((x - lo) / range);
}

/**
 * @brief Ping-pong (triangle wave): fold @p x back and forth in [lo, hi].
 *
 * At x = lo the value is lo. It increases to hi then folds back toward lo.
 * Period is 2 * (hi - lo). Use for oscillating parameters, bounce animations,
 * or any signal that should reverse at the boundary instead of wrapping.
 *
 * Example: ping_pong(1.3F, 0.F, 1.F) -> 0.7F
 */
template <typename T>
[[nodiscard]] inline T ping_pong(T x, T lo, T hi) noexcept
{
    const T range = hi - lo;
    if (range <= T { 0 })
        return lo;
    const T shifted = x - lo;
    const T period = T { 2 } * range;
    const T t = shifted - period * std::floor(shifted / period);
    return lo + (t < range ? t : period - t);
}

// =============================================================================
// Snapping
// =============================================================================

/**
 * @brief Round @p x to the nearest multiple of @p step.
 *
 * std::round(x / step) * step but named. step must be > 0.
 *
 * Example: snap(0.73F, 0.25F) -> 0.75F
 */
template <typename T>
[[nodiscard]] inline T snap(T x, T step) noexcept
{
    if (step <= T { 0 })
        return x;
    return std::round(x / step) * step;
}

/**
 * @brief Snap @p x to the nearest multiple of @p step within [lo, hi].
 */
template <typename T>
[[nodiscard]] inline T snap(T x, T lo, T hi, T step) noexcept
{
    return std::clamp(snap(x, step), lo, hi);
}

// =============================================================================
// Easing
// =============================================================================

/**
 * @brief Cubic ease-in: slow start, fast end.
 * @param t Normalized time in [0, 1].
 */
template <typename T>
[[nodiscard]] constexpr T ease_in(T t) noexcept
{
    return t * t * t;
}

/**
 * @brief Cubic ease-out: fast start, slow end.
 * @param t Normalized time in [0, 1].
 */
template <typename T>
[[nodiscard]] constexpr T ease_out(T t) noexcept
{
    const T u = T { 1 } - t;
    return T { 1 } - u * u * u;
}

/**
 * @brief Cubic ease-in-out: slow start, fast middle, slow end.
 * @param t Normalized time in [0, 1].
 */
template <typename T>
[[nodiscard]] constexpr T ease_in_out(T t) noexcept
{
    return t < T { 0.5 }
        ? T { 4 } * t * t * t
        : T { 1 } - T { 4 } * (T { 1 } - t) * (T { 1 } - t) * (T { 1 } - t) * T { 0.5 };
}

// =============================================================================
// Deadzone and sign
// =============================================================================

/**
 * @brief Zero values within [-threshold, threshold] and rescale the remainder
 *        to fill [0, 1] (or [-1, 1] for negative inputs).
 *
 * Standard controller/HID deadzone. Input and output are in [-1, 1].
 * threshold must be in [0, 1).
 *
 * Example: deadzone(0.1F, 0.2F) -> 0.0F  (inside dead zone)
 *          deadzone(0.6F, 0.2F) -> 0.5F  (rescaled from [0.2, 1.0] to [0, 1])
 */
template <typename T>
[[nodiscard]] constexpr T deadzone(T x, T threshold) noexcept
{
    if (std::abs(x) <= threshold)
        return T { 0 };
    const T sign = x > T { 0 } ? T { 1 } : T { -1 };
    return sign * (std::abs(x) - threshold) / (T { 1 } - threshold);
}

/**
 * @brief Sign of @p x, returning -1 or +1, never 0.
 *
 * std::copysign(1, x) but readable. Useful when zero must be treated as
 * positive (e.g. initial state of a direction accumulator).
 */
template <typename T>
[[nodiscard]] constexpr T sign_nonzero(T x) noexcept
{
    return x < T { 0 } ? T { -1 } : T { 1 };
}

} // namespace MayaFlux::Kinesis
