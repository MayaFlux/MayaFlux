#include "SileroVadModel.hpp"

#include "ModelRun.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/InferenceExecutionContext.hpp"

namespace MayaFlux::Yantra {

namespace {

    constexpr uint32_t k_reflect_pad = 64;
    constexpr uint32_t k_hidden = SileroVadModel::hidden_width;
    constexpr uint32_t k_max_chunks = 4096;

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
            graph.stream(audio, { .hop_size = SileroVadModel::chunk_samples, .before = SileroVadModel::context_samples,
                                    .after = SileroVadModel::chunk_samples, .max_results = k_max_chunks });
        }
    };

    const SileroGraph& silero_graph()
    {
        static const SileroGraph graph;
        return graph;
    }

}

struct SileroVadModel::Impl {
    ModelRun outstanding;
    InferenceExecutionContext context;
    size_t pending { 0 };
    size_t resident { 0 };
    bool keep_hidden { false };
    std::vector<float> kept_hidden;

    Impl(const Kakshya::TensorSet& weights, std::shared_ptr<GpuDispatchRecorder> shared)
        : outstanding("SileroVadModel")
        , context(silero_graph().graph, weights, std::move(shared))
    {
    }

    [[nodiscard]] SharedSlot buffer(InferenceGraph::Value value)
    {
        if (!context.slot(value)) {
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

    /** Records the next chunks that are complete, and gives how many. */
    size_t advance(std::span<const float> samples)
    {
        const size_t chunks = context.advance(samples);
        if (chunks > 0) {
            context.record();
            resident = chunks;
        }
        pending += samples.size();
        pending -= chunks * chunk_samples;
        return chunks;
    }

    [[nodiscard]] std::vector<float> run_all(std::span<const float> samples)
    {
        std::vector<float> probabilities;
        for (size_t chunks = advance(samples); chunks > 0; chunks = advance({})) {
            const auto part = read_back();
            probabilities.insert(probabilities.end(), part.begin(), part.end());
        }
        return probabilities;
    }

    /** These samples and the silence that fills the last chunk of the stream with them. */
    [[nodiscard]] std::vector<float> filled(std::span<const float> samples) const
    {
        std::vector<float> out(samples.begin(), samples.end());
        out.resize(samples.size() + (chunk_samples - (pending + samples.size()) % chunk_samples) % chunk_samples, 0.0F);
        return out;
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
    m_impl->outstanding.refuse_outstanding();
    return m_impl->run_all(samples);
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
    if (m_impl->outstanding.busy()) {
        return false;
    }
    m_impl->outstanding.submit(m_impl->context, flush_tail ? m_impl->advance(m_impl->filled(samples)) : m_impl->advance(samples));
    return true;
}

bool SileroVadModel::ready() const
{
    return m_impl->outstanding.ready();
}

std::optional<std::vector<float>> SileroVadModel::collect()
{
    const auto chunks = m_impl->outstanding.take();
    if (!chunks) {
        return std::nullopt;
    }
    return *chunks > 0 ? m_impl->read_back() : std::vector<float> {};
}

size_t SileroVadModel::record(std::span<const float> samples)
{
    m_impl->outstanding.refuse_outstanding();
    return m_impl->advance(samples);
}

size_t SileroVadModel::resident_count() const noexcept
{
    return m_impl->resident;
}

std::vector<float> SileroVadModel::flush()
{
    m_impl->outstanding.refuse_outstanding();
    return m_impl->run_all(m_impl->filled({}));
}

void SileroVadModel::reset()
{
    m_impl->outstanding.discard();
    m_impl->pending = 0;
    m_impl->context.reset_state();
    m_impl->resident = 0;
    m_impl->kept_hidden.clear();
}

size_t SileroVadModel::pending() const noexcept
{
    return m_impl->pending;
}

} // namespace MayaFlux::Yantra
