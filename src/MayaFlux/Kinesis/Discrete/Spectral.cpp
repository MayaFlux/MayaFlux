#include "Spectral.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include <execution>

#include <Eigen/Dense>
#include <unsupported/Eigen/FFT>

namespace MayaFlux::Kinesis::Discrete {

namespace {

    constexpr double k_pi = std::numbers::pi;
    constexpr double k_tau = 2.0 * std::numbers::pi;

    /**
     * @brief Pre-computed Hann window, not normalised
     *        The WOLA loop divides by sum-of-squares so normalisation
     *        is applied analytically at reconstruction time.
     */
    [[nodiscard]] std::vector<double> make_hann(uint32_t n)
    {
        std::vector<double> w(n);
        const double inv = 1.0 / static_cast<double>(n - 1);
        for (uint32_t i = 0; i < n; ++i)
            w[i] = 0.5 * (1.0 - std::cos(k_tau * i * inv));
        return w;
    }

    /**
     * @brief Wrap phase to (-pi, pi]
     */
    [[nodiscard]] inline double wrap_phase(double p) noexcept
    {
        p -= k_tau * std::floor((p + k_pi) / k_tau);
        return p;
    }

    /**
     * @brief Build a full N-point conjugate-symmetric spectrum from the
     *        one-sided representation (bins 0..bins-1, bins = N/2+1)
     */
    [[nodiscard]] Eigen::VectorXcd to_full_spectrum(
        const std::vector<std::complex<double>>& onesided,
        uint32_t N)
    {
        const uint32_t bins = N / 2 + 1;
        Eigen::VectorXcd full(static_cast<Eigen::Index>(N));
        for (uint32_t b = 0; b < bins; ++b)
            full(static_cast<Eigen::Index>(b)) = onesided[b];
        for (uint32_t b = bins; b < N; ++b)
            full(static_cast<Eigen::Index>(b)) = std::conj(onesided[N - b]);
        return full;
    }

    void check_frame(uint32_t window_size, uint32_t hop_size)
    {
        if (window_size < 2 || (window_size & (window_size - 1)) != 0 || hop_size == 0) {
            error<std::invalid_argument>(Journal::Component::Kinesis, Journal::Context::Runtime, std::source_location::current(),
                "a spectral frame is a power of 2 of at least 2 samples taken every 1 or more; got {} every {}", window_size, hop_size);
        }
    }

    /**
     * @brief The synthesis value of one bin: its magnitude at the accumulated phase.
     *
     * accumulated and previous are the bin's state, taken from the bin itself
     * on the first frame.
     */
    [[nodiscard]] std::complex<double> advance_bin(
        std::complex<double> bin, bool first, double omega,
        uint32_t analysis_hop, uint32_t synthesis_hop,
        double& accumulated, double& previous)
    {
        const double mag = std::abs(bin);
        const double phase = std::arg(bin);

        if (first) {
            accumulated = phase;
        } else {
            const double true_f = omega + wrap_phase(phase - previous - omega);
            accumulated += static_cast<double>(synthesis_hop) * true_f
                / static_cast<double>(analysis_hop);
        }
        previous = phase;

        return std::polar(mag, accumulated);
    }

} // namespace

// ============================================================================
// Core STFT engine
// ============================================================================

std::vector<double> apply_spectral(
    std::span<const double> src,
    uint32_t window_size,
    uint32_t hop_size,
    const SpectrumProcessor& processor)
{
    if (src.empty())
        return {};

    const uint32_t N = window_size;
    const uint32_t bins = N / 2 + 1;
    const std::vector<double> win = make_hann(N);

    const size_t n_frames = (src.size() >= N)
        ? (src.size() - N) / hop_size + 1
        : 1;

    std::vector<double> output(src.size(), 0.0);
    std::vector<double> norm(src.size(), 0.0);

    Eigen::FFT<double> fft;
    Eigen::VectorXd frame(N);
    Eigen::VectorXcd spectrum;
    Eigen::VectorXd ifft_out;

    for (size_t f = 0; f < n_frames; ++f) {
        const size_t pos = f * hop_size;

        for (uint32_t k = 0; k < N; ++k) {
            const size_t idx = pos + k;
            frame(static_cast<Eigen::Index>(k)) = (idx < src.size()) ? src[idx] * win[k] : 0.0;
        }

        fft.fwd(spectrum, frame);

        std::vector<std::complex<double>> onesided(bins);
        for (uint32_t b = 0; b < bins; ++b)
            onesided[b] = spectrum(static_cast<Eigen::Index>(b));

        processor(onesided, f);

        Eigen::VectorXcd full = to_full_spectrum(onesided, N);
        fft.inv(ifft_out, full);

        for (uint32_t k = 0; k < N && pos + k < src.size(); ++k) {
            const double w = win[k];
            output[pos + k] += ifft_out(static_cast<Eigen::Index>(k)) * w;
            norm[pos + k] += w * w;
        }
    }

    for (size_t i = 0; i < src.size(); ++i) {
        if (norm[i] > 1e-10)
            output[i] /= norm[i];
    }

    return output;
}

std::vector<std::vector<std::complex<double>>> spectral_frames(
    std::span<const double> src,
    uint32_t window_size,
    uint32_t hop_size)
{
    check_frame(window_size, hop_size);
    std::vector<std::vector<std::complex<double>>> out;
    if (src.empty()) {
        return out;
    }
    const uint32_t N = window_size;
    const uint32_t bins = N / 2 + 1;
    const std::vector<double> win = make_hann(N);
    Eigen::FFT<double> fft;
    Eigen::VectorXd frame(N);
    Eigen::VectorXcd spectrum;
    for (size_t pos = 0; pos < src.size(); pos += hop_size) {
        for (uint32_t k = 0; k < N; ++k) {
            const size_t idx = pos + k;
            frame(static_cast<Eigen::Index>(k)) = idx < src.size() ? src[idx] * win[k] : 0.0;
        }
        fft.fwd(spectrum, frame);
        std::vector<std::complex<double>> onesided(bins);
        for (uint32_t b = 0; b < bins; ++b) {
            onesided[b] = spectrum(static_cast<Eigen::Index>(b));
        }
        out.push_back(std::move(onesided));
    }
    return out;
}

void accumulate_spectrum(
    std::span<double> output,
    std::span<double> norm,
    std::span<const std::complex<double>> spectrum,
    size_t position,
    double weight,
    uint32_t window_size)
{
    check_frame(window_size, 1);
    if (spectrum.size() != window_size / 2 + 1 || norm.size() != output.size()) {
        error<std::invalid_argument>(Journal::Component::Kinesis, Journal::Context::Runtime, std::source_location::current(),
            "accumulate_spectrum: {} bins for a window of {}, and {} norm values for {} samples", spectrum.size(), window_size, norm.size(), output.size());
    }
    if (position >= output.size()) {
        return;
    }
    const std::vector<double> win = make_hann(window_size);
    Eigen::FFT<double> fft;
    Eigen::VectorXd ifft_out;
    const Eigen::VectorXcd full = to_full_spectrum(std::vector<std::complex<double>>(spectrum.begin(), spectrum.end()), window_size);
    fft.inv(ifft_out, full);
    for (uint32_t k = 0; k < window_size && position + k < output.size(); ++k) {
        output[position + k] += weight * ifft_out(static_cast<Eigen::Index>(k)) * win[k];
        norm[position + k] += win[k] * win[k];
    }
}

void normalise_overlap(std::span<double> output, std::span<const double> norm)
{
    for (size_t i = 0; i < output.size() && i < norm.size(); ++i) {
        if (norm[i] > 1e-10) {
            output[i] /= norm[i];
        }
    }
}

// ============================================================================
// Spectral transforms
// ============================================================================

std::vector<double> spectral_filter(
    std::span<const double> src,
    double lo_hz,
    double hi_hz,
    double sample_rate,
    uint32_t window_size,
    uint32_t hop_size)
{
    const double bin_hz = sample_rate / static_cast<double>(window_size);

    return apply_spectral(src, window_size, hop_size,
        [lo_hz, hi_hz, bin_hz](std::vector<std::complex<double>>& spec, size_t) {
            for (size_t b = 0; b < spec.size(); ++b) {
                const double f = static_cast<double>(b) * bin_hz;
                if (f < lo_hz || f > hi_hz)
                    spec[b] = {};
            }
        });
}

std::vector<double> spectral_invert(
    std::span<const double> src,
    uint32_t window_size,
    uint32_t hop_size)
{
    return apply_spectral(src, window_size, hop_size,
        [](std::vector<std::complex<double>>& spec, size_t) {
            for (auto& bin : spec)
                bin = std::conj(bin);
        });
}

std::vector<double> harmonic_enhance(
    std::span<const double> src,
    double enhancement_factor,
    uint32_t window_size,
    uint32_t hop_size)
{
    const auto nyquist_bin = static_cast<double>((double)window_size / 2);

    return apply_spectral(src, window_size, hop_size,
        [enhancement_factor, nyquist_bin](std::vector<std::complex<double>>& spec, size_t) {
            for (size_t b = 1; b < spec.size(); ++b) {
                const double t = static_cast<double>(b) / nyquist_bin;
                spec[b] *= 1.0 + (enhancement_factor - 1.0) * t;
            }
        });
}

std::vector<double> spectral_gate(
    std::span<const double> src,
    double threshold_db,
    uint32_t window_size,
    uint32_t hop_size)
{
    const double lin = std::pow(10.0, threshold_db / 20.0);

    return apply_spectral(src, window_size, hop_size,
        [lin](std::vector<std::complex<double>>& spec, size_t) {
            for (auto& bin : spec) {
                if (std::abs(bin) < lin)
                    bin = {};
            }
        });
}

namespace {

    /** @brief 1 inside [low, high], falling to 0 over a raised cosine of width feather outside either end. */
    [[nodiscard]] double span_weight(double x, double low, double high, double feather) noexcept
    {
        const double distance = std::max({ low - x, x - high, 0.0 });
        if (distance <= 0.0) {
            return 1.0;
        }
        if (feather <= 0.0 || distance >= feather) {
            return 0.0;
        }
        return 0.5 * (1.0 + std::cos(k_pi * distance / feather));
    }

}

double selection_weight(const SpectralSelection& selection, double sample, double hz) noexcept
{
    return span_weight(sample, selection.first, selection.end, selection.feather_samples)
        * span_weight(hz, selection.low_hz, selection.high_hz, selection.feather_hz);
}

std::vector<double> selection_gains(
    const SpectralSelection& selection,
    double inside,
    double outside,
    double centre,
    double sample_rate,
    uint32_t window_size)
{
    const double bin_hz = sample_rate / static_cast<double>(window_size);
    const double in_time = span_weight(centre, selection.first, selection.end, selection.feather_samples);

    std::vector<double> gains(window_size);
    for (uint32_t k = 0; k < window_size; ++k) {
        const double hz = static_cast<double>(std::min(k, window_size - k)) * bin_hz;
        const double weight = in_time * span_weight(hz, selection.low_hz, selection.high_hz, selection.feather_hz);
        gains[k] = outside + (inside - outside) * weight;
    }
    return gains;
}

namespace {

    /** @brief Burg's coefficients a[0..order], a[0] = 1, of the model x[n] = -sum a[k] x[n-k]. */
    [[nodiscard]] std::vector<double> burg_coefficients(std::span<const double> x, size_t order)
    {
        std::vector<double> f(x.begin(), x.end());
        std::vector<double> b(x.begin(), x.end());
        std::vector<double> a(order + 1, 0.0);
        std::vector<double> previous;
        a[0] = 1.0;

        for (size_t m = 0; m < order; ++m) {
            double numerator = 0.0;
            double denominator = 0.0;
            for (size_t i = m + 1; i < x.size(); ++i) {
                numerator += f[i] * b[i - 1];
                denominator += f[i] * f[i] + b[i - 1] * b[i - 1];
            }
            const double k = denominator > 0.0 ? -2.0 * numerator / denominator : 0.0;

            previous = a;
            for (size_t j = 1; j <= m + 1; ++j) {
                a[j] = previous[j] + k * previous[m + 1 - j];
            }
            for (size_t i = x.size() - 1; i > m; --i) {
                const double forward = f[i];
                f[i] = forward + k * b[i - 1];
                b[i] = b[i - 1] + k * forward;
            }
        }
        return a;
    }

    /** @brief @p count samples that continue the end of @p x. */
    [[nodiscard]] std::vector<double> continue_forward(std::span<const double> x, size_t count, size_t order, size_t span)
    {
        const size_t fitted = std::min(x.size(), span);
        const auto tail = x.last(fitted);
        const size_t p = std::min(order, fitted / 3);

        std::vector<double> out(count, x.back());
        if (p == 0 || fitted < 4) {
            return out;
        }
        const auto a = burg_coefficients(tail, p);

        std::vector<double> history(tail.end() - static_cast<std::ptrdiff_t>(p), tail.end());
        history.reserve(p + count);
        for (size_t n = 0; n < count; ++n) {
            double next = 0.0;
            for (size_t k = 1; k <= p; ++k) {
                next -= a[k] * history[history.size() - k];
            }
            history.push_back(next);
            out[n] = next;
        }
        return out;
    }

}

std::vector<double> autoregressive_extension(std::span<const double> src, size_t pad, size_t order, size_t span)
{
    if (src.empty()) {
        return {};
    }
    const auto after = continue_forward(src, pad, order, span);
    const std::vector<double> reversed(src.rbegin(), src.rend());
    const auto before = continue_forward(reversed, pad, order, span);

    std::vector<double> out;
    out.reserve(src.size() + 2 * pad);
    out.insert(out.end(), before.rbegin(), before.rend());
    out.insert(out.end(), src.begin(), src.end());
    out.insert(out.end(), after.begin(), after.end());
    return out;
}

std::vector<double> select_gain(
    std::span<const double> src,
    const SpectralSelection& selection,
    double inside,
    double outside,
    double sample_rate,
    uint32_t window_size,
    uint32_t hop_size)
{
    if (src.empty()) {
        return {};
    }
    const auto padded = autoregressive_extension(src, window_size);
    const double lead = static_cast<double>(window_size) / 2.0 - static_cast<double>(window_size);
    const double last = static_cast<double>(src.size() - 1);

    const auto edited = apply_spectral(padded, window_size, hop_size,
        [&](std::vector<std::complex<double>>& spec, size_t frame) {
            const double centre = std::clamp(static_cast<double>(frame * hop_size) + lead, 0.0, last);
            const auto gains = selection_gains(selection, inside, outside, centre, sample_rate, window_size);
            for (size_t b = 0; b < spec.size(); ++b) {
                spec[b] *= gains[b];
            }
        });

    return { edited.begin() + window_size, edited.begin() + window_size + static_cast<std::ptrdiff_t>(src.size()) };
}

// ============================================================================
// Phase vocoder operations
// ============================================================================

std::vector<double> phase_vocoder_stretch(
    std::span<const double> src,
    double stretch_factor,
    uint32_t window_size,
    uint32_t analysis_hop)
{
    if (src.empty() || stretch_factor <= 0.0)
        return {};

    if (stretch_factor == 1.0)
        return { src.begin(), src.end() };

    const uint32_t N = window_size;
    const uint32_t Ha = analysis_hop;
    const auto Hs = static_cast<uint32_t>(std::round(Ha * stretch_factor));
    const uint32_t bins = N / 2 + 1;

    const std::vector<double> win = make_hann(N);

    const double omega_factor = k_tau * static_cast<double>(Ha) / static_cast<double>(N);

    const size_t n_frames = (src.size() >= N)
        ? (src.size() - N) / Ha + 1
        : 1;

    const size_t out_len = static_cast<size_t>(static_cast<double>(src.size()) * stretch_factor) + N;

    std::vector<double> output(out_len, 0.0);
    std::vector<double> norm(out_len, 0.0);

    std::vector<double> phase_accum(bins, 0.0);
    std::vector<double> prev_phase(bins, 0.0);

    Eigen::FFT<double> fft;
    Eigen::VectorXd frame(N);
    Eigen::VectorXcd spectrum;
    Eigen::VectorXd ifft_out;

    for (size_t f = 0; f < n_frames; ++f) {
        const size_t src_pos = f * Ha;

        for (uint32_t k = 0; k < N; ++k) {
            const size_t idx = src_pos + k;
            frame(static_cast<Eigen::Index>(k)) = (idx < src.size()) ? src[idx] * win[k] : 0.0;
        }

        fft.fwd(spectrum, frame);

        std::vector<std::complex<double>> synth(bins);
        for (uint32_t b = 0; b < bins; ++b) {
            synth[b] = advance_bin(spectrum(static_cast<Eigen::Index>(b)), f == 0,
                omega_factor * static_cast<double>(b), Ha, Hs, phase_accum[b], prev_phase[b]);
        }

        Eigen::VectorXcd full = to_full_spectrum(synth, N);
        fft.inv(ifft_out, full);

        const size_t out_pos = f * Hs;
        for (uint32_t k = 0; k < N && out_pos + k < out_len; ++k) {
            const double w = win[k];
            output[out_pos + k] += ifft_out(static_cast<Eigen::Index>(k)) * w;
            norm[out_pos + k] += w * w;
        }
    }

    for (size_t i = 0; i < out_len; ++i) {
        if (norm[i] > 1e-10)
            output[i] /= norm[i];
    }

    output.resize(
        static_cast<size_t>(static_cast<double>(src.size()) * stretch_factor));

    return output;
}

void phase_vocoder_rephase(
    std::span<double> frames,
    uint32_t window_size,
    uint32_t analysis_hop,
    uint32_t synthesis_hop)
{
    if (window_size < 2 || analysis_hop == 0)
        return;

    const uint32_t N = window_size;
    const uint32_t bins = N / 2 + 1;
    const size_t width = static_cast<size_t>(N) * 2;
    const double omega_factor = k_tau * static_cast<double>(analysis_hop) / static_cast<double>(N);

    std::vector<double> phase_accum(bins, 0.0);
    std::vector<double> prev_phase(bins, 0.0);

    for (size_t f = 0; f < frames.size() / width; ++f) {
        const std::span<double> frame = frames.subspan(f * width, width);
        for (uint32_t b = 0; b < bins; ++b) {
            const bool real_bin = b == 0 || 2 * b == N;
            const std::complex<double> bin { frame[2 * b], real_bin ? 0.0 : frame[2 * b + 1] };
            const auto synth = advance_bin(bin, f == 0, omega_factor * static_cast<double>(b),
                analysis_hop, synthesis_hop, phase_accum[b], prev_phase[b]);

            frame[2 * b] = synth.real();
            frame[2 * b + 1] = synth.imag();
            if (!real_bin) {
                frame[2 * (N - b)] = synth.real();
                frame[2 * (N - b) + 1] = -synth.imag();
            }
        }
    }
}

std::vector<double> pitch_shift(
    std::span<const double> src,
    double pitch_ratio,
    uint32_t window_size,
    uint32_t analysis_hop)
{
    if (src.empty() || pitch_ratio == 1.0)
        return { src.begin(), src.end() };

    std::vector<double> stretched = phase_vocoder_stretch(src, pitch_ratio, window_size, analysis_hop);

    if (stretched.empty())
        return {};

    const size_t out_n = src.size();
    std::vector<double> out(out_n);
    const size_t in_n = stretched.size();
    const double step = static_cast<double>(in_n - 1) / static_cast<double>(out_n - 1);

    for (size_t i = 0; i < out_n; ++i) {
        const double pos = static_cast<double>(i) * step;
        const auto idx = static_cast<size_t>(pos);
        const size_t idx1 = std::min(idx + 1, in_n - 1);
        const double frac = pos - static_cast<double>(idx);
        out[i] = stretched[idx] + frac * (stretched[idx1] - stretched[idx]);
    }

    return out;
}

std::vector<double> frequency_shift_gains(
    double shift_hz,
    double sample_rate,
    uint32_t window_size)
{
    const double bin_hz = sample_rate / static_cast<double>(window_size);
    std::vector<double> gains(window_size, 0.0);
    for (uint32_t k = 0; k < window_size; ++k) {
        const double moved = static_cast<double>(std::min(k, window_size - k)) * bin_hz + shift_hz;
        if (moved >= 0.0 && moved <= sample_rate / 2.0)
            gains[k] = 1.0;
    }
    return gains;
}

std::vector<double> rotate_analytic(
    std::span<const double> real,
    std::span<const double> hilbert,
    double shift_hz,
    double sample_rate)
{
    const size_t count = std::min(real.size(), hilbert.size());
    const double step = shift_hz / sample_rate;
    std::vector<double> out(count);
    for (size_t n = 0; n < count; ++n) {
        const double turns = step * static_cast<double>(n);
        const double angle = k_tau * (turns - std::floor(turns));
        out[n] = real[n] * std::cos(angle) - hilbert[n] * std::sin(angle);
    }
    return out;
}

std::vector<double> frequency_shift(
    std::span<const double> src,
    double shift_hz,
    double sample_rate,
    uint32_t window_size,
    uint32_t hop_size)
{
    const auto gains = frequency_shift_gains(shift_hz, sample_rate, window_size);

    const auto real = apply_spectral(src, window_size, hop_size,
        [&gains](std::vector<std::complex<double>>& spec, size_t) {
            for (size_t b = 0; b < spec.size(); ++b)
                spec[b] *= gains[b];
        });

    const auto hilbert = apply_spectral(src, window_size, hop_size,
        [&gains](std::vector<std::complex<double>>& spec, size_t) {
            for (size_t b = 1; b + 1 < spec.size(); ++b)
                spec[b] = std::complex<double> { spec[b].imag(), -spec[b].real() } * gains[b];
            spec.front() = {};
            spec.back() = {};
        });

    return rotate_analytic(real, hilbert, shift_hz, sample_rate);
}

std::vector<double> frequency_scale(
    std::span<const double> src,
    std::span<const double> ratios,
    uint32_t window_size,
    uint32_t hop_size)
{
    if (src.empty() || window_size < 2 || hop_size == 0) {
        return { src.begin(), src.end() };
    }
    const uint32_t N = window_size;
    const uint32_t bins = N / 2 + 1;
    const auto padded = autoregressive_extension(src, N);
    const double lead = static_cast<double>(N) / 2.0 - static_cast<double>(N);
    const double last = static_cast<double>(src.size() - 1);
    const double omega = k_tau * static_cast<double>(hop_size) / static_cast<double>(N);

    const auto ratio_at = [&](double sample) {
        if (ratios.empty()) {
            return 1.0;
        }
        const auto index = std::min(static_cast<size_t>(std::llround(sample)), ratios.size() - 1);
        return ratios[index];
    };

    std::vector<double> previous(bins, 0.0);
    std::vector<double> accumulated(bins, 0.0);
    std::vector<double> magnitude(bins);
    std::vector<double> frequency(bins);
    std::vector<double> moved(bins);
    std::vector<double> moved_frequency(bins);
    std::vector<double> strongest(bins);
    bool first = true;

    const auto edited = apply_spectral(padded, N, hop_size,
        [&](std::vector<std::complex<double>>& spec, size_t frame) {
            for (uint32_t b = 0; b < bins; ++b) {
                const double phase = std::arg(spec[b]);
                const double centre = omega * static_cast<double>(b);
                magnitude[b] = std::abs(spec[b]);
                frequency[b] = first ? centre : centre + wrap_phase(phase - previous[b] - centre);
                previous[b] = phase;
            }

            const double ratio = ratio_at(std::clamp(static_cast<double>(frame * hop_size) + lead, 0.0, last));
            if (!(ratio > 0.0) || !std::isfinite(ratio) || ratio == 1.0) {
                for (uint32_t b = 0; b < bins; ++b) {
                    accumulated[b] = previous[b];
                }
                first = false;
                return;
            }

            std::ranges::fill(moved, 0.0);
            std::ranges::fill(moved_frequency, 0.0);
            std::ranges::fill(strongest, 0.0);
            for (uint32_t b = 0; b < bins; ++b) {
                const auto j = static_cast<size_t>(std::llround(static_cast<double>(b) * ratio));
                if (j >= bins) {
                    continue;
                }
                moved[j] += magnitude[b];
                if (magnitude[b] > strongest[j]) {
                    strongest[j] = magnitude[b];
                    moved_frequency[j] = frequency[b] * ratio;
                }
            }

            for (uint32_t j = 0; j < bins; ++j) {
                if (first) {
                    accumulated[j] = previous[j];
                } else {
                    accumulated[j] += strongest[j] > 0.0 ? moved_frequency[j] : omega * static_cast<double>(j);
                }
                spec[j] = (j == 0 || j + 1 == bins)
                    ? std::complex<double> { moved[j] * std::cos(accumulated[j]), 0.0 }
                    : std::polar(moved[j], accumulated[j]);
            }
            first = false;
        });

    return { edited.begin() + N, edited.begin() + N + static_cast<std::ptrdiff_t>(src.size()) };
}

std::pair<std::vector<double>, std::vector<double>> pitch_scaled_split(
    std::span<const double> src,
    std::span<const double> period_at,
    uint32_t periods,
    uint32_t hop_size)
{
    const size_t size = src.size();
    std::vector<double> periodic(size, 0.0);
    std::vector<double> aperiodic(src.begin(), src.end());
    if (size == 0 || period_at.empty() || hop_size == 0) {
        return { periodic, aperiodic };
    }
    const uint32_t least = std::max(periods, 2U);
    const auto reach = static_cast<double>(2 * hop_size);

    std::vector<double> summed_periodic(size, 0.0);
    std::vector<double> summed_signal(size, 0.0);
    std::vector<double> summed_taper(size, 0.0);

    Eigen::FFT<double> fft;
    Eigen::VectorXd frame;
    Eigen::VectorXcd spectrum;
    Eigen::VectorXcd harmonic;
    Eigen::VectorXd restored;
    std::vector<double> taper;
    std::vector<double> voiced;

    for (size_t centre = 0; centre < size; centre += hop_size) {
        const double tau = period_at[std::min(centre, period_at.size() - 1)];
        const bool pitched = std::isfinite(tau) && tau >= 2.0;
        const double spanned = pitched
            ? std::max(static_cast<double>(least), std::ceil(reach / tau)) * tau
            : reach * 2.0;
        const auto n = static_cast<size_t>(std::max(2.0, std::round(spanned)));
        const auto first = static_cast<std::ptrdiff_t>(centre) - static_cast<std::ptrdiff_t>(n / 2);

        if (taper.size() != n) {
            taper.resize(n);
            for (size_t k = 0; k < n; ++k) {
                taper[k] = 0.5 * (1.0 - std::cos(k_tau * static_cast<double>(k) / static_cast<double>(n)));
            }
        }
        frame.resize(static_cast<Eigen::Index>(n));
        const auto lead = static_cast<size_t>(std::clamp<std::ptrdiff_t>(-first, 0, static_cast<std::ptrdiff_t>(n)));
        const auto tail = static_cast<size_t>(std::clamp<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(size) - first, 0, static_cast<std::ptrdiff_t>(n)));
        double* framed = frame.data();
        for (size_t k = 0; k < lead; ++k) {
            framed[k] = 0.0;
        }
        for (size_t k = lead; k < tail; ++k) {
            framed[k] = src[static_cast<size_t>(first + static_cast<std::ptrdiff_t>(k))] * taper[k];
        }
        for (size_t k = std::max(tail, lead); k < n; ++k) {
            framed[k] = 0.0;
        }

        voiced.assign(n, 0.0);
        if (pitched) {
            fft.fwd(spectrum, frame);
            harmonic = Eigen::VectorXcd::Zero(static_cast<Eigen::Index>(n));
            const double per_harmonic = static_cast<double>(n) / tau;
            for (size_t h = 1;; ++h) {
                const auto k = static_cast<size_t>(std::llround(static_cast<double>(h) * per_harmonic));
                if (k == 0 || 2 * k > n) {
                    break;
                }
                harmonic(static_cast<Eigen::Index>(k)) = 2.0 * spectrum(static_cast<Eigen::Index>(k));
                harmonic(static_cast<Eigen::Index>((n - k) % n)) = 2.0 * spectrum(static_cast<Eigen::Index>((n - k) % n));
            }
            fft.inv(restored, harmonic);
            for (size_t k = 0; k < n; ++k) {
                voiced[k] = restored(static_cast<Eigen::Index>(k)) * taper[k];
            }
        }

        for (size_t k = lead; k < tail; ++k) {
            const auto i = static_cast<size_t>(first + static_cast<std::ptrdiff_t>(k));
            summed_periodic[i] += voiced[k];
            summed_signal[i] += framed[k];
            summed_taper[i] += taper[k];
        }
    }

    for (size_t i = 0; i < size; ++i) {
        if (summed_taper[i] > 1e-12) {
            periodic[i] = summed_periodic[i] / summed_taper[i];
            aperiodic[i] = summed_signal[i] / summed_taper[i] - periodic[i];
        }
    }
    return { periodic, aperiodic };
}

std::vector<double> spectral_projection(
    std::span<const double> src,
    uint32_t window_size,
    uint32_t hop_size,
    std::span<const double> weights,
    std::span<const double> taper)
{
    const size_t bins = static_cast<size_t>(window_size) / 2 + 1;
    if (window_size < 2 || hop_size == 0 || weights.empty() || weights.size() % bins != 0
        || (!taper.empty() && taper.size() != window_size)) {
        return {};
    }

    const size_t rows = weights.size() / bins;
    const size_t frames = src.size() < window_size ? 0 : (src.size() - window_size) / hop_size + 1;
    std::vector<double> out(frames * rows, 0.0);

    std::vector<size_t> indices(frames);
    std::iota(indices.begin(), indices.end(), size_t { 0 });

    std::for_each(std::execution::par_unseq, indices.begin(), indices.end(),
        [&](size_t frame) {
            const size_t start = frame * hop_size;
            Eigen::VectorXd buffer = Eigen::VectorXd::Zero(static_cast<Eigen::Index>(window_size));
            for (size_t j = 0; j < window_size; ++j) {
                buffer(static_cast<Eigen::Index>(j)) = src[start + j] * (taper.empty() ? 1.0 : taper[j]);
            }

            Eigen::FFT<double> fft;
            Eigen::VectorXcd spectrum;
            fft.fwd(spectrum, buffer);

            std::vector<double> power(bins);
            for (size_t k = 0; k < bins; ++k) {
                power[k] = std::norm(spectrum(static_cast<Eigen::Index>(k)));
            }

            for (size_t r = 0; r < rows; ++r) {
                double sum = 0.0;
                for (size_t k = 0; k < bins; ++k) {
                    sum += weights[r * bins + k] * power[k];
                }
                out[frame * rows + r] = sum;
            }
        });

    return out;
}

} // namespace MayaFlux::Kinesis::Discrete
