#pragma once

/**
 * @file Transform.hpp
 * @brief Discrete sequence transformation primitives for MayaFlux::Kinesis
 *
 * Pure numerical functions operating on contiguous double-precision spans.
 * No MayaFlux type dependencies. Domain-agnostic — the same primitives
 * serve audio, visual, control, and any other sampled sequence.
 *
 * All mutating functions operate in-place on the supplied span.
 * Functions that change the output size return a new vector.
 * Callers loop over channels; no multichannel wrappers are provided.
 *
 * SIMD notes:
 *   linear, clamp, reverse, fade, normalize, quantize, interpolate_linear,
 *   and interpolate_cubic are written to be auto-vectorisable under
 *   -O2 -march=native (GCC/Clang). Transcendental functions (power,
 *   exponential, logarithmic) remain scalar; they are not hot-path
 *   and require SVML or a polynomial approximation for SIMD throughput.
 */

namespace MayaFlux::Kinesis::Discrete {

// ============================================================================
// Pointwise arithmetic
// ============================================================================

/**
 * @brief Linear map y = a*x + b applied in-place
 * @param data Target span
 * @param a Scale factor
 * @param b Offset
 */
MAYAFLUX_API void linear(std::span<double> data, double a, double b) noexcept;

/**
 * @brief Power map y = x^exponent applied in-place
 *        Scalar transcendental — not SIMD hot-path.
 * @param data Target span
 * @param exponent Exponent
 */
MAYAFLUX_API void power(std::span<double> data, double exponent) noexcept;

/**
 * @brief Exponential map y = a * base^(b*x) applied in-place
 *        Scalar transcendental — not SIMD hot-path.
 * @param data Target span
 * @param a Scale factor
 * @param b Rate
 * @param base Base (default: e)
 */
MAYAFLUX_API void exponential(std::span<double> data, double a, double b,
    double base = std::numbers::e) noexcept;

/**
 * @brief Logarithmic map y = a * log_base(b*x + c) applied in-place
 *        Values where (b*x + c) <= 0 are mapped to 0.
 *        Scalar transcendental — not SIMD hot-path.
 * @param data Target span
 * @param a Scale factor
 * @param b Input scale
 * @param c Input offset
 * @param base Logarithm base (default: e)
 */
MAYAFLUX_API void logarithmic(std::span<double> data, double a, double b, double c,
    double base = std::numbers::e) noexcept;

/**
 * @brief Trigonometric map y = amplitude * f(frequency*x + phase) applied in-place
 * @tparam TrigFunc Callable matching double(double)
 * @param data Target span
 * @param func Trigonometric function (std::sin, std::cos, etc.)
 * @param frequency Frequency scaling applied to x
 * @param amplitude Amplitude scaling applied to output
 * @param phase Phase offset added to x before the function
 */
template <typename TrigFunc>
    requires std::invocable<TrigFunc, double>
    && std::same_as<std::invoke_result_t<TrigFunc, double>, double>
void apply_trig(std::span<double> data,
    TrigFunc func,
    double frequency,
    double amplitude,
    double phase) noexcept
{
    std::ranges::transform(data, data.begin(),
        [&](double x) { return amplitude * func(frequency * x + phase); });
}

/**
 * @brief Clamp values to [lo, hi] in-place
 * @param data Target span
 * @param lo Lower bound
 * @param hi Upper bound
 */
MAYAFLUX_API void clamp(std::span<double> data, double lo, double hi) noexcept;

/**
 * @brief Quantize to n-bit resolution in-place
 *        Input is assumed to be in [-1, 1]; values outside are clamped first.
 *        Uses lrint bias trick to avoid scalar std::round and improve
 *        auto-vectorisation.
 * @param data Target span
 * @param bits Bit depth (1–53)
 */
MAYAFLUX_API void quantize(std::span<double> data, uint8_t bits) noexcept;

/**
 * @brief Normalize to [target_min, target_max] in-place
 *        Single-pass min/max reduction followed by a single transform pass.
 *        No-op when all values are equal.
 * @param data Target span
 * @param target_min Output minimum
 * @param target_max Output maximum
 */
MAYAFLUX_API void normalize(std::span<double> data,
    double target_min = -1.0,
    double target_max = 1.0) noexcept;

// ============================================================================
// Temporal shape
// ============================================================================

/**
 * @brief Reverse temporal order in-place
 * @param data Target span
 */
MAYAFLUX_API void reverse(std::span<double> data) noexcept;

/**
 * @brief Apply equal-power (cosine) fade-in then fade-out envelope in-place
 *        The cosine taper maintains constant perceived loudness at the
 *        crossover point (0 dB centre gain vs −6 dB for a linear taper).
 * @param data Target span
 * @param fade_in_ratio Fraction of data length used for fade-in  [0, 1]
 * @param fade_out_ratio Fraction of data length used for fade-out [0, 1]
 */
MAYAFLUX_API void fade(std::span<double> data,
    double fade_in_ratio,
    double fade_out_ratio) noexcept;

/**
 * @brief Extract a contiguous slice by ratio, returning a new vector
 * @param data Source span
 * @param start_ratio Normalised start position [0, 1]
 * @param end_ratio Normalised end position   [0, 1], must be > start_ratio
 * @return Slice data; empty if parameters are degenerate
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> slice(
    std::span<const double> data,
    double start_ratio,
    double end_ratio);

/**
 * @brief Prepend delay_samples zero-valued (or fill_value) samples, returning a new vector
 * @param data Source span
 * @param delay_samples Number of samples to prepend
 * @param fill_value Value used for the prepended region
 * @return Delayed output of size data.size() + delay_samples
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> delay(
    std::span<const double> data,
    uint32_t delay_samples,
    double fill_value = 0.0);

// ============================================================================
// Resampling / interpolation
// ============================================================================

/**
 * @brief Linear interpolation from src into dst (caller sizes dst)
 *        Branchless inner loop with precomputed step; dst may be larger or
 *        smaller than src. The final index is clamped via std::min rather
 *        than a conditional branch, permitting auto-vectorisation.
 * @param src Source span (read-only)
 * @param dst Destination span (written in-place)
 */
MAYAFLUX_API void interpolate_linear(std::span<const double> src,
    std::span<double> dst) noexcept;

/**
 * @brief Catmull-Rom cubic interpolation from src into dst (caller sizes dst)
 *        Branchless boundary clamping; Horner evaluation form.
 * @param src Source span (read-only, at least 2 samples)
 * @param dst Destination span (written in-place)
 */
MAYAFLUX_API void interpolate_cubic(std::span<const double> src,
    std::span<double> dst) noexcept;

/**
 * @brief Time-stretch via linear interpolation resampling
 *        Fast but alias-naive: no anti-aliasing pre-filter is applied when
 *        stretch_factor < 1. Suitable for control signals and non-critical
 *        upsampling. For audio time-stretching use
 *        Discrete::phase_vocoder_stretch (PhaseVocoder.hpp).
 * @param data Source span
 * @param stretch_factor >1 = longer/slower, <1 = shorter/faster; 1 returns copy
 * @return Resampled vector
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> time_stretch(
    std::span<const double> data,
    double stretch_factor);

/**
 * @brief Linear ramp from start to end over n samples
 * @param n Length in samples
 * @param start First value
 * @param end Last value
 * @return Vector of length n; n == 1 returns { start }
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> ramp_linear(size_t n, double start = 0.0, double end = 1.0);

/**
 * @brief Exponential ramp from start to end over n samples
 *
 * Each step multiplies by a constant growth factor. A true exponential
 * cannot originate at zero, so @p start is clamped away from it; callers
 * wanting a curve that begins at silence should offset the result.
 *
 * @param n Length in samples
 * @param start First value, clamped to magnitude >= 1e-9
 * @param end Last value
 * @return Vector of length n; n == 1 returns { start }
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> ramp_exponential(size_t n, double start = 0.001, double end = 1.0);

/**
 * @brief Shift pitch and stretch time by overlapping grains one period long, keeping formants.
 *
 * Pitch synchronous overlap add. Grains are cut at the pitch of the source,
 * each aligned to the one before, and placed again at the new period. They are
 * not resampled, so the resonances that shape a vowel stay where they are.
 * Stretches with no pitch are cut every 10 ms and keep their own spacing, so
 * a stretch factor repeats or drops them and the ratio does not move them. A
 * ratio and factor of 1 give the source back.
 *
 * It needs a sound with one pitch at a time and a contour that follows it; an
 * octave error in the contour is heard. A sound with no pulses, such as a steady
 * sum of sines, is heard at the common divisor of the pitches before and after
 * (220 Hz moved to 330 Hz is heard at 110 Hz); on a pulse train, as a voice is,
 * the pitch is the one asked for.
 *
 * @param data           Input span
 * @param positions      Sample indices of the contour points, ascending, in data's own sample rate
 * @param frequencies    Pitch in Hz at each point, 0 where there is none; one per position
 * @param sample_rate    Sample rate of data, in Hz
 * @param pitch_ratio    Output pitch over input pitch
 * @param stretch_factor Output length over input length
 * @param targets        Pitch in Hz wanted at each position, 0 to leave pitch_ratio to
 *                       it there; empty for none. Only pitched stretches move.
 * @return data.size() * stretch_factor samples, empty when the ratio, factor or
 *         sample rate is not positive
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> pitch_synchronous_overlap_add(
    std::span<const double> data,
    std::span<const size_t> positions,
    std::span<const double> frequencies,
    double sample_rate,
    double pitch_ratio,
    double stretch_factor = 1.0,
    std::span<const double> targets = {});

/**
 * @brief Read each window of a signal at a rate of its own and overlap add it where it was.
 *
 * Windows of window_size samples start every hop_size samples, the first reaching
 * window_size / 2 before the signal so every sample is covered. Each is read around
 * its centre at the ratio at that centre, tapered by a Hann window and added back at
 * its own place, and the sum is divided by the summed taper. A ratio above 1 raises
 * the period and every resonance with it, and the duration stays. Reading between
 * samples is linear and unfiltered, so a ratio above 1 folds what it carries past
 * Nyquist, and samples outside the signal are read as 0. A ratio of 1 everywhere
 * gives the signal back.
 *
 * @param src         Input samples
 * @param ratios      Ratio at each sample of src, the last held past its end; empty is 1 everywhere
 * @param window_size Samples per window, at least 2
 * @param hop_size    Samples between windows, from 1 to window_size / 2
 * @return            Output, same length as src; a copy when the window or hop is out of range
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> resampled_overlap_add(
    std::span<const double> src,
    std::span<const double> ratios,
    uint32_t window_size,
    uint32_t hop_size);

} // namespace MayaFlux::Kinesis::Discrete
