#include "HubertPhonemeModel.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/InferenceExecutionContext.hpp"

namespace MayaFlux::Yantra {

namespace {

    using TensorKernels::Activation;
    using TensorKernels::NormAffine;
    using TensorKernels::TensorRequirement;

    constexpr uint32_t k_feature_layers = 7;
    constexpr uint32_t k_features = 512;
    constexpr uint32_t k_width = HubertPhonemeModel::hidden_width;
    constexpr uint32_t k_expanded = 3072;
    constexpr uint32_t k_blocks = 12;
    constexpr uint32_t k_heads = 12;
    constexpr uint32_t k_position_kernel = 128;
    constexpr uint32_t k_position_groups = 16;
    constexpr uint32_t k_classes = HubertPhonemeModel::classes;
    constexpr float k_norm_epsilon = 1.0e-5F;
    constexpr double k_input_epsilon = 1.0e-7;

    constexpr std::array<uint32_t, k_feature_layers> k_feature_kernels { 10, 3, 3, 3, 3, 2, 2 };
    constexpr std::array<uint32_t, k_feature_layers> k_feature_strides { 5, 2, 2, 2, 2, 2, 2 };

    static_assert(Reflect::enum_count<Phoneme>() == HubertPhonemeModel::phonemes);

    constexpr std::array<std::string_view, k_classes> k_labels = [] {
        std::array<std::string_view, k_classes> out {};
        for (const auto phoneme : Reflect::get_enum_values<Phoneme>()) {
            out[static_cast<size_t>(phoneme)] = Reflect::enum_to_string(phoneme);
        }
        out[HubertPhonemeModel::phonemes] = "[UNK]";
        out[HubertPhonemeModel::blank_class] = "[PAD]";
        out[HubertPhonemeModel::blank_class + 1] = "<s>";
        out[HubertPhonemeModel::blank_class + 2] = "</s>";
        return out;
    }();

    constexpr std::array<uint32_t, 15> k_vowels { 0, 1, 2, 3, 4, 5, 10, 11, 12, 16, 17, 24, 25, 32, 33 };

    constexpr std::array<PhonemeFamily, k_classes> k_families = [] {
        std::array<PhonemeFamily, k_classes> out {};
        for (const auto phoneme : Reflect::get_enum_values<Phoneme>()) {
            out[static_cast<size_t>(phoneme)] = family_of(phoneme);
        }
        return out;
    }();

    enum Position : size_t {
        PositionGain,
        PositionDirection,
        PositionCount
    };

    TensorKernels::Conv1d feature_layer(uint32_t index)
    {
        return {
            .c_in = index == 0 ? 1U : k_features,
            .c_out = k_features,
            .kernel = k_feature_kernels[index],
            .stride = k_feature_strides[index],
            .activation = index == 0 ? Activation::None : Activation::Gelu,
        };
    }

    std::vector<TensorRequirement> position_specs()
    {
        return {
            { "hubert.encoder.pos_conv_embed.conv.weight_g", { 1, 1, k_position_kernel } },
            { "hubert.encoder.pos_conv_embed.conv.weight_v", { k_width, k_width / k_position_groups, k_position_kernel } },
        };
    }

    /**
     * The position weights the convolution runs with: each kernel tap's direction scaled to that tap's gain, the
     * norm of a tap taken over every output and input channel.
     */
    std::vector<float> fold_position_weights(const TensorKernels::PackedWeights& packed)
    {
        const size_t rows = packed.offsets.size() > PositionDirection
            ? (packed.values.size() - packed.offsets[PositionDirection]) / k_position_kernel
            : 0;
        const float* gain = packed.values.data() + packed.offsets[PositionGain];
        const float* direction = packed.values.data() + packed.offsets[PositionDirection];

        std::array<double, k_position_kernel> norms {};
        for (size_t row = 0; row < rows; ++row) {
            for (size_t tap = 0; tap < k_position_kernel; ++tap) {
                const double value = direction[row * k_position_kernel + tap];
                norms[tap] += value * value;
            }
        }
        std::vector<float> folded(rows * k_position_kernel);
        for (size_t row = 0; row < rows; ++row) {
            for (size_t tap = 0; tap < k_position_kernel; ++tap) {
                const double norm = std::sqrt(norms[tap]);
                folded[row * k_position_kernel + tap] = norm > 0.0
                    ? static_cast<float>(static_cast<double>(gain[tap]) * direction[row * k_position_kernel + tap] / norm)
                    : 0.0F;
            }
        }
        return folded;
    }

    std::vector<float> frame_major(const std::vector<float>& rows, size_t channels, size_t frames)
    {
        std::vector<float> out(rows.size());
        for (size_t channel = 0; channel < channels; ++channel) {
            for (size_t frame = 0; frame < frames; ++frame) {
                out[frame * channels + channel] = rows[channel * frames + frame];
            }
        }
        return out;
    }

    /** The network over one utterance, its outputs [1, channels, frames]. */
    struct HubertGraph {
        using Value = InferenceGraph::Value;
        using Weight = InferenceGraph::Weight;

        InferenceGraph graph;
        Value audio;
        Value hidden;
        Value posteriors;

        /** @param position The folded position weights, or nullopt for a graph that only lists what the checkpoint has to hold. */
        explicit HubertGraph(std::optional<Kakshya::TensorData> position)
        {
            audio = graph.input(Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), { 1, 1, 0 }));
            Value value = audio;
            for (uint32_t i = 0; i < k_feature_layers; ++i) {
                const std::string prefix = std::format("hubert.feature_extractor.conv_layers.{}.", i);
                const auto layer = feature_layer(i);
                value = graph.add(layer, { value }, { weight(prefix + "conv.weight", { layer.c_out, layer.c_in, layer.kernel }) });
                if (i == 0) {
                    value = graph.add(TensorKernels::Normalize { .axis = 2, .epsilon = k_norm_epsilon, .affine = NormAffine::Outer, .activation = Activation::Gelu },
                        { value }, pair(prefix + "layer_norm", { k_features }));
                }
            }
            value = norm(value, "hubert.feature_projection.layer_norm", k_features);
            value = dense(value, "hubert.feature_projection.projection", k_features, k_width);

            const auto taps = position ? graph.weight(std::move(*position)) : graph.weight(position_specs()[PositionDirection]);
            const auto positional = graph.add(
                TensorKernels::GroupedConv1d { .c_in = k_width, .c_out = k_width, .kernel = k_position_kernel, .groups = k_position_groups, .pad = k_position_kernel / 2, .trim = 1, .activation = Activation::Gelu },
                { value }, { taps, weight("hubert.encoder.pos_conv_embed.conv.bias", { k_width }) });
            value = norm(graph.add(TensorKernels::Add {}, { value, positional }), "hubert.encoder.layer_norm", k_width);

            for (uint32_t block = 0; block < k_blocks; ++block) {
                value = encoder(value, std::format("hubert.encoder.layers.{}.", block));
            }
            hidden = value;
            posteriors = graph.add(TensorKernels::Softmax { .axis = 1 }, { dense(hidden, "lm_head", k_width, k_classes) });
            graph.keep(hidden);
            graph.output(posteriors);
        }

    private:
        Weight weight(std::string name, std::vector<uint64_t> shape)
        {
            return graph.weight(TensorRequirement { std::move(name), std::move(shape) });
        }

        std::vector<Weight> pair(const std::string& name, const std::vector<uint64_t>& shape)
        {
            const auto first = weight(name + ".weight", shape);
            return { first, weight(name + ".bias", { shape.front() }) };
        }

        Value norm(Value from, const std::string& name, uint32_t width)
        {
            return graph.add(TensorKernels::Normalize { .axis = 1, .epsilon = k_norm_epsilon }, { from }, pair(name, { width }));
        }

        Value dense(Value from, const std::string& name, uint32_t in, uint32_t out, Activation activation = Activation::None)
        {
            return graph.add(TensorKernels::Linear { .in = in, .out = out, .activation = activation }, { from }, pair(name, { out, in }));
        }

        Value encoder(Value from, const std::string& prefix)
        {
            const Value q = dense(from, prefix + "attention.q_proj", k_width, k_width);
            const Value k = dense(from, prefix + "attention.k_proj", k_width, k_width);
            const Value v = dense(from, prefix + "attention.v_proj", k_width, k_width);
            const Value scores = graph.add(TensorKernels::Softmax { .axis = 3 }, { graph.add(TensorKernels::AttentionScores { .heads = k_heads }, { q, k }) });
            const Value mixed = dense(graph.add(TensorKernels::AttentionMix {}, { scores, v }), prefix + "attention.out_proj", k_width, k_width);
            const Value attended = norm(graph.add(TensorKernels::Add {}, { from, mixed }), prefix + "layer_norm", k_width);
            const Value wide = dense(attended, prefix + "feed_forward.intermediate_dense", k_width, k_expanded, Activation::Gelu);
            const Value narrow = dense(wide, prefix + "feed_forward.output_dense", k_expanded, k_width);
            return norm(graph.add(TensorKernels::Add {}, { attended, narrow }), prefix + "final_layer_norm", k_width);
        }
    };

    HubertGraph make_graph(const Kakshya::TensorSet& weights)
    {
        const auto packed = TensorKernels::pack_weights(weights, position_specs());
        if (!packed) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "HubertPhonemeModel: {}", packed.error());
        }
        return HubertGraph(Kakshya::TensorData::from_values<float>(fold_position_weights(*packed), position_specs()[PositionDirection].shape));
    }

}

struct HubertPhonemeModel::Impl {
    HubertGraph network;
    InferenceExecutionContext context;
    size_t resident { 0 };
    std::optional<size_t> outstanding;

    Impl(const Kakshya::TensorSet& weights, std::shared_ptr<GpuDispatchRecorder> shared)
        : network(make_graph(weights))
        , context(network.graph, weights, std::move(shared))
    {
    }

    void refuse_outstanding() const
    {
        if (outstanding) {
            error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "HubertPhonemeModel: an earlier submit has not been collected");
        }
    }

    [[nodiscard]] SharedSlot buffer(InferenceGraph::Value value)
    {
        if (!context.slot(value)) {
            context.set(network.audio, { 1, 1, frame_span }, std::vector<float>(frame_span, 0.0F));
            context.prepare();
        }
        return context.slot(value);
    }

    void upload_normalised(std::span<const float> samples)
    {
        double sum = 0.0;
        for (const float sample : samples) {
            sum += sample;
        }
        const double mean = sum / static_cast<double>(samples.size());
        double square = 0.0;
        for (const float sample : samples) {
            square += (sample - mean) * (sample - mean);
        }
        const double scale = 1.0 / std::sqrt(square / static_cast<double>(samples.size()) + k_input_epsilon);

        std::vector<float> normalised(samples.size());
        for (size_t i = 0; i < samples.size(); ++i) {
            normalised[i] = static_cast<float>((samples[i] - mean) * scale);
        }
        context.set(network.audio, { 1, 1, normalised.size() }, normalised);
    }

    [[nodiscard]] std::vector<float> read_posteriors()
    {
        return frame_major(context.read(network.posteriors), k_classes, resident);
    }

    [[nodiscard]] size_t record(std::span<const float> samples)
    {
        upload_normalised(samples);
        context.record();
        resident = frame_count(samples.size());
        return resident;
    }
};

std::string HubertPhonemeModel::diagnose(const Kakshya::TensorSet& weights)
{
    static const HubertGraph listed { std::nullopt };
    if (std::string reason = InferenceExecutionContext::diagnose(listed.graph, weights); !reason.empty()) {
        return reason;
    }
    return TensorKernels::check_tensors(weights, position_specs());
}

std::string_view HubertPhonemeModel::label(uint32_t index) noexcept
{
    return index < k_labels.size() ? k_labels[index] : std::string_view {};
}

bool HubertPhonemeModel::is_vowel(uint32_t index) noexcept
{
    return std::ranges::find(k_vowels, index) != k_vowels.end();
}

PhonemeVocabulary HubertPhonemeModel::vocabulary() noexcept
{
    return { k_labels, phonemes, blank_class, k_vowels, k_families };
}

uint32_t HubertPhonemeModel::frame_count(size_t samples) noexcept
{
    if (samples < frame_span || samples > std::numeric_limits<uint32_t>::max()) {
        return 0;
    }
    auto length = static_cast<uint32_t>(samples);
    for (uint32_t i = 0; i < k_feature_layers; ++i) {
        length = TensorKernels::conv1d_length(feature_layer(i), length);
    }
    return length;
}

HubertPhonemeModel::HubertPhonemeModel(const Kakshya::TensorSet& weights)
    : HubertPhonemeModel(weights, nullptr)
{
}

HubertPhonemeModel::HubertPhonemeModel(const Kakshya::TensorSet& weights, std::shared_ptr<GpuDispatchRecorder> recording)
{
    if (const std::string reason = diagnose(weights); !reason.empty()) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "HubertPhonemeModel: {}", reason);
    }
    m_impl = std::make_unique<Impl>(weights, std::move(recording));
}

HubertPhonemeModel::~HubertPhonemeModel() = default;

namespace {

    void check_length(size_t samples)
    {
        if (samples > HubertPhonemeModel::max_samples) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(),
                "HubertPhonemeModel: an utterance of {} samples is longer than the {} one call accepts; run it in pieces, for instance the intervals a voice activity analysis gives",
                samples, HubertPhonemeModel::max_samples);
        }
    }

}

std::vector<float> HubertPhonemeModel::process(std::span<const float> samples)
{
    m_impl->refuse_outstanding();
    check_length(samples.size());
    if (samples.size() < frame_span) {
        m_impl->resident = 0;
        return {};
    }
    static_cast<void>(m_impl->record(samples));
    return m_impl->read_posteriors();
}

bool HubertPhonemeModel::submit(std::span<const float> samples)
{
    if (m_impl->outstanding) {
        return false;
    }
    check_length(samples.size());
    size_t frames = 0;
    if (samples.size() < frame_span) {
        m_impl->resident = 0;
    } else {
        frames = m_impl->record(samples);
        m_impl->context.submit();
    }
    m_impl->outstanding = frames;
    return true;
}

bool HubertPhonemeModel::ready() const
{
    return m_impl->context.ready();
}

std::optional<std::vector<float>> HubertPhonemeModel::collect()
{
    if (!m_impl->outstanding || (*m_impl->outstanding > 0 && !m_impl->context.take())) {
        return std::nullopt;
    }
    const size_t frames = *std::exchange(m_impl->outstanding, std::nullopt);
    return frames > 0 ? m_impl->read_posteriors() : std::vector<float> {};
}

std::vector<float> HubertPhonemeModel::hidden_states()
{
    const size_t frames = m_impl->resident;
    if (frames == 0) {
        return {};
    }
    return frame_major(m_impl->context.read(m_impl->network.hidden), hidden_width, frames);
}

size_t HubertPhonemeModel::resident_frames() const noexcept
{
    return m_impl->resident;
}

SharedSlot HubertPhonemeModel::posterior_buffer()
{
    return m_impl->buffer(m_impl->network.posteriors);
}

SharedSlot HubertPhonemeModel::hidden_buffer()
{
    return m_impl->buffer(m_impl->network.hidden);
}

} // namespace MayaFlux::Yantra
