#pragma once

/**
 * @file Spectral.hpp
 * @brief Short-time Fourier domain primitives for MayaFlux::Kinesis
 *
 * Pure functions operating on contiguous double-precision spans.
 * No MayaFlux type dependencies. Domain-agnostic: the same primitives
 * serve audio, control, and any other sampled sequence.
 *
 * All functions that modify frequency content use weighted overlap-add
 * (WOLA) synthesis with a Hann analysis window. The synthesis window is
 * the same Hann window; at 75% overlap (hop = N/4) the OLA normalisation
 * factor is constant and the reconstruction is exact up to numerical noise.
 *
 * Eigen FFT dependency is confined to the .cpp translation unit.
 */

namespace MayaFlux::Kinesis::Discrete {

/**
 * @brief Callable type for per-frame spectrum modification
 *        Receives the one-sided complex spectrum (bins 0..N/2 inclusive)
 *        and the frame index. Modifications are written back in-place.
 */
using SpectrumProcessor = std::function<void(std::vector<std::complex<double>>&, size_t)>;

// ============================================================================
// Core STFT engine
// ============================================================================

/**
 * @brief Apply a per-frame spectrum processor via WOLA analysis-synthesis
 *
 * Frames the input with a Hann window, calls @p processor on each frame's
 * one-sided spectrum, reconstructs via IFFT, and accumulates with WOLA
 * normalisation. Output length equals input length.
 *
 * @param src          Input samples
 * @param window_size  FFT frame size (power of 2, >= 64)
 * @param hop_size     Hop between analysis frames
 * @param processor    Per-frame spectrum callback
 * @return             Processed output, same length as src
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> apply_spectral(
    std::span<const double> src,
    uint32_t window_size,
    uint32_t hop_size,
    const SpectrumProcessor& processor);

/**
 * @brief The one-sided spectra of the frames of a signal, from the first sample to the last.
 *
 * Frame f is the Hann windowed window_size samples from f * hop_size, as apply_spectral frames them, zero past the
 * end, and frames begin at every hop_size while a sample lies there, so the last frames hold the tail and the first
 * holds the start. A signal shorter than a window is one frame.
 *
 * @param src         Input samples
 * @param window_size FFT frame size, a power of 2 of at least 2
 * @param hop_size    Samples between frames, at least 1
 * @return            One spectrum of window_size / 2 + 1 bins for each frame; none for no samples
 * @throws std::invalid_argument for a hop of 0 or a window that is not a power of 2 of at least 2
 */
[[nodiscard]] MAYAFLUX_API std::vector<std::vector<std::complex<double>>> spectral_frames(
    std::span<const double> src,
    uint32_t window_size,
    uint32_t hop_size);

/**
 * @brief Add the inverse transform of one spectrum to an output, Hann windowed, as apply_spectral synthesises a frame.
 *
 * The windowed samples times @p weight are added to @p output from @p position, and the window squared to @p norm
 * there; whatever lies past the end of @p output is left out. Spectra from any frames, laid at any positions,
 * accumulate into the same pair, and normalise_overlap then divides: frames laid over one another are averaged by
 * their window energy, not summed, so the level does not rise with how many overlap.
 *
 * @param output      Samples so far
 * @param norm        Window energy so far, as many values as @p output
 * @param spectrum    window_size / 2 + 1 bins
 * @param position    First sample of the frame in @p output
 * @param weight      Scales this frame's samples and not the energy it adds to norm, so a weaker frame counts for less
 * @param window_size FFT frame size, as for spectral_frames
 * @throws std::invalid_argument for a spectrum of another size, a norm of another size than output, or a window as
 *         spectral_frames refuses
 */
MAYAFLUX_API void accumulate_spectrum(
    std::span<double> output,
    std::span<double> norm,
    std::span<const std::complex<double>> spectrum,
    size_t position,
    double weight,
    uint32_t window_size);

/**
 * @brief Divide each sample by the window energy laid over it, where there is any: the last step after accumulate_spectrum.
 * @param output Samples
 * @param norm   Window energy at each, as many values as @p output
 */
MAYAFLUX_API void normalise_overlap(std::span<double> output, std::span<const double> norm);

// ============================================================================
// Spectral transforms
// ============================================================================

/**
 * @brief Hard bandpass filter: zero all bins outside [lo_hz, hi_hz]
 * @param src          Input samples
 * @param lo_hz        Lower frequency bound (Hz)
 * @param hi_hz        Upper frequency bound (Hz)
 * @param sample_rate  Sample rate (Hz)
 * @param window_size  FFT frame size
 * @param hop_size     Analysis hop
 * @return             Filtered output
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> spectral_filter(
    std::span<const double> src,
    double lo_hz,
    double hi_hz,
    double sample_rate,
    uint32_t window_size = 1024,
    uint32_t hop_size = 256);

/**
 * @brief Spectral phase inversion (conjugate all bins)
 * @param src          Input samples
 * @param window_size  FFT frame size
 * @param hop_size     Analysis hop
 * @return             Phase-inverted output
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> spectral_invert(
    std::span<const double> src,
    uint32_t window_size = 1024,
    uint32_t hop_size = 256);

/**
 * @brief Linear spectral tilt: scale each bin by a factor that rises
 *        linearly from 1 at bin 0 to @p enhancement_factor at the Nyquist bin
 *
 * This is a first-order spectral emphasis, not a true harmonic detector;
 * caller should be aware that it brightens high-frequency energy
 * uniformly regardless of harmonic * structure.
 *
 * @param src                Input samples
 * @param enhancement_factor Gain at the Nyquist bin (> 1 brightens, < 1 darkens)
 * @param window_size        FFT frame size
 * @param hop_size           Analysis hop
 * @return                   Enhanced output
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> harmonic_enhance(
    std::span<const double> src,
    double enhancement_factor,
    uint32_t window_size = 1024,
    uint32_t hop_size = 256);

/**
 * @brief Hard spectral gate: zero bins whose magnitude is below the threshold
 * @param src           Input samples
 * @param threshold_db  Gate threshold in dBFS; bins below are zeroed
 * @param window_size   FFT frame size
 * @param hop_size      Analysis hop
 * @return              Gated output
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> spectral_gate(
    std::span<const double> src,
    double threshold_db,
    uint32_t window_size = 1024,
    uint32_t hop_size = 256);

// ============================================================================
// Selections in time and frequency
// ============================================================================

/**
 * @struct SpectralSelection
 * @brief A span of samples and a band of frequencies, with soft edges.
 *
 * The weight is 1 inside, falls to 0 over a raised cosine of the given widths
 * outside each edge, and is the product of the time and frequency weights. A
 * width of 0 gives a hard edge. Both edges of each span are inside.
 */
struct SpectralSelection {
    double first { 0.0 }; ///< First sample, may lie outside the signal
    double end { 0.0 }; ///< Last sample
    double low_hz { 0.0 };
    double high_hz { 0.0 };
    double feather_samples { 0.0 }; ///< Width of the fall outside the time edges
    double feather_hz { 0.0 }; ///< Width of the fall outside the frequency edges
};

/**
 * @brief The weight of a selection at one sample and one frequency
 * @return 0 to 1
 */
[[nodiscard]] MAYAFLUX_API double selection_weight(
    const SpectralSelection& selection, double sample, double hz) noexcept;

/**
 * @brief The gain of every bin of one window under a gain inside a selection and another outside it
 *
 * The gain of a bin is outside + (inside - outside) * weight, taken at the
 * window's centre sample and the bin's frequency.
 *
 * @param selection   The selection, in samples of the signal
 * @param inside      Gain where the weight is 1
 * @param outside     Gain where the weight is 0
 * @param centre      Sample at the middle of the window, in the selection's own samples
 * @param sample_rate Sample rate in Hz
 * @param window_size FFT frame size
 * @return            window_size values, equal at k and window_size - k
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> selection_gains(
    const SpectralSelection& selection,
    double inside,
    double outside,
    double centre,
    double sample_rate,
    uint32_t window_size);

/**
 * @brief A signal with @p pad samples added on each side, continued by linear prediction
 *
 * An autoregressive model is fitted by Burg's method to the last, and for the
 * start the first, @p span samples, and run on to give the added samples. It is
 * stable, so a continuation decays rather than grows. Sinusoids and sums of them
 * continue as themselves, which a mirrored or zero padded end cannot do. A
 * signal of fewer than 4 samples, or one that is silent, continues as its end
 * sample held, and an empty signal gives an empty one.
 *
 * @param src   Input samples
 * @param pad   Samples added at each end
 * @param order Model order, lowered to a third of the samples it is fitted to
 * @param span  Most samples at each end the model is fitted to
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> autoregressive_extension(
    std::span<const double> src, size_t pad, size_t order = 32, size_t span = 2048);

/**
 * @brief Multiply a selection of the spectrum by one gain and the rest by another
 *
 * The signal is continued by window_size on both sides before the transform and
 * trimmed after, so the first and last samples are overlapped by whole windows,
 * of what the signal would go on to be, and an edit there neither meets the near
 * zero normalisation of apply_spectral nor reads a false edge.
 * A window is placed by its centre sample, taken as the signal's first or last
 * sample while it lies in the padding, so a selection that reaches an end of the
 * signal reaches the padding too. Gain 0 inside is a hole, 0 outside keeps only
 * the selection, and 1 and 1 give the signal back to rounding.
 *
 * @param src         Input samples
 * @param selection   The selection, in samples of src
 * @param inside      Gain inside the selection
 * @param outside     Gain outside it
 * @param sample_rate Sample rate in Hz
 * @param window_size FFT frame size
 * @param hop_size    Analysis hop, at most window_size
 * @return            Output, same length as src
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> select_gain(
    std::span<const double> src,
    const SpectralSelection& selection,
    double inside,
    double outside,
    double sample_rate,
    uint32_t window_size = 1024,
    uint32_t hop_size = 256);

// ============================================================================
// Phase vocoder operations
// ============================================================================

/**
 * @brief Time-stretch via phase vocoder analysis-synthesis
 *
 * Produces output of length approximately src.size() * stretch_factor.
 * Spectral envelopes and pitched content are preserved without aliasing.
 * Sharp transients exhibit mild pre-echo at high stretch ratios (> 2×),
 * which is inherent to the standard phase vocoder algorithm.
 *
 * Recommended parameters for audio at 48 kHz:
 *   window_size = 2048, analysis_hop = 512 (75% overlap).
 *
 * @param src           Input samples
 * @param stretch_factor >1 = slower/longer, <1 = faster/shorter; 1 returns copy
 * @param window_size   FFT frame size (power of 2, >= 64)
 * @param analysis_hop  Analysis hop Ha; synthesis hop Hs = Ha * stretch_factor
 * @return              Time-stretched output
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> phase_vocoder_stretch(
    std::span<const double> src,
    double stretch_factor,
    uint32_t window_size = 2048,
    uint32_t analysis_hop = 512);

/**
 * @brief The phase step of phase_vocoder_stretch, on transforms made elsewhere
 *
 * Replaces every bin of consecutive full complex spectra by its magnitude at
 * the accumulated synthesis phase, in frame order, and mirrors the upper half.
 * The DC and Nyquist bins of the input are read as real, which they are for a
 * real signal. A transform made on a device is rephased with this, then
 * inverted and overlap added at the synthesis hop.
 *
 * @param frames        window_size interleaved re, im bins per frame, rewritten in place
 * @param window_size   Bins per frame (power of 2)
 * @param analysis_hop  Samples between the frames that were transformed
 * @param synthesis_hop Samples between the frames as they will be added
 */
MAYAFLUX_API void phase_vocoder_rephase(
    std::span<double> frames,
    uint32_t window_size,
    uint32_t analysis_hop,
    uint32_t synthesis_hop);

/**
 * @brief Pitch-shift by resampling around a phase vocoder stretch
 *
 * Stretches by pitch_ratio with phase_vocoder_stretch, then resamples back to
 * the original length with linear interpolation, which preserves duration while
 * shifting pitch.
 *
 * @param src          Input samples
 * @param pitch_ratio  Output frequency over input frequency, 2.0 is one octave up
 * @param window_size  FFT frame size
 * @param analysis_hop Analysis hop
 * @return             Pitch-shifted output, same length as src; a copy for a
 *                     ratio of 1 and empty when the ratio is not positive
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> pitch_shift(
    std::span<const double> src,
    double pitch_ratio,
    uint32_t window_size = 2048,
    uint32_t analysis_hop = 512);

// ============================================================================
// Frequency shift
// ============================================================================

/**
 * @brief The gain of every bin of a window under a frequency shift: 0 for a
 *        component the shift would carry below 0 Hz or above Nyquist, 1 for
 *        the rest.
 * @param shift_hz    Shift in Hz, negative to move down
 * @param sample_rate Sample rate in Hz
 * @param window_size FFT frame size
 * @return            window_size values, equal at k and window_size - k
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> frequency_shift_gains(
    double shift_hz,
    double sample_rate,
    uint32_t window_size);

/**
 * @brief Turn a signal and its Hilbert transform by a rising phase.
 * @param real     The signal
 * @param hilbert  Its Hilbert transform, of the same length
 * @param shift_hz Frequency added to every component
 * @param sample_rate Sample rate in Hz
 * @return real[n] * cos(w n) - hilbert[n] * sin(w n), with w from shift_hz
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> rotate_analytic(
    std::span<const double> real,
    std::span<const double> hilbert,
    double shift_hz,
    double sample_rate);

/**
 * @brief Move every component of a signal by the same number of Hz.
 *
 * Single sideband modulation through apply_spectral: the analytic signal of the
 * windows is turned by shift_hz. Unlike a pitch shift the ratios between
 * partials change. Components that would leave 0 Hz to Nyquist are removed
 * rather than folded.
 *
 * @param src         Input samples
 * @param shift_hz    Shift in Hz, negative to move down
 * @param sample_rate Sample rate in Hz
 * @param window_size FFT frame size
 * @param hop_size    Analysis hop
 * @return            Shifted output, same length as src
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> frequency_shift(
    std::span<const double> src,
    double shift_hz,
    double sample_rate,
    uint32_t window_size = 1024,
    uint32_t hop_size = 256);

/**
 * @brief Carry every component of each window to its frequency times a ratio of that window.
 *
 * A phase vocoder that keeps its hop: the magnitude of each bin moves to the bin
 * nearest its own times the ratio at the window's centre sample, and its true
 * frequency, read from the phase advance since the window before, is scaled with
 * it so moved partials stay continuous. Resonances move with the partials, as
 * with resampling, and the duration stays. A window whose ratio is 1, or not a
 * positive number, is left as it is. The signal is continued by window_size on
 * both sides, as select_gain does, so the ends are overlapped by whole windows.
 *
 * @param src         Input samples
 * @param ratios      Ratio at each sample of src, the last held past its end; empty is 1 everywhere
 * @param window_size FFT frame size
 * @param hop_size    Analysis and synthesis hop, at most window_size / 2
 * @return            Output, same length as src
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> frequency_scale(
    std::span<const double> src,
    std::span<const double> ratios,
    uint32_t window_size = 1024,
    uint32_t hop_size = 256);

/**
 * @brief Split a signal into what repeats at its period and the rest, by the pitch-scaled harmonic filter.
 *
 * Windows are centred every hop_size samples. Each spans a whole number of the
 * period at its centre, at least `periods` and enough to reach the next two
 * centres, under a periodic Hann taper, so the harmonics of the period fall on
 * known bins of its transform. Those bins, doubled for the taper's mean of one
 * half, are the periodic part, and what is left of the window is the aperiodic
 * part. Both are overlap added and divided by the summed tapers, so they sum to
 * the signal. A window with no period, or one under 2 samples, is all aperiodic.
 * After Jackson and Shadle, "Pitch-scaled estimation of simultaneous voiced and
 * turbulence-noise components in speech", IEEE TSAP 2001, which takes 4 periods.
 *
 * The period must be right. One an octave too short leaves the odd harmonics in
 * the aperiodic part; one an octave too long keeps them all but lets the rest in
 * at the bins between them.
 *
 * @param src       Input samples
 * @param period_at Period in samples, fractional, at each sample of src, the last held past its end;
 *                  0 or less where there is none, and empty for none anywhere
 * @param periods   Least whole periods a window spans, at least 2
 * @param hop_size  Samples between window centres, at least 1
 * @return          The periodic part and the aperiodic part, each as long as src
 */
[[nodiscard]] MAYAFLUX_API std::pair<std::vector<double>, std::vector<double>> pitch_scaled_split(
    std::span<const double> src,
    std::span<const double> period_at,
    uint32_t periods = 4,
    uint32_t hop_size = 256);

// ============================================================================
// Spectral projections
// ============================================================================

/**
 * @brief Linear projections of the windowed power spectrum of each frame
 *
 * Frames the input at @p hop_size, multiplies each frame by @p taper, zero
 * pads it to @p window_size and takes the power spectrum |X[k]|^2 of bins
 * 0..window_size/2. Row r of @p weights holds one weight per bin, and the
 * result of row r for a frame is the sum over bins of weight * power. Band
 * energies, spectral moments and filterbank outputs are all such rows.
 * Frames are whole: a trailing partial frame is not analysed.
 *
 * @param src          Input samples
 * @param window_size  FFT frame size
 * @param hop_size     Distance between frame starts
 * @param weights      Rows of window_size/2+1 weights, row major
 * @param taper        window_size coefficients applied to each frame; empty is rectangular
 * @return             frames * rows values, row major; empty when the arguments do not fit
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> spectral_projection(
    std::span<const double> src,
    uint32_t window_size,
    uint32_t hop_size,
    std::span<const double> weights,
    std::span<const double> taper = {});

} // namespace MayaFlux::Kinesis::Discrete
