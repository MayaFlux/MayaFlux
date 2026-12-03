#pragma once

/**
 * @file ExtractionHelper.hpp
 * @brief Named multichannel extraction functions for FeatureExtractor
 *
 * One function per ExtractionMethod case. Each operates on a vector of
 * const double spans (one per channel) and returns one output vector per
 * channel. Single-channel callers use channels[0].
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

} // namespace MayaFlux::Yantra
