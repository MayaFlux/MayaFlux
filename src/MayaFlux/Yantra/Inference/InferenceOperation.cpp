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
    bool keeps_state {};
    std::optional<InferenceGraph::Stream> stream;
    std::vector<std::string> inside;
    /** Every input of the model, those that are carried among them, and the shape each was declared with. */
    std::vector<InferenceGraph::Value> inputs;
    std::vector<Shape> shapes;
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

void HeldModel::carry(size_t input, size_t output)
{
    std::erase_if(m_carried, [input](const auto& carried) { return carried.first == input; });
    m_carried.emplace_back(input, output);
    m_loaded.reset();
}

void HeldModel::stream(size_t input, InferenceGraph::Stream settings)
{
    std::erase_if(m_streams, [input](const auto& streamed) { return streamed.first == input; });
    m_streams.emplace_back(input, settings);
    m_loaded.reset();
}

bool HeldModel::is_streamed(size_t input) const
{
    const auto& streamed = m_loaded->context.graph().streamed();
    return streamed && std::ranges::contains(streamed->every(), m_loaded->inputs[input].index, [](const auto& along) { return along.input.index; });
}

bool HeldModel::is_taken(size_t input) const
{
    return std::ranges::contains(m_fed, input) || std::ranges::contains(m_carried, input, &std::pair<size_t, size_t>::first);
}

const std::vector<uint64_t>& HeldModel::wanted_by(size_t input) const { return m_loaded->shapes[input]; }

void HeldModel::check(const InferenceConfig& config, const std::vector<Shape>& inputs, size_t outputs) const
{
    for (const size_t fed : m_fed) {
        if (fed >= inputs.size()) {
            refuse(std::source_location::current(), "input {} is fed, and '{}' has {}", fed, config.model_path, inputs.size());
        }
    }
    for (const auto& [input, output] : m_carried) {
        if (input >= inputs.size() || output >= outputs || std::ranges::contains(m_fed, input)) {
            refuse(std::source_location::current(), "input {} is to be output {} of the run before, and '{}' has {} inputs and {} outputs, or the input is fed as well",
                input, output, config.model_path, inputs.size(), outputs);
        }
    }
    std::string open;
    size_t left = 0;
    for (size_t input = 0; input < inputs.size(); ++input) {
        if (!is_taken(input)) {
            ++left;
            open += std::format("{}{} of {}", open.empty() ? "" : ", ", input, TensorKernels::detail::shape_text(inputs[input]));
        }
    }
    if (left != 1) {
        refuse(std::source_location::current(), "'{}' has {} inputs, of which one takes the data, and feed() names a record for each of the others or carry() an output. Not fed: {}",
            config.model_path, inputs.size(), open.empty() ? "none" : open);
    }
    if (!m_any_outputs && outputs != 1) {
        refuse(std::source_location::current(), "'{}' has {} outputs, and this operation gives one; attach() leaves the others on the facets",
            config.model_path, outputs);
    }
}

void HeldModel::load(const InferenceConfig& config)
{
    const std::string& path = config.model_path;
    if (m_loaded && m_loaded->path == path && m_loaded->keeps_state == config.keeps_state && m_loaded->stream == config.stream && m_loaded->inside == config.inside && m_loaded->context.graph().halves_weights() == config.half_weights) {
        check(config, m_loaded->shapes, m_loaded->context.graph().outputs().size());
        return;
    }
    m_loaded.reset();
    if (path.empty()) {
        refuse(std::source_location::current(), "no model is named; set model_path to a .pt2 file");
    }
    const bool again = config.stream && config.stream->context > 0;
    const bool goes_on = (config.keeps_state || config.stream || !m_streams.empty()) && !again;
    auto model = read_exported_model(path, goes_on ? InferenceGraph::StateUse::Carried : InferenceGraph::StateUse::Fresh, config.inside);
    if (!model) {
        refuse(std::source_location::current(), "{}", model.error());
    }
    auto& graph = model->graph;
    const std::vector<InferenceGraph::Value> inputs = graph.inputs();
    std::vector<Shape> shapes;
    std::ranges::transform(graph.input_specs(), std::back_inserter(shapes), &Kakshya::TensorSpec::shape);
    check(config, shapes, graph.outputs().size());
    for (const auto& [input, output] : m_carried) {
        graph.carry(inputs[input], graph.outputs()[output]);
    }
    std::vector<InferenceGraph::StreamedInput::Along> streams;
    if (config.stream) {
        streams.push_back({ .input = inputs[data_input()], .settings = *config.stream });
    }
    for (const auto& [input, settings] : m_streams) {
        if (!std::ranges::contains(m_fed, input) || input >= inputs.size()) {
            refuse(std::source_location::current(), "input {} is a stream beside the data, and is not fed", input);
        }
        streams.push_back({ .input = inputs[input], .settings = settings });
    }
    for (auto& [input, settings] : streams) {
        if (settings.hop_size != 0) {
            continue;
        }
        const auto worked_out = graph.stream_settings(input);
        if (!worked_out) {
            refuse(std::source_location::current(), "'{}' is given no hop_size, and {}", path, worked_out.error());
        }
        const uint32_t most = settings.max_results;
        settings = *worked_out;
        settings.max_results = most;
    }
    if (!streams.empty()) {
        try {
            graph.stream(streams);
        } catch (const std::invalid_argument& why) {
            refuse(std::source_location::current(), "'{}': {}", path, why.what());
        }
    }
    graph.halve_weights(config.half_weights);
    m_loaded = std::unique_ptr<Loaded>(new Loaded { .path = path, .keeps_state = config.keeps_state, .stream = config.stream, .inside = config.inside, .inputs = inputs, .shapes = std::move(shapes), .context = InferenceExecutionContext(*model, m_recording) });
    m_restarts = false;
    ++m_loads;
}

size_t HeldModel::data_input() const
{
    size_t input = 0;
    while (is_taken(input)) {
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
    const auto& wanted = wanted_by(input);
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
    auto wanted = wanted_by(input);
    if (is_streamed(input)) {
        for (const auto& along : m_loaded->context.graph().streamed()->every()) {
            if (along.input.index == m_loaded->inputs[input].index) {
                wanted[*along.settings.axis] = 1;
                std::ranges::rotate(wanted.begin(), wanted.begin() + *along.settings.axis, wanted.begin() + *along.settings.axis + 1);
            }
        }
    }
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
    if (is_streamed(input)) {
        const auto several = std::ranges::count_if(shape, [](uint64_t extent) { return extent != 1; });
        if (several <= 1 && std::ranges::count_if(wanted_by(input), [](uint64_t extent) { return extent != 1; }) <= 1) {
            m_loaded->context.append(m_loaded->inputs[input], values);
        } else {
            m_loaded->context.append(m_loaded->inputs[input],
                std::make_shared<Kakshya::TensorContainer>(*Kakshya::TensorData::from_values<float>(std::vector<float>(values.begin(), values.end()), shape)));
        }
        return;
    }
    auto taken = prepare(config, input, shape);
    m_loaded->context.set(m_loaded->inputs[input], std::move(taken), values);
}

void HeldModel::set_list(const InferenceConfig& config, size_t input, std::span<const float> values)
{
    Shape shape = wanted_by(input);
    uint64_t fixed = 1;
    std::ranges::for_each(shape, [&](uint64_t extent) { fixed *= extent == 0 ? 1 : extent; });
    const auto open = std::ranges::find(shape, 0U);
    if (open != shape.end() && std::ranges::count(shape, 0U) == 1 && values.size() % fixed == 0) {
        *open = values.size() / fixed;
    } else if (open != shape.end() || fixed != values.size()) {
        shape = { values.size() };
    }
    set(config, input, shape, values);
}

LayerResults HeldModel::layers() const
{
    LayerResults out;
    const auto& context = m_loaded->context;
    for (const auto& name : m_loaded->inside) {
        auto& layer = out.layers.emplace_back(name);
        std::ranges::transform(context.graph().named(name), std::back_inserter(layer.values), [&](InferenceGraph::Value value) { return context.tensor(value); });
    }
    return out;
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
    if (is_streamed(input)) {
        m_loaded->context.append(m_loaded->inputs[input], tensor);
        return;
    }
    auto taken = prepare(config, input, tensor->spec().shape);
    m_loaded->context.set(m_loaded->inputs[input], std::move(taken), tensor);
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

bool HeldModel::record()
{
    auto& context = m_loaded->context;
    const bool ends = std::exchange(m_ends, false);
    if (context.graph().streamed()) {
        const uint64_t first = context.next_result();
        const size_t count = context.advance(std::span<const float> {}, ends);
        m_results = StreamedResults { .first = first, .count = count };
        if (count == 0) {
            return false;
        }
    } else {
        m_results.reset();
    }
    context.record();
    return true;
}

void HeldModel::begin(const InferenceConfig& config)
{
    auto& context = m_loaded->context;
    const bool streams = context.graph().streamed().has_value();
    const bool carries = context.graph().states().size() > context.graph().fresh_states().size();
    const bool restarts = std::exchange(m_restarts, false);
    if ((restarts && (carries || streams)) || (carries && !streams && !config.keeps_state && m_carried.empty())) {
        context.reset_state();
    }
}

} // namespace MayaFlux::Yantra::detail
