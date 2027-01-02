#include "InferenceOperation.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/InferenceExecutionContext.hpp"

namespace MayaFlux::Yantra::detail {

namespace {

    using Shape = std::vector<uint64_t>;

    template <typename... Args>
    [[noreturn]] void refuse(std::source_location where, std::format_string<Args...> format, Args&&... args)
    {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix, where,
            "InferenceOperation: {}", std::format(format, std::forward<Args>(args)...));
    }

    /**
     * The shape a model takes these values in: the one they have, or the model's with axes of 1 added or left out.
     * Extents of 0 are those the model leaves free.
     */
    std::optional<Shape> fitted(const Shape& given, const Shape& wanted)
    {
        const auto fits = [](uint64_t extent, uint64_t open) { return open == 0 || extent == open; };
        if (std::ranges::equal(given, wanted, fits)) {
            return given;
        }
        Shape rest;
        std::ranges::copy_if(given, std::back_inserter(rest), [](uint64_t extent) { return extent != 1; });
        Shape shape = wanted;
        size_t next = 0;
        for (auto& extent : shape) {
            if (extent == 1) {
                continue;
            }
            if (next == rest.size() || !fits(rest[next], extent)) {
                return std::nullopt;
            }
            extent = rest[next++];
        }
        return next == rest.size() ? std::optional(shape) : std::nullopt;
    }

}

struct HeldModel::Loaded {
    std::string path;
    InferenceExecutionContext context;
};

HeldModel::HeldModel(bool any_outputs)
    : m_any_outputs(any_outputs)
{
}

HeldModel::~HeldModel() = default;

void HeldModel::share_recording(std::shared_ptr<GpuDispatchRecorder> recording)
{
    m_recording = std::move(recording);
    if (!m_loaded) {
        return;
    }
    if (m_loaded->context.is_compute_isolated() == (!m_recording || m_recording->compute_isolated())) {
        m_loaded->context.share_recording(m_recording);
    } else {
        m_loaded.reset();
    }
}

std::vector<uint64_t> HeldModel::prepare(const InferenceConfig& config, const std::vector<uint64_t>& shape)
{
    const std::string& path = config.model_path;
    if (!m_loaded || m_loaded->path != path || m_loaded->context.graph().halves_weights() != config.half_weights) {
        m_loaded.reset();
        if (path.empty()) {
            refuse(std::source_location::current(), "no model is named; set model_path to a .pt2 file");
        }
        auto model = read_exported_model(path);
        if (!model) {
            refuse(std::source_location::current(), "{}", model.error());
        }
        if (model->graph.inputs().size() != 1 || (!m_any_outputs && model->graph.outputs().size() != 1)) {
            refuse(std::source_location::current(), "'{}' has {} inputs and {} outputs, and this operation takes one and gives {}",
                path, model->graph.inputs().size(), model->graph.outputs().size(), m_any_outputs ? "any number" : "one");
        }
        model->graph.halve_weights(config.half_weights);
        m_loaded = std::unique_ptr<Loaded>(new Loaded { .path = path, .context = InferenceExecutionContext(*model, m_recording) });
    }

    const auto& wanted = m_loaded->context.graph().input_specs().front().shape;
    auto taken = fitted(shape, wanted);
    if (!taken) {
        refuse(std::source_location::current(), "'{}' takes {}, 0 standing for any extent, and was given {}", path,
            TensorKernels::detail::shape_text(wanted), TensorKernels::detail::shape_text(shape));
    }
    return std::move(*taken);
}

HeldModel::Tensor HeldModel::output() const
{
    return m_loaded->context.tensor(m_loaded->context.graph().outputs().front());
}

InferenceExecutionContext& HeldModel::record(const InferenceConfig& config, const std::vector<uint64_t>& shape, std::span<const float> values)
{
    auto taken = prepare(config, shape);
    m_loaded->context.set(m_loaded->context.graph().inputs().front(), std::move(taken), values);
    m_loaded->context.record();
    return m_loaded->context;
}

InferenceExecutionContext& HeldModel::record(const InferenceConfig& config, const Tensor& tensor)
{
    if (!tensor->device_work()) {
        if (!tensor->view()) {
            refuse(std::source_location::current(), "the tensor holds nothing that can be read");
        }
        if (const std::string why = Kakshya::diagnose_conversion(tensor->spec(), Kakshya::TensorDType::of<float>()); !why.empty()) {
            refuse(std::source_location::current(), "the tensor cannot become float32: {}", why);
        }
    }
    auto taken = prepare(config, tensor->spec().shape);
    m_loaded->context.set(m_loaded->context.graph().inputs().front(), std::move(taken), tensor);
    m_loaded->context.record();
    return m_loaded->context;
}

InferenceExecutionContext& HeldModel::record(const InferenceConfig& config, const FloatChannels& channels)
{
    if (channels.empty() || std::ranges::any_of(channels, [&](const auto& channel) { return channel.size() != channels.front().size(); })) {
        refuse(std::source_location::current(), "the channels are not of one length");
    }
    if (channels.size() == 1) {
        return record(config, { 1, channels.front().size() }, channels.front());
    }
    std::vector<float> values;
    values.reserve(channels.size() * channels.front().size());
    for (const auto& channel : channels) {
        values.insert(values.end(), channel.begin(), channel.end());
    }
    return record(config, { channels.size(), channels.front().size() }, values);
}

} // namespace MayaFlux::Yantra::detail
