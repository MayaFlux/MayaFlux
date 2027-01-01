#include "ConvolutionChain.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include "ComplexMultiplyAccumulate.hpp"
#include "FftContext.hpp"
#include "StockhamFft.hpp"

namespace MayaFlux::Yantra {

namespace {

    constexpr auto k_word = GpuBufferBinding::ElementType::VEC2_U32;
    constexpr uint32_t k_workgroup = 256;
    constexpr size_t k_smallest = 256;

    /** The next power of two from signal plus kernel, refused past the largest transform. */
    size_t require_points(size_t signal, size_t kernel)
    {
        const size_t points = ConvolutionChain::points_for(signal, kernel);
        if (points > ConvolutionChain::max_points) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "ConvolutionChain: {} and {} samples need {} points, the largest is {}",
                signal, kernel, points, ConvolutionChain::max_points);
        }
        return points;
    }

}

/**
 * One context records every step over its own shared buffers, reached by device address. Signal and Kernel hold
 * the two operands and then their spectra, or the matching scratch buffer does; Product holds the product and
 * then the inverse.
 */
struct ConvolutionChain::Contexts {
    enum Buffer : uint32_t {
        Signal,
        SignalScratch,
        Kernel,
        KernelScratch,
        Product,
        ProductScratch,
        Twiddle,
        Untwiddle
    };

    GpuComputeConfig pass;
    GpuComputeConfig multiply;
    std::shared_ptr<GpuDispatchRecorder> recording;
    std::unique_ptr<WordPairExecutionContext> context;
    size_t twiddled { 0 };

    Contexts()
        : pass(config_from_spec(stockham_pass_spec(k_workgroup)))
        , multiply(config_from_spec(complex_multiply_accumulate_spec(k_workgroup, true)))
        , recording(std::make_shared<GpuDispatchRecorder>(true))
        , context(std::make_unique<WordPairExecutionContext>(
              pass, std::vector<GpuBufferBinding> {}, false, "ConvolutionChain", recording->compute_isolated()))
    {
        context->set_recording(recording);
        if (!context->ensure_gpu_ready()) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "ConvolutionChain needs a graphics device and none is available");
        }
    }

    [[nodiscard]] uint64_t address(Buffer buffer) const
    {
        return context->shared_buffer_address(0, buffer);
    }

    void upload(Buffer buffer, std::span<const double> values)
    {
        context->ensure_shared_buffer(0, buffer, values.size(), k_word);
        const auto words = OperationHelper::encode_word_pairs(values, 0, false, false);
        context->upload_shared_raw(0, buffer, words.data(), words.size());
    }

    /** Size every buffer for points and upload the twiddle factors when the size changes. */
    void prepare(size_t points)
    {
        for (const Buffer buffer : { Signal, SignalScratch, Kernel, KernelScratch, Product, ProductScratch }) {
            context->ensure_shared_buffer(0, buffer, points * 2, k_word);
        }
        if (twiddled != points) {
            upload(Twiddle, FftContext::twiddles(static_cast<uint32_t>(points), false));
            upload(Untwiddle, FftContext::twiddles(static_cast<uint32_t>(points), true));
            twiddled = points;
        }
    }

    /** Upload real samples padded to points and give the stages that transform them. */
    [[nodiscard]] std::vector<DependencyStage> load(std::span<const double> samples, size_t points, Buffer values, Buffer scratch)
    {
        std::vector<double> interleaved(points * 2, 0.0);
        for (size_t i = 0; i < samples.size(); ++i) {
            interleaved[2 * i] = samples[i];
        }
        upload(values, interleaved);
        return stockham_stages(pass, points, address(values), address(scratch), address(Twiddle), k_workgroup);
    }

    /** Transform samples, giving the buffer the spectrum is in. */
    Buffer transform(std::span<const double> samples, size_t points, Buffer values, Buffer scratch)
    {
        context->record_stages(load(samples, points, values, scratch));
        return stockham_ends_in_scratch(points) ? scratch : values;
    }

    /** Transform signal and kernel at the same time, pass beside pass, giving the buffers their spectra are in. */
    std::pair<Buffer, Buffer> transform_both(std::span<const double> signal, std::span<const double> kernel, size_t points)
    {
        auto of_signal = load(signal, points, Signal, SignalScratch);
        auto of_kernel = load(kernel, points, Kernel, KernelScratch);
        std::vector<DependencyStage> stages;
        stages.reserve(of_signal.size() + of_kernel.size());
        for (size_t i = 0; i < of_signal.size(); ++i) {
            stages.push_back(std::move(of_signal[i]));
            stages.push_back(std::move(of_kernel[i]));
            stages.back().concurrent = true;
        }
        context->record_stages(stages);
        return stockham_ends_in_scratch(points) ? std::pair { SignalScratch, KernelScratch } : std::pair { Signal, Kernel };
    }

    /** Multiply two spectra, invert and give the first count real parts over points. */
    std::vector<double> finish(Buffer signal, Buffer kernel, bool conjugate, size_t points, size_t count)
    {
        const ComplexSumGeometry geometry {
            .width = static_cast<uint32_t>(points),
            .rows = 1,
            .terms = 1,
            .a = {},
            .b = {},
            .conjugate = conjugate,
        };
        std::vector<DependencyStage> stages { complex_multiply_accumulate_stage(
            multiply, geometry, address(signal), address(kernel), address(Product), k_workgroup) };
        for (auto& stage : stockham_stages(
                 pass, points, address(Product), address(ProductScratch), address(Untwiddle), k_workgroup)) {
            stages.push_back(std::move(stage));
        }
        context->record_stages(stages);

        const auto words = context->download_words(
            stockham_ends_in_scratch(points) ? ProductScratch : Product, count * 2);
        std::vector<double> out(count);
        for (size_t i = 0; i < count; ++i) {
            out[i] = words[2 * i] / static_cast<double>(points);
        }
        return out;
    }
};

ConvolutionChain::ConvolutionChain() = default;
ConvolutionChain::~ConvolutionChain() = default;

ConvolutionChain::Contexts& ConvolutionChain::contexts()
{
    if (!m_contexts) {
        m_contexts = std::make_unique<Contexts>();
    }
    return *m_contexts;
}

size_t ConvolutionChain::points_for(size_t signal, size_t kernel)
{
    return std::bit_ceil(std::max(k_smallest, signal + kernel - 1));
}

std::vector<double> ConvolutionChain::convolve(std::span<const double> src, std::span<const double> ir)
{
    if (ir.size() == 1) {
        std::vector<double> out(src.begin(), src.end());
        for (double& sample : out) {
            sample *= ir[0];
        }
        return out;
    }
    if (src.empty() || ir.empty()) {
        return std::vector<double>(src.size(), 0.0);
    }
    const size_t points = require_points(src.size(), ir.size());
    auto& c = contexts();
    c.prepare(points);

    const auto [signal, kernel] = c.transform_both(src, ir, points);
    return c.finish(signal, kernel, false, points, src.size());
}

std::vector<double> ConvolutionChain::cross_correlate(
    std::span<const double> src, std::span<const double> tmpl, bool normalize)
{
    if (src.empty() || tmpl.empty()) {
        return std::vector<double>(src.size(), 0.0);
    }
    const size_t points = require_points(src.size(), tmpl.size());
    auto& c = contexts();
    c.prepare(points);

    const auto [signal, kernel] = c.transform_both(src, tmpl, points);
    auto out = c.finish(signal, kernel, true, points, src.size());

    if (normalize) {
        const auto [low, high] = std::ranges::minmax_element(out);
        const double peak = std::max(std::abs(*low), std::abs(*high));
        if (peak > 0.0) {
            for (double& sample : out) {
                sample /= peak;
            }
        }
    }
    return out;
}

std::vector<double> ConvolutionChain::deconvolve(
    std::span<const double> src, std::span<const double> ir, double regularization)
{
    if (src.empty() || ir.empty()) {
        return std::vector<double>(src.size(), 0.0);
    }
    const size_t points = require_points(src.size(), ir.size());
    auto& c = contexts();
    c.prepare(points);

    const auto kernel = c.transform(ir, points, Contexts::Kernel, Contexts::KernelScratch);
    auto spectrum = c.context->download_words(kernel, points * 2);
    for (size_t k = 0; k < points; ++k) {
        const double re = spectrum[2 * k];
        const double im = spectrum[2 * k + 1];
        const double power = re * re + im * im;
        const bool kept = !(power < regularization);
        spectrum[2 * k] = kept ? re / (power + regularization) : 0.0;
        spectrum[2 * k + 1] = kept ? -im / (power + regularization) : 0.0;
    }
    c.upload(kernel, spectrum);

    const auto signal = c.transform(src, points, Contexts::Signal, Contexts::SignalScratch);
    return c.finish(signal, kernel, false, points, src.size());
}

std::vector<double> ConvolutionChain::auto_correlate(std::span<const double> src, bool normalize)
{
    if (src.empty()) {
        return {};
    }
    const size_t points = require_points(src.size(), src.size());
    auto& c = contexts();
    c.prepare(points);

    const auto signal = c.transform(src, points, Contexts::Signal, Contexts::SignalScratch);
    auto out = c.finish(signal, signal, true, points, src.size());

    if (normalize) {
        const double peak = *std::ranges::max_element(out);
        if (peak > 0.0) {
            for (double& sample : out) {
                sample /= peak;
            }
        }
    }
    return out;
}

} // namespace MayaFlux::Yantra
