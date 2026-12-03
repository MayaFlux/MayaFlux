#include "SpectralChain.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kinesis/Discrete/Spectral.hpp"
#include "MayaFlux/Kinesis/Discrete/Taper.hpp"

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

    struct Map {
        GpuComputeConfig config;
        std::unique_ptr<WordPairExecutionContext> context;
        WordPairOp op;
    };

    Map make_map(WordPairOp op, const std::shared_ptr<GpuDispatchRecorder>& recording)
    {
        const auto spec = word_pair_map_spec(op);
        Map map { .config = config_from_spec(spec), .context = nullptr, .op = op };
        map.context = std::make_unique<WordPairExecutionContext>(
            map.config, bindings_from_spec(spec), false, "SpectralChain", recording->compute_isolated());
        map.context->set_recording(recording);
        return map;
    }

    void record_map(Map& map, size_t count, const WordPairOperand& a, const WordPairOperand& b = {})
    {
        map.context->record_stages({ word_pair_map_stage(*map.context, map.config, map.op, count, a, b) });
    }

    std::unique_ptr<FftContext> make_fft(uint32_t points, bool inverse, const std::shared_ptr<GpuDispatchRecorder>& recording)
    {
        auto context = std::make_unique<FftContext>(points, SpectrumOutput::Complex, inverse, recording->compute_isolated());
        context->set_recording(recording);
        if (!context->ensure_gpu_ready()) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "SpectralChain needs a graphics device and none is available");
        }
        return context;
    }

    struct Overlap {
        GpuComputeConfig config;
        std::unique_ptr<WordPairExecutionContext> context;
    };

    Overlap make_overlap(const std::shared_ptr<GpuDispatchRecorder>& recording)
    {
        const auto spec = overlap_add_spec();
        Overlap overlap { .config = config_from_spec(spec), .context = nullptr };
        overlap.context = std::make_unique<WordPairExecutionContext>(
            overlap.config, bindings_from_spec(spec), false, "SpectralChain", recording->compute_isolated());
        overlap.context->set_recording(recording);
        return overlap;
    }

    /** Make the result of a context a shared buffer and let another context read it at a binding. */
    void feed(GpuDispatchCore& from, uint32_t result, GpuDispatchCore& to, uint32_t binding)
    {
        from.ensure_shared_buffer(0, result, 1, k_word);
        to.import_shared(0, binding, from.shared_slot(0, result), k_word);
    }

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

    /** Record the transforms of frames [first, first + count) of the signal. */
    void record_forward(FftContext& forward, std::span<const double> signal, uint32_t hop,
        size_t first, size_t count, std::span<const double> taper)
    {
        const uint32_t points = forward.points();
        const size_t start = first * hop;
        const size_t reach = std::min(signal.size() - start, (count - 1) * hop + points);
        const SegmentGeometry geometry {
            .length = static_cast<uint32_t>(std::min<size_t>(points, signal.size())),
            .stride = hop,
            .offset = 0,
            .count = static_cast<uint32_t>(count)
        };
        forward.record_real(signal.subspan(start, reach), geometry, taper);
    }

    /**
     * Overlap add total samples from frames in batches. Each batch repeats the frames before it that still
     * reach its first sample, so every sample is the sum over all its frames, in frame order.
     * record_frames(from, count) records the work that leaves frames [from, from + count) in the inverse
     * result.
     */
    template <typename RecordFrames>
    std::vector<double> overlap_batches(Overlap& overlap, uint32_t points, uint32_t hop,
        size_t frames, size_t total, std::span<const double> taper, RecordFrames record_frames)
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

            record_frames(from, count);
            overlap.context->record_stages({ overlap_add_stage(*overlap.context, overlap.config,
                { .length = points, .stride = points, .offset = 0, .count = static_cast<uint32_t>(count) },
                hop, samples, taper) });

            const auto local = overlap.context->download_words(2, samples);
            std::copy(local.begin() + static_cast<std::ptrdiff_t>((first - from) * hop), local.end(),
                out.begin() + static_cast<std::ptrdiff_t>(first * hop));

            if (last) {
                break;
            }
            first = to;
        }
        return out;
    }

    void record_inverse(FftContext& inverse, uint32_t points, size_t count)
    {
        inverse.stage({ .length = points, .stride = points, .offset = 0, .count = static_cast<uint32_t>(count) });
        static_cast<void>(inverse.dispatch_async(Datum<std::vector<Kakshya::DataVariant>> {}));
    }

    /** Put doubles from the host into a shared buffer of a context, in order with its recording. */
    void upload_words(GpuDispatchCore& context, uint32_t binding, std::span<const double> values)
    {
        context.ensure_shared_buffer(0, binding, values.size(), k_word);
        const auto words = OperationHelper::encode_word_pairs(values, 0, false, false);
        context.upload_shared_raw(0, binding, words.data(), words.size());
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
 * One recording and one context for each step. Each step reads the one before in place: forward into product,
 * product into inverse, inverse into overlap. mask owns the second operand of the product, which apply_gains
 * fills from the host and gate computes with it. stretch fills the product result from the host, so the same
 * inverse and overlap add serve it. power is made for the first gate.
 */
struct SpectralChain::Contexts {
    std::shared_ptr<GpuDispatchRecorder> recording;
    std::unique_ptr<FftContext> forward;
    Map mask;
    Map product;
    std::unique_ptr<FftContext> inverse;
    Overlap overlap;
    std::optional<Map> power;

    static std::unique_ptr<Contexts> make(uint32_t points)
    {
        auto recording = std::make_shared<GpuDispatchRecorder>(true);
        auto contexts = std::make_unique<Contexts>(Contexts {
            .recording = recording,
            .forward = make_fft(points, false, recording),
            .mask = make_map(WordPairOp::AtLeast, recording),
            .product = make_map(WordPairOp::Mul, recording),
            .inverse = make_fft(points, true, recording),
            .overlap = make_overlap(recording),
            .power = std::nullopt,
        });
        feed(*contexts->forward, FftContext::result_binding, *contexts->product.context, 0);
        feed(*contexts->mask.context, 2, *contexts->product.context, 1);
        feed(*contexts->product.context, 2, *contexts->inverse, 0);
        feed(*contexts->inverse, FftContext::result_binding, *contexts->overlap.context, 0);
        return contexts;
    }

    void make_power()
    {
        if (power) {
            return;
        }
        power = make_map(WordPairOp::PairPower, recording);
        power->context->import_shared(0, 0, forward->shared_slot(0, FftContext::result_binding), k_word);
        feed(*power->context, 1, *mask.context, 0);
    }

    /**
     * One edit of every window. record_edit(words) records the stages that leave the edited spectra in the
     * product result.
     */
    template <typename RecordEdit>
    std::vector<double> run_edit(std::span<const double> signal, uint32_t hop, RecordEdit record_edit)
    {
        const uint32_t points = forward->points();
        const auto taper = Kinesis::Discrete::hann(points);

        return overlap_batches(overlap, points, hop, analysis_frames(signal.size(), points, hop),
            signal.size(), taper, [&](size_t from, size_t count) {
                const size_t words = count * points * 2;
                forward->ensure_shared_buffer(0, FftContext::result_binding, words, k_word);
                product.context->ensure_shared_buffer(0, 2, words, k_word);
                inverse->ensure_shared_buffer(0, FftContext::result_binding, words, k_word);

                record_forward(*forward, signal, hop, from, count, taper);
                record_edit(words);
                record_inverse(*inverse, points, count);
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
    auto& contexts = this->contexts();
    upload_words(*contexts.mask.context, 2, gains);

    return contexts.run_edit(signal, hop, [&](size_t words) {
        record_map(contexts.product, words, WordPairOperand::on_device(),
            WordPairOperand::on_device().repeating(m_points, 2));
    });
}

std::vector<double> SpectralChain::gate(std::span<const double> signal, uint32_t hop, double power)
{
    require_hop(hop);
    if (signal.empty()) {
        return {};
    }
    auto& contexts = this->contexts();
    contexts.make_power();
    const std::array<double, 1> threshold { power };

    return contexts.run_edit(signal, hop, [&](size_t words) {
        contexts.power->context->ensure_shared_buffer(0, 1, words, k_word);
        contexts.mask.context->ensure_shared_buffer(0, 2, words, k_word);

        record_map(*contexts.power, words, WordPairOperand::on_device());
        record_map(contexts.mask, words, WordPairOperand::on_device(),
            WordPairOperand(std::span<const double>(threshold)).repeating(1));
        record_map(contexts.product, words, WordPairOperand::on_device(), WordPairOperand::on_device());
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

    auto& contexts = this->contexts();

    const auto taper = Kinesis::Discrete::hann(m_points);
    const size_t width = static_cast<size_t>(m_points) * 2;
    const size_t frames = analysis_frames(signal.size(), m_points, hop);
    const size_t per_batch = std::clamp<size_t>(k_batch_words / width, 1, k_batch_limit);

    std::vector<double> spectra;
    spectra.reserve(frames * width);
    for (size_t from = 0; from < frames; from += per_batch) {
        const size_t count = std::min(per_batch, frames - from);
        contexts.forward->ensure_shared_buffer(0, FftContext::result_binding, count * width, k_word);
        record_forward(*contexts.forward, signal, hop, from, count, taper);
        const auto part = contexts.forward->download_words(FftContext::result_binding, count * width);
        spectra.insert(spectra.end(), part.begin(), part.end());
    }

    Kinesis::Discrete::phase_vocoder_rephase(spectra, m_points, hop, synthesis_hop);

    const auto length = static_cast<size_t>(static_cast<double>(signal.size()) * factor);
    auto out = overlap_batches(contexts.overlap, m_points, synthesis_hop, frames, length + m_points, taper,
        [&](size_t from, size_t count) {
            contexts.inverse->ensure_shared_buffer(0, FftContext::result_binding, count * width, k_word);
            upload_words(*contexts.product.context, 2,
                std::span<const double>(spectra).subspan(from * width, count * width));
            record_inverse(*contexts.inverse, m_points, count);
        });
    out.resize(length);
    return out;
}

SpectralChain::Contexts& SpectralChain::contexts()
{
    if (!m_contexts) {
        m_contexts = Contexts::make(m_points);
    }
    return *m_contexts;
}

} // namespace MayaFlux::Yantra
