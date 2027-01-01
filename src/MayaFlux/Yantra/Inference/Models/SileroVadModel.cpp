#include "SileroVadModel.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Inference/StreamedModel.hpp"

namespace MayaFlux::Yantra {

namespace {

    constexpr uint32_t k_reflect_pad = 64;
    constexpr uint32_t k_hidden = SileroVadModel::hidden_width;
    constexpr uint32_t k_max_chunks = 4096;

    /** The network over the context and any number of chunks, one row of its outputs for each chunk. */
    struct SileroGraph {
        InferenceGraph graph;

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

            const Value audio = graph.input(Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), { 0 }));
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
            const Value hidden = graph.add(Lstm { .hidden = k_hidden }, { value },
                { input_weight, hidden_weight, input_bias, hidden_bias }, { graph.state({ 2, k_hidden }) });

            const auto head = weight("final_conv.weight", { 1, k_hidden, 1 });
            const Value probability = graph.add(Conv1d { .c_in = k_hidden, .c_out = 1, .kernel = 1, .relu_input = true, .activation = Activation::Sigmoid },
                { graph.add(Reshape { { 0, k_hidden, 1 } }, { hidden }) }, { head, weight("final_conv.bias", { 1 }) });
            graph.keep(hidden);
            graph.output(probability);
            graph.stream(audio, { .hop_size = SileroVadModel::chunk_samples, .before = SileroVadModel::context_samples,
                                    .after = SileroVadModel::chunk_samples, .max_results = k_max_chunks });
        }
    };

}

struct SileroVadModel::Impl {
    StreamedModel model;
    std::vector<float> kept_hidden;

    Impl(const StreamSource& source, std::shared_ptr<GpuDispatchRecorder> shared)
        : model(source, std::move(shared))
    {
        model.read_first(1);
    }

    /** The probabilities, once the recurrent output that came with them is kept. */
    [[nodiscard]] std::vector<float> taken(StreamedModel::Values values)
    {
        if (values.size() > 1) {
            kept_hidden.insert(kept_hidden.end(), values[1].begin(), values[1].end());
        }
        return std::move(values[0]);
    }
};

const InferenceGraph& SileroVadModel::graph()
{
    static const SileroGraph made;
    return made.graph;
}

std::string SileroVadModel::diagnose(const Kakshya::TensorSet& weights)
{
    return InferenceExecutionContext::diagnose(graph(), weights);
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
    m_impl = std::make_unique<Impl>(StreamSource { .name = "SileroVadModel", .graph = graph(), .weights = weights,
                                        .values = { graph().outputs().front(), graph().kept().front() } },
        std::move(recording));
}

SileroVadModel::~SileroVadModel() = default;

std::vector<float> SileroVadModel::process(std::span<const float> samples) { return m_impl->taken(m_impl->model.process(samples)); }

SharedSlot SileroVadModel::probability_buffer() { return m_impl->model.buffer(0); }

SharedSlot SileroVadModel::hidden_buffer() { return m_impl->model.buffer(1); }

void SileroVadModel::keep_hidden(bool keep)
{
    m_impl->model.read_first(keep ? 2 : 1);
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
    return flush_tail ? m_impl->model.submit(m_impl->model.filled(samples)) : m_impl->model.submit(samples);
}

bool SileroVadModel::ready() const { return m_impl->model.ready(); }

std::optional<std::vector<float>> SileroVadModel::collect()
{
    auto values = m_impl->model.collect();
    return values ? std::optional(m_impl->taken(std::move(*values))) : std::nullopt;
}

size_t SileroVadModel::record(std::span<const float> samples) { return m_impl->model.record(samples); }

size_t SileroVadModel::resident_count() const noexcept { return m_impl->model.resident_count(); }

std::vector<float> SileroVadModel::flush() { return process(m_impl->model.filled({})); }

void SileroVadModel::reset()
{
    m_impl->model.reset();
    m_impl->kept_hidden.clear();
}

size_t SileroVadModel::pending() const noexcept { return m_impl->model.pending(); }

} // namespace MayaFlux::Yantra
