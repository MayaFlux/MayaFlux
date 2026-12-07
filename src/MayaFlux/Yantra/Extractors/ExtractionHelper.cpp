#include "ExtractionHelper.hpp"

#include "MayaFlux/Kinesis/Discrete/Analysis.hpp"
#include "MayaFlux/Kinesis/Discrete/Extract.hpp"

namespace MayaFlux::Yantra {

namespace D = Kinesis::Discrete;

const ExtractionMeasures& host_extraction_measures()
{
    static const ExtractionMeasures measures {
        .rms = [](std::span<const double> data, size_t count, uint32_t hop, uint32_t window) {
            return D::rms(data, count, hop, window);
        },
        .mean = [](std::span<const double> data, size_t count, uint32_t hop, uint32_t window) {
            return D::mean(data, count, hop, window);
        },
        .spectral_energy = [](std::span<const double> data, size_t count, uint32_t hop, uint32_t window) {
            return D::spectral_energy(data, count, hop, window);
        },
        .onsets = [](std::span<const double> data, uint32_t window, uint32_t hop, double threshold) {
            return D::onset_positions(data, window, hop, threshold);
        },
    };
    return measures;
}

namespace {

    using Spans = std::vector<std::pair<size_t, size_t>>;

    std::vector<std::vector<double>> sliced(const std::vector<std::span<const double>>& channels, const std::vector<Spans>& spans)
    {
        std::vector<std::vector<double>> result;
        result.reserve(channels.size());
        for (size_t i = 0; i < channels.size(); ++i) {
            result.push_back(i < spans.size() ? D::slice_intervals(channels[i], spans[i]) : std::vector<double> {});
        }
        return result;
    }

    /** The window and hop the windowed methods use on a channel of @p size samples. */
    std::pair<uint32_t, uint32_t> fitted(uint32_t window_size, uint32_t hop_size, size_t size)
    {
        const uint32_t w = std::min(window_size, static_cast<uint32_t>(size));
        return { w, std::max(1U, std::min(hop_size, w / 2)) };
    }

    /** Each channel's windows at the indices @p select picks from its values, merged. */
    template <typename Measure, typename Select>
    std::vector<Spans> windows_kept(const std::vector<std::span<const double>>& channels, uint32_t window_size,
        uint32_t hop_size, Measure measure, Select select)
    {
        std::vector<Spans> result;
        result.reserve(channels.size());
        for (const auto& ch : channels) {
            if (ch.empty()) {
                result.emplace_back();
                continue;
            }
            const auto [w, h] = fitted(window_size, hop_size, ch.size());
            const auto values = measure(ch, D::num_windows(ch.size(), w, h), h, w);
            std::vector<size_t> starts;
            for (const size_t i : select(values)) {
                starts.push_back(i * h);
            }
            result.push_back(D::merge_intervals(D::intervals_from_window_starts(starts, w, ch.size())));
        }
        return result;
    }

    /** Indices of the values @p keep accepts. */
    template <typename Keep>
    std::vector<size_t> where(const std::vector<double>& values, Keep keep)
    {
        std::vector<size_t> out;
        for (size_t i = 0; i < values.size(); ++i) {
            if (keep(values[i])) {
                out.push_back(i);
            }
        }
        return out;
    }

    double mean_of(const std::vector<double>& values)
    {
        double sum = 0.0;
        for (const double v : values) {
            sum += v;
        }
        return values.empty() ? 0.0 : sum / static_cast<double>(values.size());
    }

}

std::vector<std::vector<std::pair<size_t, size_t>>> high_energy_intervals(
    const std::vector<std::span<const double>>& channels,
    double energy_threshold,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    return windows_kept(channels, window_size, hop_size, measures.rms, [energy_threshold](const std::vector<double>& energy) {
        return where(energy, [energy_threshold](double v) { return v > energy_threshold; });
    });
}

std::vector<std::vector<double>> extract_high_energy(
    const std::vector<std::span<const double>>& channels,
    double energy_threshold,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    return sliced(channels, high_energy_intervals(channels, energy_threshold, window_size, hop_size, measures));
}

std::vector<std::vector<std::pair<size_t, size_t>>> peak_intervals(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    double min_distance,
    uint32_t region_size)
{
    std::vector<Spans> result;
    result.reserve(channels.size());
    for (const auto& ch : channels) {
        if (ch.size() < 3) {
            result.emplace_back();
            continue;
        }
        const auto [lo, hi] = std::ranges::minmax_element(ch);
        if (*hi - *lo < std::numeric_limits<double>::epsilon()) {
            result.emplace_back();
            continue;
        }
        const auto pos = D::peak_positions(ch, threshold, static_cast<size_t>(min_distance));
        result.push_back(D::merge_intervals(D::regions_around_positions(pos, region_size / 2, ch.size())));
    }
    return result;
}

std::vector<std::vector<double>> extract_peaks(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    double min_distance,
    uint32_t region_size)
{
    return sliced(channels, peak_intervals(channels, threshold, min_distance, region_size));
}

std::vector<std::vector<std::pair<size_t, size_t>>> outlier_intervals(
    const std::vector<std::span<const double>>& channels,
    double std_dev_threshold,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    return windows_kept(channels, window_size, hop_size, measures.mean, [std_dev_threshold](const std::vector<double>& means) {
        const double gm = mean_of(means);
        double var = 0.0;
        for (const double v : means) {
            var += (v - gm) * (v - gm);
        }
        const double gs = means.empty() ? 0.0 : std::sqrt(var / static_cast<double>(means.size()));
        return gs > 0.0 ? where(means, [&](double v) { return std::abs(v - gm) > std_dev_threshold * gs; }) : std::vector<size_t> {};
    });
}

std::vector<std::vector<double>> extract_outliers(
    const std::vector<std::span<const double>>& channels,
    double std_dev_threshold,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    return sliced(channels, outlier_intervals(channels, std_dev_threshold, window_size, hop_size, measures));
}

std::vector<std::vector<std::pair<size_t, size_t>>> high_spectral_intervals(
    const std::vector<std::span<const double>>& channels,
    double spectral_threshold,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    return windows_kept(channels, window_size, hop_size, measures.spectral_energy, [spectral_threshold](const std::vector<double>& energy) {
        return where(energy, [spectral_threshold](double v) { return v > spectral_threshold; });
    });
}

std::vector<std::vector<double>> extract_high_spectral(
    const std::vector<std::span<const double>>& channels,
    double spectral_threshold,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    return sliced(channels, high_spectral_intervals(channels, spectral_threshold, window_size, hop_size, measures));
}

std::vector<std::vector<std::pair<size_t, size_t>>> above_mean_intervals(
    const std::vector<std::span<const double>>& channels,
    double mean_multiplier,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    return windows_kept(channels, window_size, hop_size, measures.mean, [mean_multiplier](const std::vector<double>& means) {
        const double threshold = mean_of(means) * mean_multiplier;
        return where(means, [threshold](double v) { return v > threshold; });
    });
}

std::vector<std::vector<double>> extract_above_mean(
    const std::vector<std::span<const double>>& channels,
    double mean_multiplier,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    return sliced(channels, above_mean_intervals(channels, mean_multiplier, window_size, hop_size, measures));
}

std::vector<std::vector<std::pair<size_t, size_t>>> window_intervals(
    const std::vector<std::span<const double>>& channels,
    uint32_t window_size,
    double overlap)
{
    std::vector<Spans> result;
    result.reserve(channels.size());
    for (const auto& ch : channels) {
        Spans windows;
        if (window_size > 0 && overlap >= 0.0 && overlap < 1.0 && ch.size() >= window_size) {
            const auto hop = std::max(1U, static_cast<uint32_t>(window_size * (1.0 - overlap)));
            for (size_t start = 0; start + window_size <= ch.size(); start += hop) {
                windows.emplace_back(start, start + window_size);
            }
        }
        result.push_back(std::move(windows));
    }
    return result;
}

std::vector<std::vector<double>> extract_overlapping_windows(
    const std::vector<std::span<const double>>& channels,
    uint32_t window_size,
    double overlap)
{
    std::vector<std::vector<double>> result;
    result.reserve(channels.size());
    for (const auto& ch : channels)
        result.push_back(D::overlapping_windows(ch, window_size, overlap));
    return result;
}

std::vector<std::vector<std::pair<size_t, size_t>>> zero_crossing_intervals(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    double min_distance,
    uint32_t region_size)
{
    std::vector<Spans> result;
    result.reserve(channels.size());
    for (const auto& ch : channels) {
        if (ch.empty() || region_size == 0) {
            result.emplace_back();
            continue;
        }
        auto all = D::zero_crossing_positions(ch, threshold);
        std::vector<size_t> filtered;
        size_t last = 0;
        for (size_t p : all) {
            if (filtered.empty() || (p - last) >= static_cast<size_t>(min_distance)) {
                filtered.push_back(p);
                last = p;
            }
        }
        result.push_back(D::merge_intervals(D::regions_around_positions(filtered, region_size / 2, ch.size())));
    }
    return result;
}

std::vector<std::vector<double>> extract_zero_crossings(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    double min_distance,
    uint32_t region_size)
{
    return sliced(channels, zero_crossing_intervals(channels, threshold, min_distance, region_size));
}

std::vector<std::vector<std::pair<size_t, size_t>>> silence_intervals(
    const std::vector<std::span<const double>>& channels,
    double silence_threshold,
    uint32_t min_duration,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    auto result = windows_kept(channels, window_size, hop_size, measures.rms, [silence_threshold](const std::vector<double>& energy) {
        return where(energy, [silence_threshold](double v) { return v <= silence_threshold; });
    });
    for (auto& runs : result) {
        std::erase_if(runs, [min_duration](const auto& run) { return run.second - run.first < min_duration; });
    }
    return result;
}

std::vector<std::vector<double>> extract_silence(
    const std::vector<std::span<const double>>& channels,
    double silence_threshold,
    uint32_t min_duration,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    return sliced(channels, silence_intervals(channels, silence_threshold, min_duration, window_size, hop_size, measures));
}

std::vector<std::vector<std::pair<size_t, size_t>>> onset_intervals(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    uint32_t region_size,
    uint32_t fft_window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    std::vector<Spans> result;
    result.reserve(channels.size());
    for (const auto& ch : channels) {
        if (ch.empty()) {
            result.emplace_back();
            continue;
        }
        const auto pos = measures.onsets(ch, fft_window_size, hop_size, threshold);
        result.push_back(D::merge_intervals(D::regions_around_positions(pos, region_size / 2, ch.size())));
    }
    return result;
}

std::vector<std::vector<double>> extract_onsets(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    uint32_t region_size,
    uint32_t fft_window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    return sliced(channels, onset_intervals(channels, threshold, region_size, fft_window_size, hop_size, measures));
}

std::vector<std::vector<std::pair<size_t, size_t>>> onset_piece_intervals(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    uint32_t fft_window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    std::vector<Spans> result;
    result.reserve(channels.size());
    for (const auto& ch : channels) {
        if (ch.empty()) {
            result.emplace_back();
            continue;
        }
        const auto pos = measures.onsets(ch, fft_window_size, hop_size, threshold);
        result.push_back(D::spans_between(pos, ch.size()));
    }
    return result;
}

std::vector<std::vector<std::pair<size_t, size_t>>> quiet_piece_intervals(
    const std::vector<std::span<const double>>& channels,
    uint32_t min_distance,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures)
{
    std::vector<Spans> result;
    result.reserve(channels.size());
    for (const auto& ch : channels) {
        if (ch.empty()) {
            result.emplace_back();
            continue;
        }
        const auto [w, h] = fitted(window_size, hop_size, ch.size());
        const auto energy = measures.rms(ch, D::num_windows(ch.size(), w, h), h, w);
        const size_t apart = std::max<size_t>(1, (static_cast<size_t>(min_distance) + h - 1) / h);
        std::vector<size_t> cuts;
        for (const size_t window : D::trough_positions(energy, apart)) {
            cuts.push_back(window * h + w / 2);
        }
        result.push_back(D::spans_between(cuts, ch.size()));
    }
    return result;
}

} // namespace MayaFlux::Yantra
