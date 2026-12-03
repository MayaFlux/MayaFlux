#pragma once

#include "MayaFlux/Portal/Graphics/ShaderSpec.hpp"

/**
 * @file WindowPasses.hpp
 * @brief Per window measures of a signal on the GPU, in doubles on word pairs.
 */

namespace MayaFlux::Yantra {

/**
 * @class WindowPasses
 * @brief One value per window of a signal: a reduction, a count of sign changes or a weighted power spectrum.
 *
 * Window w covers window samples from w * hop. The word pair kernels reach the
 * buffers by device address, so every pass shares one context, and a signal of
 * any length is taken in chunks. A pipeline is made on the first pass that
 * needs it, so an instance can be constructed before any device. Blocking.
 */
class MAYAFLUX_API WindowPasses {
public:
    /** @brief Largest transform of power_sums. */
    static constexpr uint32_t max_points = 2048;

    WindowPasses();
    ~WindowPasses();

    WindowPasses(const WindowPasses&) = delete;
    WindowPasses& operator=(const WindowPasses&) = delete;
    WindowPasses(WindowPasses&&) = delete;
    WindowPasses& operator=(WindowPasses&&) = delete;

    /**
     * @brief Combine the mapped samples of every window.
     * @param signal Samples; every window must lie inside it.
     * @param window Samples per window, at least 1.
     * @param hop Samples between windows, at least 1.
     * @param combine Sum, Max or Min.
     * @param map Applied to each sample before the combine.
     * @return One value per whole window.
     * @throws std::invalid_argument when window or hop is 0.
     */
    [[nodiscard]] std::vector<double> reduce(std::span<const double> signal, uint32_t window, uint32_t hop,
        Portal::Graphics::KernelOp combine, Portal::Graphics::ReductionMap map);

    /**
     * @brief The neighbouring pairs of every window of which exactly one is non-negative.
     * @return One count per whole window.
     * @throws std::invalid_argument when window or hop is 0.
     */
    [[nodiscard]] std::vector<double> sign_changes(std::span<const double> signal, uint32_t window, uint32_t hop);

    /**
     * @brief A weighted sum of the power spectrum of every window, tapered by Kinesis::Discrete::hann.
     * @param weights One weight per bin from 0 to window / 2.
     * @return One value per whole window.
     * @throws std::invalid_argument when window is not a power of two from 2 to max_points, hop is 0 or
     *         weights has another size.
     */
    [[nodiscard]] std::vector<double> power_sums(std::span<const double> signal, uint32_t window, uint32_t hop,
        std::span<const double> weights);

    /**
     * @brief The half-wave-rectified rise of the magnitude spectrum from each window to the next.
     *
     * Every bin of the full transform counts, windows tapered by
     * Kinesis::Discrete::hann, as the flux of onset_positions does.
     *
     * @return One value per pair of successive whole windows.
     * @throws std::invalid_argument when window is not a power of two from 2 to max_points or hop is 0.
     */
    [[nodiscard]] std::vector<double> spectral_flux(std::span<const double> signal, uint32_t window, uint32_t hop);

private:
    struct Contexts;

    /** @brief The context and its pipelines, made on first use. */
    [[nodiscard]] Contexts& contexts();

    std::unique_ptr<Contexts> m_contexts;
};

} // namespace MayaFlux::Yantra
