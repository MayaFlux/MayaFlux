#include "Extract.hpp"

namespace MayaFlux::Kinesis::Discrete {

bool validate_window_parameters(uint32_t window_size, uint32_t hop_size, size_t data_size) noexcept
{
    if (window_size == 0 || hop_size == 0)
        return false;
    if (data_size == 0)
        return true;
    return data_size >= 3;
}

std::vector<std::pair<size_t, size_t>> merge_intervals(
    const std::vector<std::pair<size_t, size_t>>& intervals)
{
    if (intervals.empty())
        return {};

    auto sorted = intervals;
    std::ranges::sort(sorted, [](const auto& a, const auto& b) { return a.first < b.first; });

    std::vector<std::pair<size_t, size_t>> merged;
    merged.push_back(sorted[0]);

    for (size_t i = 1; i < sorted.size(); ++i) {
        auto& last = merged.back();
        const auto& cur = sorted[i];
        if (cur.first <= last.second) {
            last.second = std::max(last.second, cur.second);
        } else {
            merged.push_back(cur);
        }
    }

    return merged;
}

std::vector<std::pair<size_t, size_t>> intersect_intervals(
    const std::vector<std::pair<size_t, size_t>>& first,
    const std::vector<std::pair<size_t, size_t>>& second)
{
    const auto a = merge_intervals(first);
    const auto b = merge_intervals(second);
    std::vector<std::pair<size_t, size_t>> out;
    size_t i = 0;
    size_t j = 0;
    while (i < a.size() && j < b.size()) {
        const size_t lo = std::max(a[i].first, b[j].first);
        const size_t hi = std::min(a[i].second, b[j].second);
        if (lo < hi) {
            out.emplace_back(lo, hi);
        }
        if (a[i].second < b[j].second) {
            ++i;
        } else {
            ++j;
        }
    }
    return out;
}

std::vector<double> slice_intervals(
    std::span<const double> data,
    const std::vector<std::pair<size_t, size_t>>& intervals)
{
    std::vector<double> out;
    for (const auto& [s, e] : intervals) {
        if (s < data.size() && e <= data.size() && s < e) {
            out.insert(out.end(), data.begin() + s, data.begin() + e);
        }
    }
    return out;
}

std::vector<double> overlap_add_intervals(
    std::span<const double> data,
    const std::vector<std::pair<size_t, size_t>>& intervals,
    std::span<const size_t> starts,
    std::span<const double> shape)
{
    const size_t count = std::min(intervals.size(), starts.size());
    const auto laid = [&](size_t i) {
        const auto& [s, e] = intervals[i];
        return s < e && e <= data.size();
    };

    size_t length = 0;
    for (size_t i = 0; i < count; ++i) {
        if (laid(i)) {
            length = std::max(length, starts[i] + (intervals[i].second - intervals[i].first));
        }
    }

    const auto weight = [&shape](size_t j, size_t n) {
        if (shape.empty()) {
            return 1.0;
        }
        if (shape.size() == 1 || n == 1) {
            return shape.front();
        }
        const double u = static_cast<double>(j) * static_cast<double>(shape.size() - 1) / static_cast<double>(n - 1);
        const auto k = std::min(static_cast<size_t>(u), shape.size() - 2);
        const double t = u - static_cast<double>(k);
        return shape[k] + (shape[k + 1] - shape[k]) * t;
    };

    std::vector<double> out(length, 0.0);
    for (size_t i = 0; i < count; ++i) {
        if (!laid(i)) {
            continue;
        }
        const auto& [s, e] = intervals[i];
        const size_t n = e - s;
        for (size_t j = 0; j < n; ++j) {
            out[starts[i] + j] += data[s + j] * weight(j, n);
        }
    }
    return out;
}

namespace {

    std::span<const double> values_inside(
        std::span<const double> values,
        std::span<const size_t> positions,
        const std::pair<size_t, size_t>& interval)
    {
        const size_t count = std::min(values.size(), positions.size());
        const auto first = std::ranges::lower_bound(positions.first(count), interval.first);
        const auto last = std::ranges::lower_bound(positions.first(count), interval.second);
        if (first >= last) {
            return {};
        }
        return values.subspan(static_cast<size_t>(first - positions.begin()), static_cast<size_t>(last - first));
    }

}

std::vector<double> interval_share_above(
    std::span<const double> values,
    std::span<const size_t> positions,
    const std::vector<std::pair<size_t, size_t>>& intervals,
    double threshold)
{
    std::vector<double> out;
    out.reserve(intervals.size());
    for (const auto& interval : intervals) {
        const auto inside = values_inside(values, positions, interval);
        const auto above = std::ranges::count_if(inside, [threshold](double v) { return v >= threshold; });
        out.push_back(inside.empty() ? 0.0 : static_cast<double>(above) / static_cast<double>(inside.size()));
    }
    return out;
}

std::vector<double> interval_median(
    std::span<const double> values,
    std::span<const size_t> positions,
    const std::vector<std::pair<size_t, size_t>>& intervals)
{
    std::vector<double> out;
    out.reserve(intervals.size());
    for (const auto& interval : intervals) {
        const auto inside = values_inside(values, positions, interval);
        if (inside.empty()) {
            out.push_back(0.0);
            continue;
        }
        std::vector<double> sorted(inside.begin(), inside.end());
        std::ranges::sort(sorted);
        const size_t mid = sorted.size() / 2;
        out.push_back(sorted.size() % 2 == 1 ? sorted[mid] : 0.5 * (sorted[mid - 1] + sorted[mid]));
    }
    return out;
}

std::vector<double> interval_weighted_mean(
    std::span<const double> values,
    size_t value_span,
    const std::vector<std::pair<size_t, size_t>>& intervals)
{
    std::vector<double> out;
    out.reserve(intervals.size());
    for (const auto& [start, end] : intervals) {
        double sum = 0.0;
        size_t weight = 0;
        if (value_span > 0 && end > start) {
            for (size_t i = start / value_span; i < values.size() && i * value_span < end; ++i) {
                const size_t overlap = std::min<size_t>(end, (i + 1) * value_span) - std::max<size_t>(start, i * value_span);
                sum += values[i] * static_cast<double>(overlap);
                weight += overlap;
            }
        }
        out.push_back(weight > 0 ? sum / static_cast<double>(weight) : 0.0);
    }
    return out;
}

std::pair<std::vector<size_t>, std::vector<double>> gather_intervals(
    std::span<const double> values,
    std::span<const size_t> positions,
    const std::vector<std::pair<size_t, size_t>>& intervals)
{
    std::pair<std::vector<size_t>, std::vector<double>> out;
    size_t offset = 0;
    for (const auto& interval : intervals) {
        const auto& [start, end] = interval;
        if (end <= start) {
            continue;
        }
        const auto inside = values_inside(values, positions, interval);
        const auto first = inside.empty() ? size_t { 0 } : static_cast<size_t>(inside.data() - values.data());
        for (size_t i = 0; i < inside.size(); ++i) {
            out.first.push_back(offset + (positions[first + i] - start));
            out.second.push_back(inside[i]);
        }
        offset += end - start;
    }
    return out;
}

std::vector<std::pair<size_t, size_t>> spans_between(std::span<const size_t> positions, size_t length)
{
    if (length == 0)
        return {};

    std::vector<size_t> cuts;
    std::ranges::copy_if(positions, std::back_inserter(cuts), [length](size_t p) { return p > 0 && p < length; });
    std::ranges::sort(cuts);
    const auto repeated = std::ranges::unique(cuts);
    cuts.erase(repeated.begin(), repeated.end());

    std::vector<std::pair<size_t, size_t>> spans;
    spans.reserve(cuts.size() + 1);
    size_t start = 0;
    for (const size_t cut : cuts) {
        spans.emplace_back(start, cut);
        start = cut;
    }
    spans.emplace_back(start, length);
    return spans;
}

std::vector<std::pair<size_t, size_t>> unjoin_intervals(
    const std::vector<std::pair<size_t, size_t>>& intervals,
    const std::vector<std::pair<size_t, size_t>>& spans)
{
    std::vector<std::pair<size_t, size_t>> out;
    for (const auto& [first, end] : intervals) {
        size_t offset = 0;
        for (const auto& [from, to] : spans) {
            const size_t length = to > from ? to - from : 0;
            const size_t lo = std::max(first, offset);
            const size_t hi = std::min(end, offset + length);
            if (lo < hi)
                out.emplace_back(from + (lo - offset), from + (hi - offset));
            offset += length;
            if (offset >= end)
                break;
        }
    }
    return out;
}

std::vector<std::pair<size_t, size_t>> regions_around_positions(
    const std::vector<size_t>& positions,
    size_t half_region,
    size_t data_size)
{
    std::vector<std::pair<size_t, size_t>> out;
    out.reserve(positions.size());
    for (size_t pos : positions) {
        const size_t s = (pos >= half_region) ? pos - half_region : 0;
        const size_t e = std::min(pos + half_region, data_size);
        if (s < e)
            out.emplace_back(s, e);
    }
    return out;
}

std::vector<std::pair<size_t, size_t>> intervals_from_window_starts(
    const std::vector<size_t>& window_starts,
    uint32_t window_size,
    size_t data_size)
{
    std::vector<std::pair<size_t, size_t>> out;
    out.reserve(window_starts.size());
    for (size_t s : window_starts) {
        const size_t e = std::min(s + static_cast<size_t>(window_size), data_size);
        if (s < e)
            out.emplace_back(s, e);
    }
    return out;
}

std::vector<double> overlapping_windows(
    std::span<const double> data,
    uint32_t window_size,
    double overlap)
{
    if (window_size == 0 || overlap < 0.0 || overlap >= 1.0 || data.size() < window_size)
        return {};

    const auto hop = std::max(1U, static_cast<uint32_t>(window_size * (1.0 - overlap)));
    std::vector<double> out;
    out.reserve(((data.size() - window_size) / hop + 1) * window_size);

    for (size_t start = 0; start + window_size <= data.size(); start += hop)
        out.insert(out.end(), data.begin() + start, data.begin() + start + window_size);

    return out;
}

std::vector<double> windowed_by_indices(
    std::span<const double> data,
    const std::vector<size_t>& window_starts,
    uint32_t window_size)
{
    std::vector<double> out;
    if (window_size == 0)
        return out;

    out.reserve(window_starts.size() * window_size);
    for (size_t s : window_starts) {
        if (s + window_size <= data.size()) {
            out.insert(out.end(), data.begin() + s, data.begin() + s + window_size);
        }
    }

    return out;
}

} // namespace MayaFlux::Kinesis::Discrete
