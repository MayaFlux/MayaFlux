#include "StreamedModel.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Yantra {

namespace {

    using Value = InferenceGraph::Value;
    using Result = InferenceGraph::StreamedInput::Result;

    template <typename... Args>
    [[noreturn]] void refuse(const std::string& path, std::format_string<Args...> format, Args&&... args)
    {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "'{}' {}", path, std::format(format, std::forward<Args>(args)...));
    }

    /** Reads the model, and works out what the settings leave open. */
    ExportedModel read_for_stream(const std::string& path, InferenceGraph::Stream& stream)
    {
        auto model = read_exported_model(path,
            stream.context > 0 ? InferenceGraph::StateUse::Fresh : InferenceGraph::StateUse::Carried);
        if (!model) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "{}", model.error());
        }
        if (model->graph.inputs().size() != 1 || model->graph.outputs().empty()) {
            refuse(path, "has {} inputs and {} outputs, and a stream of sound is one input that gives at least one output",
                model->graph.inputs().size(), model->graph.outputs().size());
        }
        if (stream.hop_size == 0) {
            const auto settings = model->graph.stream_settings(model->graph.inputs().front());
            if (!settings) {
                refuse(path, "says no hop_size, and {}", settings.error());
            }
            const uint32_t most = stream.max_results;
            stream = *settings;
            stream.max_results = most;
        }
        return std::move(*model);
    }

    /** What one result has in each output, nothing for an output that does not grow with the sound. */
    std::vector<std::optional<Result>> results_of(const InferenceGraph& graph, const InferenceGraph::Stream& stream)
    {
        InferenceGraph tried = graph;
        tried.stream(tried.inputs().front(), stream);
        std::vector<std::optional<Result>> out;
        for (const Value output : tried.outputs()) {
            const auto& results = tried.streamed()->results;
            const auto at = std::ranges::find(results, output.index, [](const Result& result) { return result.value.index; });
            out.push_back(at == results.end() ? std::nullopt : std::optional(*at));
        }
        return out;
    }

    size_t width_of(const std::optional<Result>& result)
    {
        return result ? TensorKernels::detail::element_count(result->shape) : 0;
    }

}

StreamSource read_voice_export(const std::string& path, const InferenceGraph::Stream& asked)
{
    auto stream = asked;
    auto model = read_for_stream(path, stream);
    if (const size_t width = width_of(results_of(model.graph, stream).front()); width != 1) {
        refuse(path, "gives {} values for each result, and voice activity is one probability", width);
    }
    model.graph.stream(model.graph.inputs().front(), stream);
    const Value probability = model.graph.outputs().front();
    return { .name = path, .graph = std::move(model.graph), .weights = std::move(model.weights), .values = { probability }, .width = 1 };
}

StreamSource read_pitch_export(const std::string& path, const InferenceGraph::Stream& asked, bool probabilities)
{
    auto stream = asked;
    auto model = read_for_stream(path, stream);
    auto& graph = model.graph;
    const auto results = results_of(graph, stream);
    const size_t width = width_of(results.front());
    if (width == 0) {
        refuse(path, "has a first output that does not grow with the sound, and pitch is a row of scores or a frequency for each result");
    }

    size_t scores = 0;
    const auto& first = *results.front();
    Value rows = graph.outputs().front();
    if (std::any_of(first.shape.begin(), first.shape.begin() + first.axis, [](uint64_t extent) { return extent != 1; })) {
        std::vector<uint32_t> order { first.axis };
        for (uint32_t axis = 0; axis < first.shape.size(); ++axis) {
            if (axis != first.axis) {
                order.push_back(axis);
            }
        }
        rows = graph.add(TensorKernels::Permute { std::move(order) }, { rows });
        graph.output(rows);
        scores = graph.outputs().size() - 1;
    }

    size_t confidence = 1;
    if (results.size() > 1 && results[1]) {
        if (const size_t given = width_of(results[1]); given != 1) {
            refuse(path, "gives {} values for each result in its second output, which is the confidence and is one", given);
        }
    } else {
        if (width == 1) {
            refuse(path, "gives a frequency and no second output to say how sure it is");
        }
        Value row = graph.add(TensorKernels::Reshape { { 0, width } }, { rows });
        if (!probabilities) {
            row = graph.add(TensorKernels::Softmax { .axis = 1 }, { row });
        }
        graph.output(graph.add(TensorKernels::Reduce { .axis = 1, .op = Portal::Graphics::KernelOp::Max }, { row }));
        confidence = graph.outputs().size() - 1;
    }

    graph.stream(graph.inputs().front(), stream);
    const std::vector<Value> values { graph.outputs()[scores], graph.outputs()[confidence] };
    return { .name = path, .graph = std::move(graph), .weights = std::move(model.weights), .values = values, .width = width };
}

StreamedModel::StreamedModel(const StreamSource& source, std::shared_ptr<GpuDispatchRecorder> recording)
    : m_run(source.name)
    , m_context(source.graph, source.weights, std::move(recording))
    , m_values(source.values)
    , m_reads(source.values.size())
{
    if (!source.graph.streamed()) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "{}: the graph declares no stream", source.name);
    }
    m_hop = source.graph.streamed()->settings.hop_size;
}

size_t StreamedModel::advance(std::span<const float> samples, bool end)
{
    const size_t results = m_context.advance(samples, end);
    m_received += samples.size();
    m_ending = m_ending || (end && m_received > 0);
    if (m_ending && m_context.next_result() == 0) {
        m_received = 0;
        m_ending = false;
    }
    if (results > 0) {
        m_context.record();
        m_resident = results;
    }
    return results;
}

void StreamedModel::read_back(Values& into)
{
    for (size_t i = 0; i < m_reads; ++i) {
        const auto part = m_context.read(m_values[i]);
        into[i].insert(into[i].end(), part.begin(), part.end());
    }
}

StreamedModel::Values StreamedModel::process(std::span<const float> samples, bool end)
{
    m_run.refuse_outstanding();
    Values out(m_reads);
    for (size_t results = advance(samples, end); results > 0; results = advance({})) {
        read_back(out);
    }
    return out;
}

bool StreamedModel::submit(std::span<const float> samples, bool end)
{
    if (m_run.busy()) {
        return false;
    }
    m_run.submit(m_context, advance(samples, end));
    return true;
}

std::optional<StreamedModel::Values> StreamedModel::collect()
{
    const auto results = m_run.take();
    if (!results) {
        return std::nullopt;
    }
    Values out(m_reads);
    if (*results > 0) {
        read_back(out);
    }
    return out;
}

size_t StreamedModel::record(std::span<const float> samples)
{
    m_run.refuse_outstanding();
    return advance(samples);
}

std::vector<float> StreamedModel::filled(std::span<const float> samples) const
{
    std::vector<float> out(samples.begin(), samples.end());
    out.resize(samples.size() + (m_hop - (m_received + samples.size()) % m_hop) % m_hop, 0.0F);
    return out;
}

SharedSlot StreamedModel::buffer(size_t value)
{
    if (value >= m_values.size()) {
        return {};
    }
    if (!m_context.slot(m_values[value])) {
        m_context.prepare();
    }
    return m_context.slot(m_values[value]);
}

std::shared_ptr<Kakshya::TensorContainer> StreamedModel::tensor(size_t value) const
{
    return m_resident > 0 && value < m_values.size() ? m_context.tensor(m_values[value]) : nullptr;
}

size_t StreamedModel::pending() const noexcept
{
    const size_t given = next_result() * m_hop;
    return m_received > given ? m_received - given : 0;
}

void StreamedModel::reset()
{
    m_run.discard();
    m_context.reset_state();
    m_received = 0;
    m_resident = 0;
    m_ending = false;
}

} // namespace MayaFlux::Yantra
