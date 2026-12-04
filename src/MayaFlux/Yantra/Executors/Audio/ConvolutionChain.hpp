#pragma once

/**
 * @file ConvolutionChain.hpp
 * @brief Convolution, correlation and deconvolution of whole signals on the GPU.
 */

namespace MayaFlux::Yantra {

/**
 * @class ConvolutionChain
 * @brief One FFT over a signal and a kernel, a product of the spectra and the inverse, in doubles on word pairs.
 *
 * Each call gives what its Kinesis::Discrete counterpart gives for the same
 * arguments, to rounding, with no fp64 on the device. The transform has the
 * same size as the CPU one: the next power of two from signal plus kernel,
 * at least 256. Deconvolution computes its regularised inverse of the kernel
 * spectrum on the host, and normalisation is done there too.
 *
 * The context is made on the first call that needs it, so a chain can be
 * constructed before any device. Blocking.
 */
class MAYAFLUX_API ConvolutionChain {
public:
    /** @brief Largest transform. */
    static constexpr size_t max_points = size_t { 1 } << 22;

    ConvolutionChain();
    ~ConvolutionChain();

    ConvolutionChain(const ConvolutionChain&) = delete;
    ConvolutionChain& operator=(const ConvolutionChain&) = delete;
    ConvolutionChain(ConvolutionChain&&) = delete;
    ConvolutionChain& operator=(ConvolutionChain&&) = delete;

    /** @brief The transform a signal and kernel of these lengths take. */
    [[nodiscard]] static size_t points_for(size_t signal, size_t kernel);

    /**
     * @brief As Kinesis::Discrete::convolve.
     * @return As many samples as src, zeros when ir is empty.
     * @throws std::invalid_argument when the transform would exceed max_points.
     */
    [[nodiscard]] std::vector<double> convolve(std::span<const double> src, std::span<const double> ir);

    /**
     * @brief As Kinesis::Discrete::cross_correlate.
     * @return As many samples as src, zeros when tmpl is empty.
     * @throws std::invalid_argument when the transform would exceed max_points.
     */
    [[nodiscard]] std::vector<double> cross_correlate(
        std::span<const double> src, std::span<const double> tmpl, bool normalize);

    /**
     * @brief As Kinesis::Discrete::deconvolve.
     * @return As many samples as src, zeros when ir is empty.
     * @throws std::invalid_argument when the transform would exceed max_points.
     */
    [[nodiscard]] std::vector<double> deconvolve(
        std::span<const double> src, std::span<const double> ir, double regularization);

    /**
     * @brief As Kinesis::Discrete::auto_correlate.
     * @return As many samples as src.
     * @throws std::invalid_argument when the transform would exceed max_points.
     */
    [[nodiscard]] std::vector<double> auto_correlate(std::span<const double> src, bool normalize);

private:
    struct Contexts;

    /** @brief The context and its pipelines, made on first use. */
    [[nodiscard]] Contexts& contexts();

    std::unique_ptr<Contexts> m_contexts;
};

} // namespace MayaFlux::Yantra
