#include "SileroVadModel.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/InferenceExecutionContext.hpp"

namespace MayaFlux::Yantra {

namespace {

    constexpr uint32_t k_reflect_pad = 64;
    constexpr uint32_t k_hidden = SileroVadModel::hidden_width;
    constexpr size_t k_max_chunks = 4096;

    /** The network over the context and any number of chunks, one row of its outputs for each chunk. */
    struct SileroGraph {
        InferenceGraph graph;
        InferenceGraph::Value audio;
        InferenceGraph::Value hidden;
        InferenceGraph::Value probability;

        SileroGraph()
        {
            using namespace TensorKernels;
            using Value = InferenceGraph::Value;
            constexpr auto relu = Activation::Relu;
            const auto weight = [&](const char* name, std::vector<uint64_t> shape) {
                return graph.weight(TensorRequirement { name, std::move(shape) });
            };
            const auto encode = [&](Value from, uint32_t in, uint32_t out, uint32_t stride, const char* weights, const char* bias) {
                const auto taps = weight(weights, { out, in, 3 });
                return graph.add(Conv1d { .c_in = in, .c_out = out, .kernel = 3, .stride = stride, .pad = 1, .activation = relu },
                    { from }, { taps, weight(bias, { out }) });
            };

            audio = graph.input(Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), { 0 }));
            Value value = graph.add(FrameAudio { .chunk_size = SileroVadModel::chunk_samples, .context = SileroVadModel::context_samples, .pad = k_reflect_pad }, { audio });
            value = graph.add(Conv1d { .c_in = 1, .c_out = 258, .kernel = 256, .stride = 128 }, { value }, { weight("stft_conv.weight", { 258, 1, 256 }) });
            value = graph.add(Magnitude {}, { value });
            value = encode(value, 129, 128, 1, "conv1.weight", "conv1.bias");
            value = encode(value, 128, 64, 2, "conv2.weight", "conv2.bias");
            value = encode(value, 64, 64, 2, "conv3.weight", "conv3.bias");
            value = encode(value, 64, k_hidden, 1, "conv4.weight", "conv4.bias");
            value = graph.add(Reshape { { 0, k_hidden } }, { value });

            const auto input_weight = weight("lstm_cell.weight_ih", { 4 * k_hidden, k_hidden });
            const auto hidden_weight = weight("lstm_cell.weight_hh", { 4 * k_hidden, k_hidden });
            const auto input_bias = weight("lstm_cell.bias_ih", { 4 * k_hidden });
            const auto hidden_bias = weight("lstm_cell.bias_hh", { 4 * k_hidden });
            hidden = graph.add(Lstm { .hidden = k_hidden }, { value },
                { input_weight, hidden_weight, input_bias, hidden_bias }, { graph.state({ 2, k_hidden }) });

            const auto head = weight("final_conv.weight", { 1, k_hidden, 1 });
            probability = graph.add(Conv1d { .c_in = k_hidden, .c_out = 1, .kernel = 1, .relu_input = true, .activation = Activation::Sigmoid },
                { graph.add(Reshape { { 0, k_hidden, 1 } }, { hidden }) }, { head, weight("final_conv.bias", { 1 }) });
            graph.keep(hidden);
            graph.output(probability);
        }
    };

    const SileroGraph& silero_graph()
    {
        static const SileroGraph graph;
        return graph;
    }

}

struct SileroVadModel::Impl {
    InferenceExecutionContext context;
    std::vector<float> pending;
    std::vector<float> tail;
    size_t resident { 0 };
    std::optional<size_t> outstanding;
    bool keep_hidden { false };
    std::vector<float> kept_hidden;

    Impl(const Kakshya::TensorSet& weights, std::shared_ptr<GpuDispatchRecorder> shared)
        : context(silero_graph().graph, weights, std::move(shared))
        , tail(context_samples, 0.0F)
    {
    }

    void refuse_outstanding() const
    {
        if (outstanding) {
            error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "SileroVadModel: an earlier submit has not been collected");
        }
    }

    [[nodiscard]] SharedSlot buffer(InferenceGraph::Value value)
    {
        if (!context.slot(value)) {
            const std::vector<float> silence(context_samples + chunk_samples, 0.0F);
            context.set(silero_graph().audio, { silence.size() }, silence);
            context.prepare();
        }
        return context.slot(value);
    }

    [[nodiscard]] std::vector<float> read_back()
    {
        auto probabilities = context.read(silero_graph().probability);
        if (keep_hidden) {
            const auto hidden = context.read(silero_graph().hidden);
            kept_hidden.insert(kept_hidden.end(), hidden.begin(), hidden.end());
        }
        return probabilities;
    }

    [[nodiscard]] std::vector<float> run(std::span<const float> audio, size_t chunks, bool read)
    {
        context.set(silero_graph().audio, { audio.size() }, audio);
        context.record();
        resident = chunks;
        return read ? read_back() : std::vector<float> {};
    }

    [[nodiscard]] std::vector<float> consume(size_t chunks, bool read = true)
    {
        std::vector<float> audio;
        audio.reserve(context_samples + chunks * chunk_samples);
        audio.insert(audio.end(), tail.begin(), tail.end());
        audio.insert(audio.end(), pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(chunks * chunk_samples));

        auto probabilities = run(audio, chunks, read);

        tail.assign(audio.end() - static_cast<std::ptrdiff_t>(context_samples), audio.end());
        pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(chunks * chunk_samples));
        return probabilities;
    }
};

std::string SileroVadModel::diagnose(const Kakshya::TensorSet& weights)
{
    return InferenceExecutionContext::diagnose(silero_graph().graph, weights);
}

StreamFraming SileroVadModel::framing() noexcept
{
    return { sample_rate, chunk_samples, context_samples, hidden_width };
}

SileroVadModel::SileroVadModel(const Kakshya::TensorSet& weights)
    : SileroVadModel(weights, nullptr)
{
}

SileroVadModel::SileroVadModel(const Kakshya::TensorSet& weights, std::shared_ptr<GpuDispatchRecorder> recording)
{
    if (const std::string why = diagnose(weights); !why.empty()) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "SileroVadModel: {}", why);
    }
    m_impl = std::make_unique<Impl>(weights, std::move(recording));
}

SileroVadModel::~SileroVadModel() = default;

std::vector<float> SileroVadModel::process(std::span<const float> samples)
{
    m_impl->refuse_outstanding();
    m_impl->pending.insert(m_impl->pending.end(), samples.begin(), samples.end());

    std::vector<float> probabilities;
    for (size_t chunks = m_impl->pending.size() / chunk_samples; chunks > 0; chunks = m_impl->pending.size() / chunk_samples) {
        const auto part = m_impl->consume(std::min(chunks, k_max_chunks));
        probabilities.insert(probabilities.end(), part.begin(), part.end());
    }
    return probabilities;
}

SharedSlot SileroVadModel::probability_buffer()
{
    return m_impl->buffer(silero_graph().probability);
}

SharedSlot SileroVadModel::hidden_buffer()
{
    return m_impl->buffer(silero_graph().hidden);
}

void SileroVadModel::keep_hidden(bool keep)
{
    m_impl->keep_hidden = keep;
    if (!keep) {
        m_impl->kept_hidden.clear();
    }
}

std::vector<float> SileroVadModel::take_hidden()
{
    return std::exchange(m_impl->kept_hidden, {});
}

bool SileroVadModel::submit(std::span<const float> samples, bool flush_tail)
{
    if (m_impl->outstanding) {
        return false;
    }
    auto& pending = m_impl->pending;
    pending.insert(pending.end(), samples.begin(), samples.end());
    if (flush_tail && pending.size() % chunk_samples != 0) {
        pending.resize((pending.size() / chunk_samples + 1) * chunk_samples, 0.0F);
    }

    const size_t chunks = std::min<size_t>(pending.size() / chunk_samples, k_max_chunks);
    if (chunks > 0) {
        static_cast<void>(m_impl->consume(chunks, false));
        m_impl->context.submit();
    }
    m_impl->outstanding = chunks;
    return true;
}

bool SileroVadModel::ready() const
{
    return m_impl->context.ready();
}

std::optional<std::vector<float>> SileroVadModel::collect()
{
    if (!m_impl->outstanding || (*m_impl->outstanding > 0 && !m_impl->context.take())) {
        return std::nullopt;
    }
    const size_t chunks = *std::exchange(m_impl->outstanding, std::nullopt);
    return chunks > 0 ? m_impl->read_back() : std::vector<float> {};
}

size_t SileroVadModel::record(std::span<const float> samples)
{
    m_impl->refuse_outstanding();
    m_impl->pending.insert(m_impl->pending.end(), samples.begin(), samples.end());

    const size_t chunks = std::min(m_impl->pending.size() / chunk_samples, k_max_chunks);
    if (chunks == 0) {
        return 0;
    }
    static_cast<void>(m_impl->consume(chunks, false));
    return chunks;
}

size_t SileroVadModel::resident_count() const noexcept
{
    return m_impl->resident;
}

std::vector<float> SileroVadModel::flush()
{
    m_impl->refuse_outstanding();
    if (m_impl->pending.empty()) {
        return {};
    }
    m_impl->pending.resize(chunk_samples, 0.0F);
    return m_impl->consume(1);
}

void SileroVadModel::reset()
{
    m_impl->context.discard();
    m_impl->outstanding.reset();
    m_impl->pending.clear();
    m_impl->tail.assign(context_samples, 0.0F);
    m_impl->context.reset_state();
    m_impl->resident = 0;
    m_impl->kept_hidden.clear();
}

size_t SileroVadModel::pending() const noexcept
{
    return m_impl->pending.size();
}

} // namespace MayaFlux::Yantra
