#include "Transform.hpp"
#include "Taper.hpp"

#include <execution>

namespace MayaFlux::Kinesis::Discrete {

// ============================================================================
// Pointwise arithmetic
// ============================================================================

void linear(std::span<double> data, double a, double b) noexcept
{
    std::ranges::transform(data, data.begin(),
        [a, b](double x) { return a * x + b; });
}

void power(std::span<double> data, double exponent) noexcept
{
    std::ranges::transform(data, data.begin(),
        [exponent](double x) { return std::pow(x, exponent); });
}

void exponential(std::span<double> data, double a, double b, double base) noexcept
{
    if (base == std::numbers::e) {
        std::ranges::transform(data, data.begin(),
            [a, b](double x) { return a * std::exp(b * x); });
    } else {
        std::ranges::transform(data, data.begin(),
            [a, b, base](double x) { return a * std::pow(base, b * x); });
    }
}

void logarithmic(std::span<double> data, double a, double b, double c, double base) noexcept
{
    const double log_factor = (base == std::numbers::e) ? 1.0 : (1.0 / std::log(base));
    std::ranges::transform(data, data.begin(),
        [a, b, c, log_factor](double x) {
            const double arg = b * x + c;
            return (arg > 0.0) ? a * std::log(arg) * log_factor : 0.0;
        });
}

void clamp(std::span<double> data, double lo, double hi) noexcept
{
    std::ranges::transform(data, data.begin(),
        [lo, hi](double x) { return std::clamp(x, lo, hi); });
}

void quantize(std::span<double> data, uint8_t bits) noexcept
{
    const double levels = std::pow(2.0, bits) - 1.0;
    const double inv_levels = 1.0 / levels;
    std::ranges::transform(data, data.begin(),
        [levels, inv_levels](double x) {
            const double clamped = std::clamp(x, -1.0, 1.0);
            return static_cast<double>(std::lrint(clamped * levels)) * inv_levels;
        });
}

void normalize(std::span<double> data, double target_min, double target_max) noexcept
{
    if (data.empty())
        return;

    double lo = data[0];
    double hi = data[0];
    for (double v : data) {
        if (v < lo)
            lo = v;
        if (v > hi)
            hi = v;
    }

    if (hi == lo)
        return;

    const double inv_src = 1.0 / (hi - lo);
    const double dst_range = target_max - target_min;
    std::ranges::transform(data, data.begin(),
        [lo, inv_src, dst_range, target_min](double x) {
            return (x - lo) * inv_src * dst_range + target_min;
        });
}

// ============================================================================
// Temporal shape
// ============================================================================

void reverse(std::span<double> data) noexcept
{
    std::ranges::reverse(data);
}

void fade(std::span<double> data, double fade_in_ratio, double fade_out_ratio) noexcept
{
    if (data.empty())
        return;

    const size_t n = data.size();
    const auto in_end = static_cast<size_t>(fade_in_ratio * static_cast<double>(n));
    const size_t out_start = n - static_cast<size_t>(fade_out_ratio * static_cast<double>(n));

    const double pi = std::numbers::pi;

    if (in_end > 0) {
        const auto in_len = static_cast<double>(in_end - 1);
        for (size_t i = 0; i < in_end; ++i) {
            const double t = (in_len > 0.0)
                ? static_cast<double>(i) / in_len
                : 1.0;
            data[i] *= std::sin(t * pi * 0.5);
        }
    }

    if (out_start < n) {
        const auto out_len = static_cast<double>(n - 1 - out_start);
        for (size_t i = out_start; i < n; ++i) {
            const double t = (out_len > 0.0)
                ? static_cast<double>(i - out_start) / out_len
                : 1.0;
            data[i] *= std::cos(t * pi * 0.5);
        }
    }
}

std::vector<double> slice(std::span<const double> data,
    double start_ratio,
    double end_ratio)
{
    if (data.empty() || end_ratio <= start_ratio)
        return {};

    const size_t s = static_cast<size_t>(std::clamp(start_ratio, 0.0, 1.0) * static_cast<double>(data.size()));
    const size_t e = static_cast<size_t>(std::clamp(end_ratio, 0.0, 1.0) * static_cast<double>(data.size()));

    if (s >= e)
        return {};

    return { data.begin() + s, data.begin() + e };
}

std::vector<double> delay(std::span<const double> data,
    uint32_t delay_samples,
    double fill_value)
{
    std::vector<double> out(data.size() + delay_samples, fill_value);
    std::ranges::copy(data, out.begin() + delay_samples);
    return out;
}

// ============================================================================
// Resampling / interpolation
// ============================================================================

void interpolate_linear(std::span<const double> src, std::span<double> dst) noexcept
{
    const size_t dst_n = dst.size();
    const size_t src_n = src.size();

    if (dst_n == 0 || src_n == 0)
        return;

    if (dst_n == 1 || src_n == 1) {
        std::ranges::fill(dst, src[0]);
        return;
    }

    const double step = static_cast<double>(src_n - 1) / static_cast<double>(dst_n - 1);

    std::for_each(std::execution::par_unseq,
        std::views::iota(size_t { 0 }, dst_n).begin(),
        std::views::iota(size_t { 0 }, dst_n).end(),
        [&src, &dst, step, src_n](size_t i) {
            const double pos = static_cast<double>(i) * step;
            const auto idx = static_cast<size_t>(pos);
            const size_t idx1 = std::min(idx + 1, src_n - 1);
            const double frac = pos - static_cast<double>(idx);
            dst[i] = src[idx] + frac * (src[idx1] - src[idx]);
        });
}

void interpolate_cubic(std::span<const double> src, std::span<double> dst) noexcept
{
    const size_t dst_n = dst.size();
    const size_t src_n = src.size();

    if (dst_n == 0 || src_n == 0)
        return;

    if (dst_n == 1 || src_n == 1) {
        std::ranges::fill(dst, src[0]);
        return;
    }

    const double step = static_cast<double>(src_n - 1) / static_cast<double>(dst_n - 1);
    const size_t last = src_n - 1;

    std::for_each(std::execution::par_unseq,
        std::views::iota(size_t { 0 }, dst_n).begin(),
        std::views::iota(size_t { 0 }, dst_n).end(),
        [&src, &dst, step, last](size_t i) {
            const double pos = static_cast<double>(i) * step;
            const auto idx = static_cast<size_t>(pos);
            const double f = pos - static_cast<double>(idx);

            const size_t i0 = idx > 0 ? idx - 1 : 0;
            const size_t i1 = idx;
            const size_t i2 = std::min(idx + 1, last);
            const size_t i3 = std::min(idx + 2, last);

            const double y0 = src[i0], y1 = src[i1], y2 = src[i2], y3 = src[i3];
            const double a = -0.5 * y0 + 1.5 * y1 - 1.5 * y2 + 0.5 * y3;
            const double b = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
            const double c = -0.5 * y0 + 0.5 * y2;
            dst[i] = ((a * f + b) * f + c) * f + y1;
        });
}

std::vector<double> time_stretch(std::span<const double> data, double stretch_factor)
{
    if (data.empty() || stretch_factor <= 0.0)
        return {};

    if (stretch_factor == 1.0)
        return { data.begin(), data.end() };

    const auto out_size = static_cast<size_t>(
        static_cast<double>(data.size()) * stretch_factor);

    if (out_size == 0)
        return {};

    std::vector<double> out(out_size);
    interpolate_linear(data, out);
    return out;
}

std::vector<double> ramp_linear(size_t n, double start, double end)
{
    if (n == 0)
        return {};
    if (n == 1)
        return { start };

    std::vector<double> out(n);
    const double step = (end - start) / static_cast<double>(n - 1);
    for (size_t i = 0; i < n; ++i)
        out[i] = start + step * static_cast<double>(i);
    return out;
}

std::vector<double> ramp_exponential(size_t n, double start, double end)
{
    if (n == 0)
        return {};

    constexpr double k_min_magnitude = 1e-9;
    double s = start;
    if (std::abs(s) < k_min_magnitude)
        s = std::copysign(k_min_magnitude, s == 0.0 ? 1.0 : s);

    if (n == 1)
        return { s };

    double e = end;
    if (std::abs(e) < k_min_magnitude)
        e = std::copysign(k_min_magnitude, e == 0.0 ? 1.0 : e);
    if ((s < 0.0) != (e < 0.0))
        e = std::copysign(std::abs(e), s);

    std::vector<double> out(n);
    const double growth = std::pow(e / s, 1.0 / static_cast<double>(n - 1));
    out[0] = s;
    for (size_t i = 1; i < n; ++i)
        out[i] = out[i - 1] * growth;
    return out;
}

std::vector<double> pitch_synchronous_overlap_add(
    std::span<const double> data,
    std::span<const size_t> positions,
    std::span<const double> frequencies,
    double sample_rate,
    double pitch_ratio,
    double stretch_factor,
    std::span<const double> targets)
{
    if (data.empty() || !(sample_rate > 0.0) || !(pitch_ratio > 0.0) || !(stretch_factor > 0.0))
        return {};

    const size_t points = std::min(positions.size(), frequencies.size());
    const double unpitched = std::max(2.0, std::round(0.01 * sample_rate));

    const auto pitch_at = [&](size_t sample) {
        if (points == 0)
            return 0.0;
        const auto upper = std::upper_bound(positions.begin(), positions.begin() + static_cast<std::ptrdiff_t>(points), sample);
        const auto after = static_cast<size_t>(upper - positions.begin());
        if (after == 0)
            return frequencies[0];
        if (after == points)
            return frequencies[points - 1];
        const double before_value = frequencies[after - 1];
        const double after_value = frequencies[after];
        const double along = static_cast<double>(sample - positions[after - 1])
            / static_cast<double>(positions[after] - positions[after - 1]);
        if (before_value > 0.0 && after_value > 0.0)
            return before_value * std::pow(after_value / before_value, along);
        return along < 0.5 ? before_value : after_value;
    };

    const auto size = static_cast<int64_t>(data.size());
    const auto read = [&](int64_t at) {
        return at >= 0 && at < size ? data[static_cast<size_t>(at)] : 0.0;
    };

    const auto ratio_at = [&](size_t sample) {
        const size_t wanted = std::min(points, targets.size());
        if (wanted == 0)
            return pitch_ratio;
        const auto upper = std::upper_bound(positions.begin(), positions.begin() + static_cast<std::ptrdiff_t>(wanted), sample);
        const auto after = static_cast<size_t>(upper - positions.begin());
        size_t nearest = after == 0 ? 0 : after - 1;
        if (after > 0 && after < wanted && positions[after] - sample < sample - positions[after - 1])
            nearest = after;
        const double source = pitch_at(sample);
        return targets[nearest] > 0.0 && source > 0.0 ? targets[nearest] / source : pitch_ratio;
    };

    std::vector<int64_t> marks { 0 };
    std::vector<bool> pitched;
    while (marks.back() < size) {
        const int64_t mark = marks.back();
        const double frequency = pitch_at(static_cast<size_t>(mark));
        const bool voiced = frequency > 0.0 && frequency < sample_rate / 2.0;
        const auto period = static_cast<int64_t>(std::llround(voiced ? sample_rate / frequency : unpitched));
        int64_t next = mark + std::max<int64_t>(period, 2);

        if (voiced && mark >= period) {
            const int64_t reach = period / 8;
            const int64_t half = period / 2;
            double best = -std::numeric_limits<double>::infinity();
            int64_t chosen = next;
            for (int64_t shift = -reach; shift <= reach; ++shift) {
                double product = 0.0;
                double energy = 0.0;
                for (int64_t i = -half; i <= half; ++i) {
                    const double candidate = read(next + shift + i);
                    product += candidate * read(mark + i);
                    energy += candidate * candidate;
                }
                const double score = energy > 0.0 ? product / std::sqrt(energy) : 0.0;
                if (score > best || (score == best && std::abs(shift) < std::abs(chosen - next))) {
                    best = score;
                    chosen = next + shift;
                }
            }
            next = chosen;
        }

        pitched.push_back(voiced);
        marks.push_back(next);
    }
    pitched.push_back(pitched.back());

    const auto length = static_cast<size_t>(static_cast<double>(data.size()) * stretch_factor);
    std::vector<double> out(length, 0.0);
    std::vector<double> weight(length, 0.0);

    size_t nearest = 0;
    for (double place = 0.0;;) {
        const double source = place / stretch_factor;
        while (nearest + 1 < marks.size()
            && std::abs(static_cast<double>(marks[nearest + 1]) - source) <= std::abs(static_cast<double>(marks[nearest]) - source))
            ++nearest;

        const int64_t mark = marks[nearest];
        const int64_t right = nearest + 1 < marks.size() ? marks[nearest + 1] - mark : mark - marks[nearest - 1];
        const int64_t left = nearest > 0 ? mark - marks[nearest - 1] : right;
        const auto centre = static_cast<int64_t>(std::llround(place));
        if (centre - left >= static_cast<int64_t>(length))
            break;

        for (int64_t i = -left + 1; i < right; ++i) {
            const int64_t at = centre + i;
            if (at < 0 || at >= static_cast<int64_t>(length))
                continue;
            const double span = static_cast<double>(i < 0 ? left : right);
            const double window = 0.5 + 0.5 * std::cos(std::numbers::pi * static_cast<double>(i) / span);
            out[static_cast<size_t>(at)] += window * read(mark + i);
            weight[static_cast<size_t>(at)] += window;
        }

        const double step = static_cast<double>(right) / (pitched[nearest] ? ratio_at(static_cast<size_t>(std::max<int64_t>(mark, 0))) : 1.0);
        place += std::max(step, 1.0);
    }

    for (size_t i = 0; i < length; ++i) {
        if (weight[i] > 1.0)
            out[i] /= weight[i];
    }
    return out;
}

std::vector<double> resampled_overlap_add(
    std::span<const double> src,
    std::span<const double> ratios,
    uint32_t window_size,
    uint32_t hop_size)
{
    if (src.empty() || window_size < 2 || hop_size == 0 || hop_size > window_size / 2) {
        return { src.begin(), src.end() };
    }
    const auto size = static_cast<std::ptrdiff_t>(src.size());
    const auto taper = hann(window_size);
    const auto half = static_cast<std::ptrdiff_t>(window_size / 2);
    const double last = static_cast<double>(size - 1);
    const double* samples = src.data();

    std::vector<double> out(src.size(), 0.0);
    std::vector<double> weight(src.size(), 0.0);
    for (std::ptrdiff_t start = -half; start < size; start += hop_size) {
        const std::ptrdiff_t centre = start + half;
        double ratio = 1.0;
        if (!ratios.empty()) {
            ratio = ratios[static_cast<size_t>(std::clamp<std::ptrdiff_t>(centre, 0, static_cast<std::ptrdiff_t>(ratios.size()) - 1))];
        }
        if (!(ratio > 0.0) || !std::isfinite(ratio)) {
            ratio = 1.0;
        }
        const auto first = static_cast<size_t>(std::max<std::ptrdiff_t>(0, -start));
        const auto end = static_cast<size_t>(std::min<std::ptrdiff_t>(window_size, size - start));
        const auto from = static_cast<double>(centre) - static_cast<double>(half) * ratio;

        for (size_t k = first; k < end; ++k) {
            const auto place = static_cast<size_t>(start + static_cast<std::ptrdiff_t>(k));
            const double at = std::fma(static_cast<double>(k), ratio, from);
            const double held = std::clamp(at, 0.0, last);
            const auto lower = static_cast<size_t>(held);
            const size_t upper = std::min(lower + 1, src.size() - 1);
            const double along = held - static_cast<double>(lower);
            const double value = samples[lower] + (samples[upper] - samples[lower]) * along;
            const double inside = (at >= 0.0 && at <= last) ? 1.0 : 0.0;
            out[place] += taper[k] * value * inside;
            weight[place] += taper[k];
        }
    }
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = weight[i] > 1e-12 ? out[i] / weight[i] : src[i];
    }
    return out;
}

} // namespace MayaFlux::Kinesis::Discrete
