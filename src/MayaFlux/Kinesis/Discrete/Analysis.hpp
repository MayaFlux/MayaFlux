#pragma once

/**
 * @file Analysis.hpp
 * @brief Discrete sequence analysis primitives for MayaFlux::Kinesis
 *
 * Pure numerical functions operating on contiguous double-precision spans.
 * No MayaFlux type dependencies. All functions are domain-agnostic — the
 * same primitives serve audio, visual, control, and any other sampled sequence.
 *
 * ## Design constraints
 * - Inputs are immutable spans; outputs are value-returning vectors
 * - All windowed functions require pre-computed num_windows from the caller
 * - Parallelism is handled internally via std::execution::par_unseq
 * - Spectral functions carry an Eigen::FFT dependency and are not portable
 *   to compute shader contexts; a future kernel-compatible variant will be
 *   a separate function set
 *
 * ## SIMD portability
 * All non-spectral, non-position functions are auto-vectorisable with
 * -O2 -march=native. Spectral functions are not — they delegate to Eigen::FFT.
 * Position-finding functions (zero crossings, peaks, onsets) produce sparse
 * output and are inherently scalar.
 */

namespace MayaFlux::Kinesis::Discrete {

// ============================================================================
// Window utilities
// ============================================================================

/**
 * @brief Compute the number of analysis windows for a given data size
 * @param data_size Number of samples
 * @param window_size Samples per window
 * @param hop_size Samples between window starts
 * @return Number of complete windows, 0 if data_size < window_size
 */
[[nodiscard]] inline size_t num_windows(size_t data_size, uint32_t window_size, uint32_t hop_size) noexcept
{
    if (data_size < window_size)
        return 0;
    return (data_size - window_size) / hop_size + 1;
}

// ============================================================================
// Energy
// ============================================================================

/**
 * @brief RMS energy per window
 * @param data Input span
 * @param n_windows Pre-computed window count from num_windows()
 * @param hop_size Samples between window starts
 * @param window_size Samples per window
 * @return Per-window RMS values
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> rms(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Peak amplitude per window
 * @param data Input span
 * @param n_windows Pre-computed window count from num_windows()
 * @param hop_size Samples between window starts
 * @param window_size Samples per window
 * @return Per-window peak absolute values
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> peak(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Power (sum of squares) per window
 * @param data Input span
 * @param n_windows Pre-computed window count from num_windows()
 * @param hop_size Samples between window starts
 * @param window_size Samples per window
 * @return Per-window power values
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> power(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Dynamic range in dB per window
 *
 * Computes 20*log10(max_abs / max(min_abs, 1e-10)) per window.
 *
 * @param data Input span
 * @param n_windows Pre-computed window count from num_windows()
 * @param hop_size Samples between window starts
 * @param window_size Samples per window
 * @return Per-window dynamic range values in dB
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> dynamic_range(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Zero-crossing rate per window
 *
 * Normalised by (window_size - 1), giving crossings per sample.
 *
 * @param data Input span
 * @param n_windows Pre-computed window count from num_windows()
 * @param hop_size Samples between window starts
 * @param window_size Samples per window
 * @return Per-window ZCR values
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> zero_crossing_rate(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Spectral energy per window using Hann-windowed FFT
 *
 * @note Eigen::FFT dependency — not portable to compute shader contexts.
 *
 * @param data Input span
 * @param n_windows Pre-computed window count from num_windows()
 * @param hop_size Samples between window starts
 * @param window_size Samples per window (determines FFT size)
 * @return Per-window summed spectral energy, normalised by window_size
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> spectral_energy(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Low-frequency spectral energy per window
 *
 * Computes energy in the lowest (low_bin_fraction * N/2) bins of the
 * magnitude spectrum. Defaults to the bottom eighth of the spectrum.
 *
 * @note Eigen::FFT dependency — not portable to compute shader contexts.
 *
 * @param data Input span
 * @param n_windows Pre-computed window count from num_windows()
 * @param hop_size Samples between window starts
 * @param window_size Samples per window
 * @param low_bin_fraction Fraction of positive-frequency bins to include (default: 0.125)
 * @return Per-window low-frequency energy values
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> low_frequency_energy(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size,
    double low_bin_fraction = 0.125);

// ============================================================================
// Statistics
// ============================================================================

/**
 * @brief Arithmetic mean per window
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> mean(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Variance per window
 * @param sample_variance If true, divides by (N-1); otherwise by N
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> variance(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size,
    bool sample_variance = true);

/**
 * @brief Standard deviation per window
 * @param sample_variance If true, uses sample variance (N-1)
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> std_dev(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size,
    bool sample_variance = true);

/**
 * @brief Skewness (standardised third central moment) per window
 *
 * Returns 0 when variance is below epsilon rather than branching on zero.
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> skewness(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Excess kurtosis (fourth central moment - 3) per window
 *
 * Normal distribution yields 0. Returns 0 when variance is below epsilon.
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> kurtosis(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Median per window via nth_element partial sort
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> median(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Arbitrary percentile per window via linear interpolation
 * @param percentile Value in [0, 100]
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> percentile(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size,
    double percentile_value);

/**
 * @brief Shannon entropy per window using Sturges-rule histogram
 * @param num_bins Histogram bin count; 0 = auto via Sturges rule
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> entropy(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size,
    size_t num_bins = 0);

/**
 * @brief Minimum value per window
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> min(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Maximum value per window
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> max(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Value range (max - min) per window
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> range(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Sum per window
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> sum(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Sample count per window (as double for pipeline uniformity)
 *
 * Returns the actual number of samples in each window, which may differ
 * from window_size at the final window if data does not divide evenly.
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> count(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Median absolute deviation per window
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> mad(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Coefficient of variation (std_dev / mean) per window
 *
 * Returns 0 when |mean| < 1e-15.
 *
 * @param sample_variance If true, uses sample variance (N-1)
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> coefficient_of_variation(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size,
    bool sample_variance = true);

/**
 * @brief Mode per window via tolerance-bucketed frequency count
 *
 * Buckets values at tolerance 1e-10 and returns the mean of the most
 * frequent bucket.
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> mode(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size);

/**
 * @brief Mean z-score per window
 *
 * Returns the mean of ((x - mean) / std_dev) over each window.
 * Returns 0 when std_dev is zero.
 *
 * @param sample_variance If true, uses sample variance (N-1)
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> mean_zscore(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size,
    bool sample_variance = true);

// ============================================================================
// Periodicity
// ============================================================================

/**
 * @brief Strongest repetition lag per window over a bounded lag range
 *
 * Applies estimate_period (TemporalMeasures.hpp) to each window with one
 * second per sample, so lags are in samples and the semantics are its own:
 * direct sums, strictly positive correlations only, normalised by the
 * window's variance, zero strength for a near-constant window. The longest
 * lag is capped at half the window, and a range that ends up empty gives
 * no estimate.
 *
 * @param data Input span
 * @param n_windows Pre-computed window count from num_windows()
 * @param hop_size Samples between window starts
 * @param window_size Samples per window
 * @param min_lag Shortest lag searched, in samples
 * @param max_lag Longest lag searched, in samples
 * @return Parallel vectors, strengths then lags. Strength is the normalised
 *         autocorrelation at the best lag and the lag is in samples; both
 *         are zero when no lag qualified.
 */
[[nodiscard]] MAYAFLUX_API std::pair<std::vector<double>, std::vector<size_t>> periodicity(
    std::span<const double> data,
    size_t n_windows,
    uint32_t hop_size,
    uint32_t window_size,
    uint32_t min_lag,
    uint32_t max_lag);

// ============================================================================
// Position finders
// ============================================================================

/**
 * @brief Sample indices of zero crossings in the full span
 *
 * @note Produces sparse output; not vectorisable or suitable for compute kernels.
 *
 * @param data Input span
 * @param threshold Crossing threshold (default: 0.0)
 * @return Sorted sample indices where sign changes occur
 */
[[nodiscard]] MAYAFLUX_API std::vector<size_t> zero_crossing_positions(
    std::span<const double> data,
    double threshold = 0.0);

/**
 * @brief Estimate the dominant cycle frequency of a sampled signal
 *
 * Detects zero-crossing positions in @p data and derives frequency from
 * the mean inter-crossing interval. Each consecutive pair of crossings
 * represents one half-period; the mean of all half-periods gives a robust
 * estimate robust to occasional spurious crossings.
 *
 * Returns @p fallback when fewer than two crossings are found (signal is
 * silent, DC, or the buffer is shorter than one half-cycle).
 *
 * @param data        Input span (any sampled sequence)
 * @param sample_rate Samples per second
 * @param fallback    Value returned when estimation is not possible
 * @param threshold   Zero-crossing detection threshold (default: 0.0)
 * @return Estimated frequency in Hz, or @p fallback
 */
[[nodiscard]] MAYAFLUX_API double estimate_frequency(
    std::span<const double> data,
    double sample_rate,
    double fallback = 0.0,
    double threshold = 0.0);

/**
 * @brief A fundamental frequency measured continuously, near an estimate of it.
 *
 * Reads two windows of the signal a few samples apart, centred on a sample, and
 * takes the phase each harmonic of the estimate advanced between them, which
 * gives that partial's frequency without any grid of bins. The result is the
 * energy weighted mean of each partial's frequency over its harmonic number,
 * iterated so the partials are read where they are.
 *
 * It sharpens an estimate and does not find one: a partial further than
 * @p reach_cents from the estimate is left out, so the result stays within that
 * of it. It suits sound whose partials are near whole multiples of one
 * frequency. The fundamental itself need not be present.
 *
 * @param data        The signal. Samples outside it read as zero.
 * @param centre      Sample the measurement is centred on.
 * @param estimate    Frequency in Hz to look near.
 * @param sample_rate Samples per second.
 * @param harmonics   Most partials read, below 0.475 of the sample rate.
 * @param reach_cents Furthest a partial and the result may be from the estimate.
 * @param periods     Window length in periods of the estimate, held between 32 and 128 ms. Longer
 *                    separates the partials of low sound better, shorter follows movement more closely.
 * @return The refined frequency in Hz, or @p estimate when no partial is within reach.
 */
[[nodiscard]] MAYAFLUX_API double refine_fundamental(
    std::span<const double> data,
    size_t centre,
    double estimate,
    double sample_rate,
    uint32_t harmonics = 8,
    double reach_cents = 60.0,
    double periods = 5.0);

/**
 * @brief Sample indices of local peak maxima in the full span
 *
 * A peak at index i satisfies: |data[i]| > threshold,
 * |data[i]| >= |data[i-1]|, |data[i]| >= |data[i+1]|,
 * and i - last_peak >= min_distance.
 *
 * @note Produces sparse output; not vectorisable or suitable for compute kernels.
 *
 * @param data Input span
 * @param threshold Minimum absolute value to qualify as a peak
 * @param min_distance Minimum sample gap between accepted peaks
 * @return Sorted sample indices of detected peaks
 */
[[nodiscard]] MAYAFLUX_API std::vector<size_t> peak_positions(
    std::span<const double> data,
    double threshold = 0.0,
    size_t min_distance = 1);

/**
 * @brief Indices of local minima at least min_distance apart
 *
 * A minimum at index i satisfies data[i] <= data[i-1] and data[i] <= data[i+1].
 * Where two lie closer than min_distance the lower is kept, the earlier on a tie.
 *
 * @param data Input span
 * @param min_distance Minimum gap between accepted minima, 1 or more
 * @return Sorted indices of the minima kept
 */
[[nodiscard]] MAYAFLUX_API std::vector<size_t> trough_positions(
    std::span<const double> data,
    size_t min_distance = 1);

/**
 * @brief Sample indices of the onsets of a spectral flux curve.
 *
 * The curve is divided by its largest value, and its local maxima above the
 * threshold are onsets. Value i is the flux from frame i to frame i + 1.
 *
 * @param flux Half-wave-rectified flux between successive frames
 * @param hop_size Samples between frames
 * @param threshold Normalised flux threshold in [0, 1]
 * @return Sorted sample indices of detected onsets
 */
[[nodiscard]] MAYAFLUX_API std::vector<size_t> onset_peaks(
    std::span<const double> flux,
    uint32_t hop_size,
    double threshold);

/**
 * @brief Sample indices of onsets detected via spectral flux
 *
 * Onset positions are local maxima of the half-wave-rectified spectral
 * flux curve that exceed the normalised threshold. Sequential processing
 * is required — this function is not parallelisable.
 *
 * @note Eigen::FFT dependency. Produces sparse output.
 *       Not suitable for compute shader contexts.
 *
 * @param data Input span
 * @param window_size FFT window size in samples
 * @param hop_size Hop size between successive FFT frames
 * @param threshold Normalised flux threshold in [0, 1] (default: 0.1)
 * @return Sorted sample indices of detected onsets
 */
[[nodiscard]] MAYAFLUX_API std::vector<size_t> onset_positions(
    std::span<const double> data,
    uint32_t window_size,
    uint32_t hop_size,
    double threshold = 0.1);

// ============================================================================
// Matching projections
// ============================================================================

/**
 * @brief Factors on a non-negative series that bring its projections onto rows to targets, changing it least
 *
 * Of every series q with sum_k w_rk q_k = t_r for each row r, the one of least
 * relative entropy to the given series is the series times exp(sum_r lambda_r w_rk).
 * Lambda is found by Levenberg-Marquardt steps on the convex dual, so rows that
 * repeat or sum to one another and rows over values near 0 are solved together.
 * The relative entropy is held to most: a target out of reach, or one that asks
 * for weight where the series has almost none, ends where the change reaches it.
 * It is measured with both series taken over the given one's total, and weighs
 * each value by how much it holds, so values near 0 may take large factors at
 * little cost. Centroids and other ratios are rows too: a mean index of c over
 * the series is the row k - c with target 0.
 *
 * @param series  Values to weight, as a power spectrum; negative values count as 0
 * @param rows    Rows of series.size() weights, row major
 * @param targets One per row
 * @param most    Greatest relative entropy of the weighted series from the series, in nats
 * @return One factor per value of series; all 1 for a series with no positive value,
 *         or rows that do not hold series.size() weights per target
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> exponential_tilt(
    std::span<const double> series,
    std::span<const double> rows,
    std::span<const double> targets,
    double most);

} // namespace MayaFlux::Kinesis::Discrete
