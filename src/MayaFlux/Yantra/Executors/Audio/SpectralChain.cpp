#include "SpectralChain.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kinesis/Discrete/Spectral.hpp"
#include "MayaFlux/Kinesis/Discrete/Taper.hpp"

#include "ComplexMultiplyAccumulate.hpp"
#include "FftContext.hpp"
#include "OverlapAdd.hpp"
#include "WordPairMap.hpp"

namespace MayaFlux::Yantra {

namespace {

    using Portal::Graphics::SpectrumOutput;
    using Portal::Graphics::WordPairOp;

    constexpr auto k_word = GpuBufferBinding::ElementType::VEC2_U32;
    constexpr size_t k_batch_words = size_t { 1 } << 20;
    constexpr size_t k_batch_samples = size_t { 1 } << 22;
    constexpr size_t k_batch_headroom = 256;
    constexpr size_t k_batch_limit = 4096;
    constexpr uint32_t k_workgroup = 256;

    /** Frames one batch holds, the ones it repeats from the batch before included. */
    size_t batch_frames(uint32_t points, uint32_t hop, size_t lead)
    {
        const size_t wanted = std::min({ k_batch_words / (static_cast<size_t>(points) * 2), k_batch_samples / hop, k_batch_limit });
        return std::max(wanted, lead + (lead > 0 ? k_batch_headroom : 1));
    }

    /** Frames of the analysis of a signal: whole windows, or one padded window of a shorter signal. */
    size_t analysis_frames(size_t samples, uint32_t points, uint32_t hop)
    {
        return samples >= points ? (samples - points) / hop + 1 : 1;
    }

    void require_hop(uint32_t hop)
    {
        if (hop == 0) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "SpectralChain: the hop must be at least 1");
        }
    }

}

/**
 * One context records every step over its own shared buffers, which the kernels reach by device address.
 * Spectrum holds a batch's transforms, Product the edited ones, Restored their inverses and Output the
 * overlap added samples. apply_gains fills Gains, apply_response fills Response, invert fills Conjugator,
 * gate computes Mask from Power, and stretch fills Product from the host.
 */
struct SpectralChain::Contexts {
    enum Buffer : uint32_t {
        Taper,
        Flat,
        Twiddle,
        Untwiddle,
        Signal,
        Spectrum,
        Gains,
        Threshold,
        Power,
        Mask,
        Product,
        Restored,
        Output,
        Response,
        Conjugator
    };

    uint32_t points;
    GpuComputeConfig fft;
    GpuComputeConfig multiply;
    GpuComputeConfig pair_power;
    GpuComputeConfig at_least;
    GpuComputeConfig add;
    GpuComputeConfig complex_multiply;
    std::shared_ptr<GpuDispatchRecorder> recording;
    std::unique_ptr<WordPairExecutionContext> context;

    explicit Contexts(uint32_t size)
        : points(size)
        , fft(config_from_spec(FftContext::fft_spec(size, SpectrumOutput::Complex, 0, true)))
        , multiply(config_from_spec(word_pair_map_spec(WordPairOp::Mul, k_workgroup, true)))
        , pair_power(config_from_spec(word_pair_map_spec(WordPairOp::PairPower, k_workgroup, true)))
        , at_least(config_from_spec(word_pair_map_spec(WordPairOp::AtLeast, k_workgroup, true)))
        , add(config_from_spec(overlap_add_spec(k_workgroup, true)))
        , complex_multiply(config_from_spec(complex_multiply_accumulate_spec(k_workgroup, true)))
        , recording(std::make_shared<GpuDispatchRecorder>(true))
        , context(std::make_unique<WordPairExecutionContext>(
              fft, std::vector<GpuBufferBinding> {}, false, "SpectralChain", recording->compute_isolated()))
    {
        context->set_recording(recording);
        if (!context->ensure_gpu_ready()) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "SpectralChain needs a graphics device and none is available");
        }
        upload(Taper, Kinesis::Discrete::hann(size));
        upload(Flat, std::vector<double>(size, 1.0));
        upload(Twiddle, FftContext::twiddles(size, false));
        upload(Untwiddle, FftContext::twiddles(size, true));
    }

    void ensure(Buffer buffer, size_t count)
    {
        context->ensure_shared_buffer(0, buffer, count, k_word);
    }

    /** The address changes when a buffer grows, so size every buffer of a pass before staging it. */
    [[nodiscard]] uint64_t address(Buffer buffer) const
    {
        return context->shared_buffer_address(0, buffer);
    }

    void upload(Buffer buffer, std::span<const double> values)
    {
        ensure(buffer, values.size());
        const auto words = OperationHelper::encode_word_pairs(values, 0, false, false);
        context->upload_shared_raw(0, buffer, words.data(), words.size());
    }

    [[nodiscard]] std::vector<double> download(Buffer buffer, size_t count)
    {
        return context->download_words(buffer, count);
    }

    /** Upload the samples of frames [first, first + count) and give the stage that transforms them. */
    [[nodiscard]] DependencyStage forward(std::span<const double> signal, uint32_t hop, size_t first, size_t count)
    {
        const size_t start = first * hop;
        const size_t reach = std::min(signal.size() - start, (count - 1) * hop + points);
        std::vector<double> interleaved(reach * 2, 0.0);
        for (size_t i = 0; i < reach; ++i) {
            interleaved[2 * i] = signal[start + i];
        }
        upload(Signal, interleaved);
        ensure(Spectrum, count * points * 2);

        const SegmentGeometry geometry {
            .length = static_cast<uint32_t>(std::min<size_t>(points, signal.size())),
            .stride = hop,
            .offset = 0,
            .count = static_cast<uint32_t>(count)
        };
        return fft_stage(fft, geometry, 1.0, address(Signal), address(Twiddle), address(Taper), address(Spectrum));
    }

    /** The stage that inverts count spectra of Product into Restored. */
    [[nodiscard]] DependencyStage inverse(size_t count)
    {
        ensure(Restored, count * points * 2);
        const SegmentGeometry geometry { .length = points, .stride = points, .offset = 0, .count = static_cast<uint32_t>(count) };
        return fft_stage(fft, geometry, 1.0 / static_cast<double>(points),
            address(Product), address(Untwiddle), address(Flat), address(Restored));
    }

    /**
     * Overlap add total samples from frames in batches. Each batch repeats the frames before it that still
     * reach its first sample, so every sample is the sum over all its frames, in frame order.
     * stages_of(from, count) gives the stages that leave frames [from, from + count) in Restored.
     */
    template <typename StagesOf>
    std::vector<double> overlap_batches(uint32_t hop, size_t frames, size_t total, StagesOf stages_of)
    {
        std::vector<double> out(total, 0.0);
        const size_t lead = (points - 1) / hop;
        const size_t capacity = batch_frames(points, hop, lead);

        for (size_t first = 0; first < frames && first * hop < total;) {
            const size_t from = first > lead ? first - lead : 0;
            const size_t to = std::min(frames, from + capacity);
            const size_t count = to - from;
            const bool last = to == frames || to * hop >= total;
            const size_t end = last ? total : to * hop;
            const auto samples = static_cast<uint32_t>(end - from * hop);

            ensure(Output, samples);
            std::vector<DependencyStage> stages = stages_of(from, count);
            stages.push_back(overlap_add_stage(add,
                { .length = points, .stride = points, .offset = 0, .count = static_cast<uint32_t>(count) },
                hop, samples, address(Restored), address(Taper), address(Output), k_workgroup));
            context->record_stages(stages);

            const auto local = download(Output, samples);
            std::copy(local.begin() + static_cast<std::ptrdiff_t>((first - from) * hop), local.end(),
                out.begin() + static_cast<std::ptrdiff_t>(first * hop));

            if (last) {
                break;
            }
            first = to;
        }
        return out;
    }

    /**
     * One edit of every window. edit(words), or edit(words, first, count) for the windows [first, first + count)
     * of the batch, gives the stages that take the transforms in Spectrum to the edited ones in Product, which
     * is sized when it is called.
     */
    template <typename Edit>
    std::vector<double> run_edit(std::span<const double> signal, uint32_t hop, Edit edit)
    {
        return overlap_batches(hop, analysis_frames(signal.size(), points, hop), signal.size(),
            [&](size_t from, size_t count) {
                const size_t words = count * points * 2;
                ensure(Product, words);
                std::vector<DependencyStage> stages { forward(signal, hop, from, count) };
                auto edited = [&] {
                    if constexpr (std::is_invocable_v<Edit&, size_t, size_t, size_t>) {
                        return edit(words, from, count);
                    } else {
                        return edit(words);
                    }
                }();
                for (auto& stage : edited) {
                    stages.push_back(std::move(stage));
                }
                stages.push_back(inverse(count));
                return stages;
            });
    }
};

SpectralChain::SpectralChain(uint32_t points)
    : m_points(points)
{
    if (points < 2 || points > max_points || !std::has_single_bit(points)) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "SpectralChain: {} points is not a power of two from 2 to {}", points, max_points);
    }
}

SpectralChain::~SpectralChain() = default;

std::vector<double> SpectralChain::apply_gains(
    std::span<const double> signal, uint32_t hop, std::span<const double> gains)
{
    require_hop(hop);
    if (gains.size() != m_points) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "SpectralChain: {} gains were given for {} bins", gains.size(), m_points);
    }
    if (signal.empty()) {
        return {};
    }
    auto& c = this->contexts();
    c.upload(Contexts::Gains, gains);

    return c.run_edit(signal, hop, [&](size_t words) {
        return std::vector<DependencyStage> { word_pair_map_stage(c.multiply, WordPairOp::Mul, words,
            c.address(Contexts::Spectrum), c.address(Contexts::Gains), c.address(Contexts::Product),
            2, m_points, k_workgroup) };
    });
}

std::vector<double> SpectralChain::apply_gain_rows(
    std::span<const double> signal, uint32_t hop,
    const std::function<std::vector<double>(size_t first, size_t count)>& rows)
{
    require_hop(hop);
    if (signal.empty()) {
        return {};
    }
    auto& c = this->contexts();

    return c.run_edit(signal, hop, [&](size_t words, size_t first, size_t count) {
        const auto gains = rows(first, count);
        if (gains.size() != count * m_points) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "SpectralChain: {} gains were given for {} windows of {} bins",
                gains.size(), count, m_points);
        }
        c.upload(Contexts::Gains, gains);
        return std::vector<DependencyStage> { word_pair_map_stage(c.multiply, WordPairOp::Mul, words,
            c.address(Contexts::Spectrum), c.address(Contexts::Gains), c.address(Contexts::Product), 2, 0, k_workgroup) };
    });
}

std::vector<double> SpectralChain::apply_response(
    std::span<const double> signal, uint32_t hop, std::span<const double> response)
{
    require_hop(hop);
    if (response.size() != static_cast<size_t>(m_points) * 2) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "SpectralChain: {} words were given for {} complex bins",
            response.size(), m_points);
    }
    if (signal.empty()) {
        return {};
    }
    auto& c = this->contexts();
    c.upload(Contexts::Response, response);

    return c.run_edit(signal, hop, [&](size_t words) {
        const auto row = static_cast<int32_t>(m_points);
        const ComplexSumGeometry geometry {
            .width = m_points,
            .rows = static_cast<uint32_t>(words / (static_cast<size_t>(m_points) * 2)),
            .terms = 1,
            .a = { .offset = 0, .row_step = row, .term_step = 0 },
            .b = {},
        };
        return std::vector<DependencyStage> { complex_multiply_accumulate_stage(c.complex_multiply, geometry,
            c.address(Contexts::Spectrum), c.address(Contexts::Response), c.address(Contexts::Product), k_workgroup) };
    });
}

std::vector<double> SpectralChain::invert(std::span<const double> signal, uint32_t hop)
{
    require_hop(hop);
    if (signal.empty()) {
        return {};
    }
    auto& c = this->contexts();
    const std::array<double, 2> conjugator { 1.0, -1.0 };
    c.upload(Contexts::Conjugator, conjugator);

    return c.run_edit(signal, hop, [&](size_t words) {
        return std::vector<DependencyStage> { word_pair_map_stage(c.multiply, WordPairOp::Mul, words,
            c.address(Contexts::Spectrum), c.address(Contexts::Conjugator), c.address(Contexts::Product),
            1, 2, k_workgroup) };
    });
}

std::vector<double> SpectralChain::gate(std::span<const double> signal, uint32_t hop, double power)
{
    require_hop(hop);
    if (signal.empty()) {
        return {};
    }
    auto& c = this->contexts();
    const std::array<double, 1> threshold { power };
    c.upload(Contexts::Threshold, threshold);

    return c.run_edit(signal, hop, [&](size_t words) {
        c.ensure(Contexts::Power, words);
        c.ensure(Contexts::Mask, words);
        return std::vector<DependencyStage> {
            word_pair_map_stage(c.pair_power, WordPairOp::PairPower, words,
                c.address(Contexts::Spectrum), 0, c.address(Contexts::Power), 1, 0, k_workgroup),
            word_pair_map_stage(c.at_least, WordPairOp::AtLeast, words,
                c.address(Contexts::Power), c.address(Contexts::Threshold), c.address(Contexts::Mask),
                1, 1, k_workgroup),
            word_pair_map_stage(c.multiply, WordPairOp::Mul, words,
                c.address(Contexts::Spectrum), c.address(Contexts::Mask), c.address(Contexts::Product),
                1, 0, k_workgroup),
        };
    });
}

std::vector<double> SpectralChain::stretch(std::span<const double> signal, uint32_t hop, double factor)
{
    require_hop(hop);
    if (signal.empty() || !(factor > 0.0)) {
        return {};
    }
    if (factor == 1.0) {
        return { signal.begin(), signal.end() };
    }
    const auto synthesis_hop = static_cast<uint32_t>(std::round(hop * factor));
    if (synthesis_hop == 0) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "SpectralChain: a hop of {} stretched by {} rounds to 0", hop, factor);
    }

    auto& c = this->contexts();
    const size_t width = static_cast<size_t>(m_points) * 2;
    const size_t frames = analysis_frames(signal.size(), m_points, hop);
    const size_t per_batch = std::clamp<size_t>(k_batch_words / width, 1, k_batch_limit);

    std::vector<double> spectra;
    spectra.reserve(frames * width);
    for (size_t from = 0; from < frames; from += per_batch) {
        const size_t count = std::min(per_batch, frames - from);
        c.context->record_stages({ c.forward(signal, hop, from, count) });
        const auto part = c.download(Contexts::Spectrum, count * width);
        spectra.insert(spectra.end(), part.begin(), part.end());
    }

    Kinesis::Discrete::phase_vocoder_rephase(spectra, m_points, hop, synthesis_hop);

    const auto length = static_cast<size_t>(static_cast<double>(signal.size()) * factor);
    auto out = c.overlap_batches(synthesis_hop, frames, length + m_points, [&](size_t from, size_t count) {
        c.upload(Contexts::Product, std::span<const double>(spectra).subspan(from * width, count * width));
        return std::vector<DependencyStage> { c.inverse(count) };
    });
    out.resize(length);
    return out;
}

SpectralChain::Contexts& SpectralChain::contexts()
{
    if (!m_contexts) {
        m_contexts = std::make_unique<Contexts>(m_points);
    }
    return *m_contexts;
}

} // namespace MayaFlux::Yantra
