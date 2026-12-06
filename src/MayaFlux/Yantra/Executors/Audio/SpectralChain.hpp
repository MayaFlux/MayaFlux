#pragma once

/**
 * @file SpectralChain.hpp
 * @brief The windowed transform, edit and resynthesis of Kinesis::Discrete::apply_spectral, on the GPU.
 */

namespace MayaFlux::Yantra {

/**
 * @class SpectralChain
 * @brief Transforms a signal in Hann windows, edits the spectra and overlap adds them, in doubles on word pairs.
 *
 * Each call gives what its Kinesis::Discrete counterpart gives for the same
 * arguments, to rounding, with no fp64 on the device. Spectra stay on the
 * device except for the phase step of stretch, which runs on the host. A signal
 * of any length is taken in batches that give the same samples as one pass.
 *
 * Contexts are made on the first call that needs them, so a chain can be
 * constructed before any device. Blocking.
 */
class MAYAFLUX_API SpectralChain {
public:
    /** @brief Largest transform. */
    static constexpr uint32_t max_points = 2048;

    /** @param points Samples per window, a power of two from 2 to max_points. */
    explicit SpectralChain(uint32_t points);
    ~SpectralChain();

    SpectralChain(const SpectralChain&) = delete;
    SpectralChain& operator=(const SpectralChain&) = delete;
    SpectralChain(SpectralChain&&) = delete;
    SpectralChain& operator=(SpectralChain&&) = delete;

    [[nodiscard]] uint32_t points() const noexcept { return m_points; }

    /**
     * @brief Multiply every bin of every window by a real gain.
     *
     * @param signal Input samples.
     * @param hop Samples between windows, at least 1.
     * @param gains points() values, one per bin of the full transform. A real
     *              result needs gains[k] equal to gains[points() - k].
     * @return As many samples as signal.
     * @throws std::invalid_argument when hop is 0 or gains has another size.
     */
    [[nodiscard]] std::vector<double> apply_gains(
        std::span<const double> signal, uint32_t hop, std::span<const double> gains);

    /**
     * @brief Multiply every bin of each window by a real gain of that window.
     *
     * @param signal Input samples.
     * @param hop Samples between windows, at least 1.
     * @param rows Called for windows [first, first + count) in the order of the signal's
     *             analysis, as many times as the batches the device takes. It gives
     *             count * points() gains, window by window, each window as apply_gains
     *             takes its gains. Only the windows of one batch are held at a time.
     * @return As many samples as signal.
     * @throws std::invalid_argument when hop is 0 or rows gives another number of gains.
     */
    [[nodiscard]] std::vector<double> apply_gain_rows(
        std::span<const double> signal, uint32_t hop,
        const std::function<std::vector<double>(size_t first, size_t count)>& rows);

    /**
     * @brief Multiply every bin of every window by a complex value.
     *
     * @param signal Input samples.
     * @param hop Samples between windows, at least 1.
     * @param response points() interleaved re, im values, one per bin of the
     *                 full transform. A real result needs the value at
     *                 points() - k to be the conjugate of the one at k.
     * @return As many samples as signal.
     * @throws std::invalid_argument when hop is 0 or response has another size.
     */
    [[nodiscard]] std::vector<double> apply_response(
        std::span<const double> signal, uint32_t hop, std::span<const double> response);

    /**
     * @brief Conjugate every bin of every window, as spectral_invert does.
     *
     * @param signal Input samples.
     * @param hop Samples between windows, at least 1.
     * @return As many samples as signal.
     * @throws std::invalid_argument when hop is 0.
     */
    [[nodiscard]] std::vector<double> invert(std::span<const double> signal, uint32_t hop);

    /**
     * @brief Zero every bin whose squared magnitude is below a threshold, as spectral_gate does.
     *
     * @param signal Input samples.
     * @param hop Samples between windows, at least 1.
     * @param power Squared magnitude a bin must reach to be kept.
     * @return As many samples as signal.
     * @throws std::invalid_argument when hop is 0.
     */
    [[nodiscard]] std::vector<double> gate(std::span<const double> signal, uint32_t hop, double power);

    /**
     * @brief Time stretch by phase vocoder, as phase_vocoder_stretch does.
     *
     * The transforms of the whole signal are held on the host for the phase step.
     *
     * @param signal Input samples.
     * @param hop Analysis hop, at least 1.
     * @param factor Output length over input length. 1 returns a copy.
     * @return signal.size() * factor samples, empty when factor is not positive.
     * @throws std::invalid_argument when hop is 0 or hop * factor rounds to 0.
     */
    [[nodiscard]] std::vector<double> stretch(std::span<const double> signal, uint32_t hop, double factor);

private:
    struct Contexts;

    /** @brief The contexts, made on first use. */
    [[nodiscard]] Contexts& contexts();

    uint32_t m_points;
    std::unique_ptr<Contexts> m_contexts;
};

} // namespace MayaFlux::Yantra
