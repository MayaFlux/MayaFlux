#pragma once

/**
 * @file ExtractionHelper.hpp
 * @brief Named multichannel extraction functions for FeatureExtractor
 *
 * One function per ExtractionMethod case. Each operates on a vector of
 * const double spans (one per channel) and returns one output vector per
 * channel. Single-channel callers use channels[0].
 *
 * Each *_intervals function gives, per channel, the half open sample ranges
 * its method picks, and its extract_* twin copies those ranges out. The
 * ranges are merged except for window_intervals, whose windows overlap, and
 * the piece methods, whose ranges cover the channel end to end.
 *
 * No classes, no analyzer dependencies, no indirection.
 * All math delegates directly to Kinesis::Discrete.
 */

namespace MayaFlux::Yantra {

/**
 * @struct ExtractionMeasures
 * @brief The measuring steps of the extraction functions, so that they can be run elsewhere.
 *
 * Positions are picked and samples copied by the extraction functions
 * themselves; only these values come from outside them. A windowed measure
 * takes the samples, the window count, the hop and the window, and gives one
 * value per window.
 */
struct ExtractionMeasures {
    using Windowed = std::function<std::vector<double>(std::span<const double>, size_t, uint32_t, uint32_t)>;

    Windowed rms;
    Windowed mean;
    Windowed spectral_energy;
    /** Samples, FFT window, hop and threshold to onset positions. */
    std::function<std::vector<size_t>(std::span<const double>, uint32_t, uint32_t, double)> onsets;
};

/** @brief The measures of Kinesis::Discrete, which run on the host. */
[[nodiscard]] MAYAFLUX_API const ExtractionMeasures& host_extraction_measures();

MAYAFLUX_API std::vector<std::vector<double>> extract_high_energy(
    const std::vector<std::span<const double>>& channels,
    double energy_threshold,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

MAYAFLUX_API std::vector<std::vector<double>> extract_peaks(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    double min_distance,
    uint32_t region_size);

MAYAFLUX_API std::vector<std::vector<double>> extract_outliers(
    const std::vector<std::span<const double>>& channels,
    double std_dev_threshold,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

MAYAFLUX_API std::vector<std::vector<double>> extract_high_spectral(
    const std::vector<std::span<const double>>& channels,
    double spectral_threshold,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

MAYAFLUX_API std::vector<std::vector<double>> extract_above_mean(
    const std::vector<std::span<const double>>& channels,
    double mean_multiplier,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

MAYAFLUX_API std::vector<std::vector<double>> extract_overlapping_windows(
    const std::vector<std::span<const double>>& channels,
    uint32_t window_size,
    double overlap);

MAYAFLUX_API std::vector<std::vector<double>> extract_zero_crossings(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    double min_distance,
    uint32_t region_size);

MAYAFLUX_API std::vector<std::vector<double>> extract_silence(
    const std::vector<std::span<const double>>& channels,
    double silence_threshold,
    uint32_t min_duration,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

MAYAFLUX_API std::vector<std::vector<double>> extract_onsets(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    uint32_t region_size,
    uint32_t fft_window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

/** @brief Windows whose RMS is above the threshold, merged. */
MAYAFLUX_API std::vector<std::vector<std::pair<size_t, size_t>>> high_energy_intervals(
    const std::vector<std::span<const double>>& channels,
    double energy_threshold,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

/** @brief region_size around each peak, merged. */
MAYAFLUX_API std::vector<std::vector<std::pair<size_t, size_t>>> peak_intervals(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    double min_distance,
    uint32_t region_size);

/** @brief Windows whose mean lies more than std_dev_threshold deviations from the mean of all, merged. */
MAYAFLUX_API std::vector<std::vector<std::pair<size_t, size_t>>> outlier_intervals(
    const std::vector<std::span<const double>>& channels,
    double std_dev_threshold,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

/** @brief Windows whose spectral energy is above the threshold, merged. */
MAYAFLUX_API std::vector<std::vector<std::pair<size_t, size_t>>> high_spectral_intervals(
    const std::vector<std::span<const double>>& channels,
    double spectral_threshold,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

/** @brief Windows whose mean is above mean_multiplier times the mean of all, merged. */
MAYAFLUX_API std::vector<std::vector<std::pair<size_t, size_t>>> above_mean_intervals(
    const std::vector<std::span<const double>>& channels,
    double mean_multiplier,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

/** @brief Every full window, a hop of window_size * (1 - overlap) apart, unmerged. Nothing for an overlap outside [0, 1). */
MAYAFLUX_API std::vector<std::vector<std::pair<size_t, size_t>>> window_intervals(
    const std::vector<std::span<const double>>& channels,
    uint32_t window_size,
    double overlap);

/** @brief region_size around each zero crossing at least min_distance after the last, merged. */
MAYAFLUX_API std::vector<std::vector<std::pair<size_t, size_t>>> zero_crossing_intervals(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    double min_distance,
    uint32_t region_size);

/** @brief Runs of windows whose RMS is at or below the threshold, merged, those shorter than min_duration dropped. */
MAYAFLUX_API std::vector<std::vector<std::pair<size_t, size_t>>> silence_intervals(
    const std::vector<std::span<const double>>& channels,
    double silence_threshold,
    uint32_t min_duration,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

/** @brief region_size around each onset, merged. */
MAYAFLUX_API std::vector<std::vector<std::pair<size_t, size_t>>> onset_intervals(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    uint32_t region_size,
    uint32_t fft_window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

/** @brief The channel cut at each onset, from its start to its end: before the first onset, then each to the next. */
MAYAFLUX_API std::vector<std::vector<std::pair<size_t, size_t>>> onset_piece_intervals(
    const std::vector<std::span<const double>>& channels,
    double threshold,
    uint32_t fft_window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

/**
 * @brief The channel cut at the middle of its quietest windows, by RMS, the cuts at least min_distance samples apart,
 *        from its start to its end.
 */
MAYAFLUX_API std::vector<std::vector<std::pair<size_t, size_t>>> quiet_piece_intervals(
    const std::vector<std::span<const double>>& channels,
    uint32_t min_distance,
    uint32_t window_size,
    uint32_t hop_size,
    const ExtractionMeasures& measures = host_extraction_measures());

} // namespace MayaFlux::Yantra
