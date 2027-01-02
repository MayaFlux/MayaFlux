#include "InferenceOperation.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Source/TextureContainer.hpp"
#include "MayaFlux/Yantra/Executors/PixelExchange.hpp"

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
        if (rest.empty()) {
            std::ranges::replace(shape, uint64_t { 0 }, uint64_t { 1 });
        }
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

void HeldModel::feed(size_t input)
{
    if (!std::ranges::contains(m_fed, input)) {
        m_fed.push_back(input);
    }
}

void HeldModel::check(const InferenceConfig& config, const InferenceGraph& graph) const
{
    const size_t inputs = graph.inputs().size();
    const auto absent = std::ranges::find_if(m_fed, [inputs](size_t input) { return input >= inputs; });
    if (absent != m_fed.end()) {
        refuse(std::source_location::current(), "input {} is fed, and '{}' has {}", *absent, config.model_path, inputs);
    }
    if (inputs != m_fed.size() + 1) {
        std::string open;
        for (size_t input = 0; input < inputs; ++input) {
            if (!std::ranges::contains(m_fed, input)) {
                open += std::format("{}{} of {}", open.empty() ? "" : ", ", input, TensorKernels::detail::shape_text(graph.input_specs()[input].shape));
            }
        }
        refuse(std::source_location::current(), "'{}' has {} inputs, of which one takes the data and feed() names a record for each of the others. Not fed: {}",
            config.model_path, inputs, open.empty() ? "none" : open);
    }
    if (!m_any_outputs && graph.outputs().size() != 1) {
        refuse(std::source_location::current(), "'{}' has {} outputs, and this operation gives one; attach() leaves the others on the facets",
            config.model_path, graph.outputs().size());
    }
}

void HeldModel::load(const InferenceConfig& config)
{
    const std::string& path = config.model_path;
    if (m_loaded && m_loaded->path == path && m_loaded->context.graph().halves_weights() == config.half_weights) {
        check(config, m_loaded->context.graph());
        return;
    }
    m_loaded.reset();
    if (path.empty()) {
        refuse(std::source_location::current(), "no model is named; set model_path to a .pt2 file");
    }
    auto model = read_exported_model(path);
    if (!model) {
        refuse(std::source_location::current(), "{}", model.error());
    }
    check(config, model->graph);
    model->graph.halve_weights(config.half_weights);
    m_loaded = std::unique_ptr<Loaded>(new Loaded { .path = path, .context = InferenceExecutionContext(*model, m_recording) });
    ++m_loads;
}

size_t HeldModel::data_input() const
{
    size_t input = 0;
    while (std::ranges::contains(m_fed, input)) {
        ++input;
    }
    return input;
}

void HeldModel::refuse_feed(size_t input, std::string_view record, bool found)
{
    if (found) {
        refuse(std::source_location::current(), "input {} is fed from a {}, whose member holds nothing", input, record);
    }
    refuse(std::source_location::current(), "input {} is fed from a {}, which the data does not carry and the operation does not hold", input, record);
}

std::vector<uint64_t> HeldModel::prepare(const InferenceConfig& config, size_t input, const std::vector<uint64_t>& shape) const
{
    const auto& wanted = m_loaded->context.graph().input_specs()[input].shape;
    auto taken = fitted(shape, wanted);
    if (!taken) {
        refuse(std::source_location::current(), "input {} of '{}' takes {}, 0 standing for any extent, and was given {}", input, config.model_path,
            TensorKernels::detail::shape_text(wanted), TensorKernels::detail::shape_text(shape));
    }
    return std::move(*taken);
}

HeldModel::Tensor HeldModel::output() const
{
    return m_loaded->context.tensor(m_loaded->context.graph().outputs().front());
}

std::shared_ptr<Kakshya::SignalSourceContainer> HeldModel::picture()
{
    if (!m_pixels) {
        m_pixels = std::make_unique<PixelExchange>();
    }
    return m_pixels->picture(m_loaded->context, m_loaded->context.graph().outputs().front());
}

InferenceExecutionContext* HeldModel::context() const noexcept { return m_loaded ? &m_loaded->context : nullptr; }

void HeldModel::submit() { m_loaded->context.submit(); }

bool HeldModel::ready() const { return !m_loaded || m_loaded->context.ready(); }

bool HeldModel::take() { return m_loaded && m_loaded->context.take(); }

void HeldModel::set(const InferenceConfig& config, size_t input, const std::shared_ptr<Core::VKImage>& image)
{
    const auto& wanted = m_loaded->context.graph().input_specs()[input].shape;
    const size_t rank = wanted.size();
    const uint64_t channels = rank < 3 ? 0 : wanted[rank - 3];
    if (channels != 3 && !(channels == 1 && rank > 3)) {
        refuse(std::source_location::current(), "input {} of '{}' takes {}, 0 standing for any extent, and a picture is [1, 3, height, width], or [1, 1, height, width] in grey",
            input, config.model_path, TensorKernels::detail::shape_text(wanted));
    }
    PixelLayout layout = config.pixels;
    layout.width = layout.width == 0 ? static_cast<uint32_t>(wanted[rank - 1]) : layout.width;
    layout.height = layout.height == 0 ? static_cast<uint32_t>(wanted[rank - 2]) : layout.height;
    if (!m_pixels) {
        m_pixels = std::make_unique<PixelExchange>();
    }
    set(config, input, m_pixels->tensor(image, layout, static_cast<uint32_t>(channels)));
}

void HeldModel::set(const InferenceConfig& config, size_t input, const std::vector<uint64_t>& shape, std::span<const float> values)
{
    auto taken = prepare(config, input, shape);
    m_loaded->context.set(m_loaded->context.graph().inputs()[input], std::move(taken), values);
}

void HeldModel::set(const InferenceConfig& config, size_t input, const Tensor& tensor)
{
    if (!tensor->device_work()) {
        if (!tensor->view()) {
            refuse(std::source_location::current(), "the tensor holds nothing that can be read");
        }
        if (const std::string why = Kakshya::diagnose_conversion(tensor->spec(), Kakshya::TensorDType::of<float>()); !why.empty()) {
            refuse(std::source_location::current(), "the tensor cannot become float32: {}", why);
        }
    }
    auto taken = prepare(config, input, tensor->spec().shape);
    m_loaded->context.set(m_loaded->context.graph().inputs()[input], std::move(taken), tensor);
}

void HeldModel::set(const InferenceConfig& config, size_t input, const FloatChannels& channels)
{
    if (channels.empty() || std::ranges::any_of(channels, [&](const auto& channel) { return channel.size() != channels.front().size(); })) {
        refuse(std::source_location::current(), "the channels are not of one length");
    }
    if (channels.size() == 1) {
        set(config, input, { 1, channels.front().size() }, channels.front());
        return;
    }
    std::vector<float> values;
    values.reserve(channels.size() * channels.front().size());
    for (const auto& channel : channels) {
        values.insert(values.end(), channel.begin(), channel.end());
    }
    set(config, input, { channels.size(), channels.front().size() }, values);
}

void HeldModel::record() { m_loaded->context.record(); }

} // namespace MayaFlux::Yantra::detail
