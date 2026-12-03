#include "SwiftF0Model.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/InferenceRuntime.hpp"
#include "MayaFlux/Yantra/Executors/TensorKernels/Stages.hpp"
#include "MayaFlux/Yantra/Executors/TensorKernels/Weights.hpp"

namespace MayaFlux::Yantra {

namespace {

    using TensorKernels::Activation;
    using TensorKernels::TensorRequirement;

    constexpr double k_min_hz = 46.875;
    constexpr double k_max_hz = 2093.75;
    constexpr std::array<uint32_t, 3> k_windows { 1024, 2048, 512 };
    constexpr uint32_t k_largest_window = 2048;
    constexpr uint32_t k_rows = 128;
    constexpr uint32_t k_channels = 12;
    constexpr uint32_t k_projected = 4;
    constexpr uint32_t k_head_inputs = 8;
    constexpr uint32_t k_head_used = k_projected + 1;
    constexpr uint32_t k_head_width = 16;
    constexpr uint32_t k_time_context = 7;
    constexpr size_t k_max_frames = 512;
    constexpr float k_log_floor = 1.0e-8F;

    constexpr uint32_t k_feature_stride = 3 * k_rows;
    constexpr uint32_t k_hidden_stride = k_channels * k_rows;

    static_assert(SwiftF0Model::lookahead_samples
        == k_time_context * SwiftF0Model::hop + k_largest_window / 2);

    double bins_per_octave()
    {
        return (SwiftF0Model::bins - 1) / std::log2(k_max_hz / k_min_hz);
    }

    struct BlockShape {
        uint32_t freq_width;
        uint32_t time_width;
        uint32_t harmonic;
        uint32_t dilation;
    };

    constexpr std::array<BlockShape, 6> k_blocks { {
        { 7, 3, 0, 1 },
        { 7, 1, 2, 0 },
        { 5, 1, 3, 0 },
        { 3, 1, 5, 0 },
        { 3, 1, 7, 0 },
        { 7, 3, 0, 2 },
    } };

    uint32_t block_dilation(const BlockShape& shape)
    {
        return shape.harmonic == 0
            ? shape.dilation
            : static_cast<uint32_t>(std::lround(bins_per_octave() * std::log2(static_cast<double>(shape.harmonic))));
    }

    void require_norm(std::vector<TensorRequirement>& specs, const std::string& prefix, uint64_t channels)
    {
        for (const char* field : { "weight", "bias", "running_mean", "running_var" }) {
            specs.push_back({ prefix + "." + field, { channels } });
        }
    }

    std::vector<TensorRequirement> requirements()
    {
        std::vector<TensorRequirement> specs;
        specs.push_back({ "stem.0.weight", { k_channels, 3, 3, 2 } });
        require_norm(specs, "stem.1", k_channels);
        for (size_t b = 0; b < k_blocks.size(); ++b) {
            const auto& shape = k_blocks[b];
            for (const char* layer : { "1", "2" }) {
                specs.push_back({ std::format("blocks.{}.c{}.weight", b, layer),
                    { k_channels, k_channels, shape.freq_width, shape.time_width / 2 + 1 } });
                require_norm(specs, std::format("blocks.{}.n{}", b, layer), k_channels);
            }
        }
        specs.push_back({ "proj.0.weight", { k_projected, k_channels, 3, 2 } });
        require_norm(specs, "proj.1", k_projected);
        specs.push_back({ "pitch.weight", { 1, k_projected, 1, 1 } });
        specs.push_back({ "pitch.bias", { 1 } });
        specs.push_back({ "correctness_proj.weight", { k_projected, k_projected, 5, 1 } });
        specs.push_back({ "correctness_proj.bias", { k_projected } });
        specs.push_back({ "correctness_head.0.weight", { k_head_width, k_head_used, 2 } });
        specs.push_back({ "correctness_head.0.bias", { k_head_width } });
        require_norm(specs, "correctness_head.1", k_head_width);
        specs.push_back({ "correctness_head.3.weight", { 1, k_head_width, 1 } });
        specs.push_back({ "correctness_head.3.bias", { 1 } });
        return specs;
    }

    /** Offsets into the derived weights of one convolution: the centre time plane, the neighbour plane and the bias. */
    struct Layer {
        TensorKernels::Conv1d conv;
        size_t centre {};
        std::optional<size_t> neighbour;
        std::optional<size_t> bias;
    };

    struct Spectrogram {
        uint32_t window {};
        uint32_t bins {};
        size_t basis {};
        size_t filters {};
    };

    /** The weights the kernels read: the transforms built here and the checkpoint's, with batch norm folded in. */
    struct Network {
        std::vector<float> values;
        std::array<Spectrogram, 3> spectrograms;
        Layer stem;
        std::array<std::array<Layer, 2>, 6> blocks;
        Layer proj;
        Layer pitch;
        Layer correctness;
        Layer head;
        Layer tail;

        size_t append(std::span<const float> data)
        {
            values.resize((values.size() + 3) / 4 * 4, 0.0F);
            const size_t offset = values.size();
            values.insert(values.end(), data.begin(), data.end());
            return offset;
        }
    };

    Spectrogram build_spectrogram(Network& net, uint32_t window)
    {
        const uint32_t linear = window / 2 + 1;

        std::vector<float> basis(static_cast<size_t>(2) * linear * window);
        for (uint32_t k = 0; k < linear; ++k) {
            for (uint32_t n = 0; n < window; ++n) {
                const double hann = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * n / window));
                const double angle = 2.0 * std::numbers::pi * ((static_cast<uint64_t>(k) * n) % window) / window;
                basis[static_cast<size_t>(k) * window + n] = static_cast<float>(hann * std::cos(angle));
                basis[static_cast<size_t>(linear + k) * window + n] = static_cast<float>(hann * std::sin(angle));
            }
        }

        std::array<double, k_rows> centres {};
        for (uint32_t i = 0; i < k_rows; ++i) {
            centres[i] = k_min_hz * std::pow(2.0, i / bins_per_octave());
        }
        constexpr double gap_floor = 1.0e-9;
        std::vector<float> filters(static_cast<size_t>(k_rows) * linear, 0.0F);
        for (uint32_t i = 0; i < k_rows; ++i) {
            const double centre = centres[i];
            const double low = i > 0 ? centres[i - 1] : centre * centre / centres[1];
            const double high = i < k_rows - 1 ? centres[i + 1] : centre * centre / centres[k_rows - 2];
            std::vector<double> triangle(linear);
            double sum = 0.0;
            for (uint32_t f = 0; f < linear; ++f) {
                const double hz = (SwiftF0Model::sample_rate / 2.0) * f / (linear - 1);
                triangle[f] = std::max(std::min((hz - low) / (centre - low + gap_floor), (high - hz) / (high - centre + gap_floor)), 0.0);
                sum += triangle[f];
            }
            if (sum < 1.0e-6) {
                const auto nearest = static_cast<uint32_t>(std::lround(centre / ((SwiftF0Model::sample_rate / 2.0) / (linear - 1))));
                filters[static_cast<size_t>(i) * linear + std::min(nearest, linear - 1)] = 1.0F;
                continue;
            }
            for (uint32_t f = 0; f < linear; ++f) {
                filters[static_cast<size_t>(i) * linear + f] = static_cast<float>(triangle[f] / sum);
            }
        }

        return { .window = window, .bins = linear, .basis = net.append(basis), .filters = net.append(filters) };
    }

    class Checkpoint {
    public:
        explicit Checkpoint(const TensorKernels::PackedWeights& packed)
            : m_packed(packed)
            , m_specs(requirements())
        {
        }

        [[nodiscard]] std::vector<float> read(const std::string& name) const
        {
            for (size_t i = 0; i < m_specs.size(); ++i) {
                if (m_specs[i].name == name) {
                    const auto first = m_packed.values.begin() + static_cast<std::ptrdiff_t>(m_packed.offsets[i]);
                    const auto count = TensorKernels::detail::element_count(m_specs[i].shape);
                    return { first, first + static_cast<std::ptrdiff_t>(count) };
                }
            }
            return {};
        }

    private:
        const TensorKernels::PackedWeights& m_packed;
        std::vector<TensorRequirement> m_specs;
    };

    /** One time plane of weights stored [out, in, kernel, planes], with inputs past in padded with zero weights. */
    std::vector<float> plane(const std::vector<float>& stored, uint32_t out, uint32_t in, uint32_t kernel,
        uint32_t planes, uint32_t index, uint32_t padded_in)
    {
        std::vector<float> weights(static_cast<size_t>(out) * padded_in * kernel, 0.0F);
        for (uint32_t o = 0; o < out; ++o) {
            for (uint32_t i = 0; i < in; ++i) {
                for (uint32_t k = 0; k < kernel; ++k) {
                    weights[(static_cast<size_t>(o) * padded_in + i) * kernel + k]
                        = stored[((static_cast<size_t>(o) * in + i) * kernel + k) * planes + index];
                }
            }
        }
        return weights;
    }

    struct LayerSource {
        std::string weight;
        std::string norm;
        std::string bias;
        uint32_t in {};
        uint32_t out {};
        uint32_t kernel { 1 };
        uint32_t planes { 1 };
        uint32_t padded_in {};
        uint32_t dilation { 1 };
    };

    Layer build_layer(Network& net, const Checkpoint& checkpoint, const LayerSource& source)
    {
        const uint32_t padded_in = source.padded_in ? source.padded_in : source.in;
        const auto stored = checkpoint.read(source.weight);
        auto centre = plane(stored, source.out, source.in, source.kernel, source.planes, 0, padded_in);
        std::vector<float> neighbour;
        if (source.planes > 1) {
            neighbour = plane(stored, source.out, source.in, source.kernel, source.planes, 1, padded_in);
        }
        std::vector<float> bias = source.bias.empty() ? std::vector<float> {} : checkpoint.read(source.bias);

        if (!source.norm.empty()) {
            const auto gamma = checkpoint.read(source.norm + ".weight");
            const auto beta = checkpoint.read(source.norm + ".bias");
            const auto mean = checkpoint.read(source.norm + ".running_mean");
            const auto variance = checkpoint.read(source.norm + ".running_var");
            bias.resize(source.out, 0.0F);
            TensorKernels::fold_batch_norm(centre, bias, gamma, beta, mean, variance);
            if (!neighbour.empty()) {
                TensorKernels::fold_batch_norm(neighbour, {}, gamma, beta, mean, variance);
            }
        }

        Layer layer;
        layer.conv = { .c_in = padded_in, .c_out = source.out, .kernel = source.kernel,
            .pad = source.dilation * (source.kernel / 2), .dilation = source.dilation };
        layer.centre = net.append(centre);
        if (!neighbour.empty()) {
            layer.neighbour = net.append(neighbour);
        }
        if (!bias.empty()) {
            layer.bias = net.append(bias);
        }
        return layer;
    }

    Network build_network(const TensorKernels::PackedWeights& packed)
    {
        const Checkpoint checkpoint(packed);
        Network net;
        for (size_t i = 0; i < k_windows.size(); ++i) {
            net.spectrograms[i] = build_spectrogram(net, k_windows[i]);
        }
        net.stem = build_layer(net, checkpoint, { .weight = "stem.0.weight", .norm = "stem.1", .in = 3, .out = k_channels, .kernel = 3, .planes = 2 });
        for (size_t b = 0; b < k_blocks.size(); ++b) {
            const auto& shape = k_blocks[b];
            for (uint32_t i = 0; i < 2; ++i) {
                net.blocks[b][i] = build_layer(net, checkpoint,
                    { .weight = std::format("blocks.{}.c{}.weight", b, i + 1), .norm = std::format("blocks.{}.n{}", b, i + 1),
                        .in = k_channels, .out = k_channels, .kernel = shape.freq_width, .planes = shape.time_width / 2 + 1,
                        .dilation = block_dilation(shape) });
            }
        }
        net.proj = build_layer(net, checkpoint, { .weight = "proj.0.weight", .norm = "proj.1", .in = k_channels, .out = k_projected, .kernel = 3, .planes = 2 });
        net.pitch = build_layer(net, checkpoint, { .weight = "pitch.weight", .bias = "pitch.bias", .in = k_projected, .out = 1 });
        net.correctness = build_layer(net, checkpoint, { .weight = "correctness_proj.weight", .bias = "correctness_proj.bias", .in = k_projected, .out = k_projected, .kernel = 5 });
        net.head = build_layer(net, checkpoint,
            { .weight = "correctness_head.0.weight", .norm = "correctness_head.1", .bias = "correctness_head.0.bias",
                .in = k_head_used, .out = k_head_width, .planes = 2, .padded_in = k_head_inputs });
        net.tail = build_layer(net, checkpoint, { .weight = "correctness_head.3.weight", .bias = "correctness_head.3.bias", .in = k_head_width, .out = 1 });
        return net;
    }

    enum Buffer : uint32_t {
        Audio,
        Frames,
        Spectrum,
        Magnitude,
        Banded,
        Features,
        Hidden,
        Between,
        Neighbours,
        Centre,
        Sides,
        Residual,
        Projected,
        Cropped,
        Scores,
        Pooled,
        Peaks,
        Means,
        Head,
        HeadOut,
        Verdict,
        ScoresOut,
        ConfidenceOut,
        Weights
    };

    struct Batch {
        size_t first_frame {};
        size_t count {};
        size_t context_start {};
        size_t context_end {};
        bool last {};
    };

}

struct SwiftF0Model::Impl {
    InferenceRuntime runtime;
    ShaderExecutionContext<>* context;
    Network net;
    size_t capacity {};
    std::vector<float> history;
    size_t history_start { 0 };
    size_t received { 0 };
    size_t next { 0 };
    bool ending { false };
    size_t resident { 0 };

    Impl(const TensorKernels::PackedWeights& packed, std::shared_ptr<GpuDispatchRecorder> shared)
        : runtime("SwiftF0Model",
              GpuComputeConfig { .shader_path = TensorKernels::conv1d_shader, .workgroup_size = { TensorKernels::element_workgroup, 1, 1 }, .push_constant_size = sizeof(TensorKernels::Conv1dPC) },
              std::move(shared))
        , context(&runtime.context())
        , net(build_network(packed))
    {
        TensorKernels::PackedWeights derived { .values = std::move(net.values), .offsets = {} };
        TensorKernels::upload_packed_weights(*context, 0, Weights, derived);
        net.values = std::vector<float> {};
    }

    void ensure_capacity(size_t frames)
    {
        if (frames <= capacity) {
            return;
        }
        using Portal::Graphics::BufferUsageHint;
        constexpr auto type = GpuBufferBinding::ElementType::FLOAT32;
        const auto device = [&](Buffer buffer, size_t count) {
            context->ensure_shared_buffer(0, buffer, count, type, BufferUsageHint::COMPUTE);
        };
        const size_t padded = frames + 2;
        constexpr size_t linear = k_largest_window / 2 + 1;

        device(Audio, (frames - 1) * hop + k_largest_window);
        device(Frames, frames * k_largest_window);
        device(Spectrum, frames * 2 * linear);
        device(Magnitude, frames * linear);
        device(Banded, frames * k_rows);
        device(Features, padded * k_feature_stride);
        device(Hidden, padded * k_hidden_stride);
        device(Between, padded * k_hidden_stride);
        device(Neighbours, frames * k_hidden_stride);
        device(Centre, frames * k_hidden_stride);
        device(Sides, frames * k_hidden_stride);
        device(Residual, frames * k_hidden_stride);
        device(Projected, frames * k_projected * k_rows);
        device(Cropped, frames * k_projected * bins);
        device(Scores, frames * bins);
        device(Pooled, frames * k_projected * bins);
        device(Peaks, frames * k_projected);
        device(Means, frames);
        device(Head, padded * k_head_inputs);
        device(HeadOut, frames * k_head_width);
        device(Verdict, frames);
        context->ensure_shared_buffer(0, ScoresOut, std::min(frames, k_max_frames) * bins, type);
        context->ensure_shared_buffer(0, ConfidenceOut, std::min(frames, k_max_frames), type);
        capacity = frames;
    }

    void ensure_outputs()
    {
        constexpr auto type = GpuBufferBinding::ElementType::FLOAT32;
        context->ensure_shared_buffer(0, ScoresOut, bins, type);
        context->ensure_shared_buffer(0, ConfidenceOut, 1, type);
    }

    [[nodiscard]] uint64_t address(Buffer buffer) const { return runtime.address(buffer); }

    [[nodiscard]] uint64_t weight(size_t offset) const { return address(Weights) + offset * sizeof(float); }

    void append(std::span<const float> samples)
    {
        if (!samples.empty() && ending) {
            error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "SwiftF0Model: the stream is ending; collect its last frames or reset before adding samples");
        }
        history.insert(history.end(), samples.begin(), samples.end());
        received += samples.size();
    }

    [[nodiscard]] size_t total_frames() const
    {
        return received == 0 ? 0 : std::max<size_t>(received / hop, 1);
    }

    [[nodiscard]] Batch plan() const
    {
        size_t available = 0;
        if (ending) {
            available = total_frames();
        } else if (received >= lookahead_samples) {
            available = (received - lookahead_samples) / hop + 1;
        }
        Batch batch { .first_frame = next };
        if (available > next) {
            batch.count = std::min(available - next, k_max_frames);
            batch.context_start = next > k_time_context ? next - k_time_context : 0;
            batch.context_end = next + batch.count + k_time_context;
            if (ending) {
                batch.context_end = std::min(batch.context_end, total_frames());
            }
        }
        batch.last = ending && next + batch.count >= total_frames();
        return batch;
    }

    [[nodiscard]] std::vector<float> segment(const Batch& batch) const
    {
        const size_t frames = batch.context_end - batch.context_start;
        std::vector<float> audio((frames - 1) * hop + k_largest_window, 0.0F);
        const auto first = static_cast<int64_t>(batch.context_start * hop) - static_cast<int64_t>(k_largest_window / 2);
        const auto begin = std::max<int64_t>(first, static_cast<int64_t>(history_start));
        const auto end = std::min<int64_t>(first + static_cast<int64_t>(audio.size()), static_cast<int64_t>(received));
        if (end > begin) {
            std::copy(history.begin() + (begin - static_cast<int64_t>(history_start)),
                history.begin() + (end - static_cast<int64_t>(history_start)),
                audio.begin() + (begin - first));
        }
        return audio;
    }

    /**
     * A convolution three frames wide whose two outer frames share their weights: the centre plane on each frame
     * plus the neighbour plane on the sum of the frames either side. input is a buffer with one frame of zeros
     * before and after the frames.
     */
    void time_conv(std::vector<DependencyStage>& stages, const Layer& layer, uint64_t input, uint32_t stride,
        uint32_t length, uint64_t output, uint32_t frames, Activation activation)
    {
        const uint64_t frame_bytes = static_cast<uint64_t>(stride) * sizeof(float);
        const uint64_t centred = input + frame_bytes;
        const uint32_t count = frames * layer.conv.c_out * length;

        stages.push_back(TensorKernels::add_stage(input, input + 2 * frame_bytes, address(Neighbours), frames * stride));
        stages.push_back(TensorKernels::conv1d_stage(layer.conv, centred, weight(layer.centre),
            layer.bias ? weight(*layer.bias) : 0, address(Centre), frames, length));
        stages.push_back(TensorKernels::conv1d_stage(layer.conv, address(Neighbours), weight(*layer.neighbour), 0,
            address(Sides), frames, length));
        stages.push_back(TensorKernels::add_stage(address(Centre), address(Sides), output, count));
        if (activation != Activation::None) {
            stages.push_back(TensorKernels::map_stage(output, output, 1, count, count, count, activation));
        }
    }

    void frequency_conv(std::vector<DependencyStage>& stages, const Layer& layer, uint64_t input, uint32_t length,
        uint64_t output, uint32_t frames, Activation activation) const
    {
        auto conv = layer.conv;
        conv.activation = activation;
        stages.push_back(TensorKernels::conv1d_stage(conv, input, weight(layer.centre),
            layer.bias ? weight(*layer.bias) : 0, output, frames, length));
    }

    void record_batch(const Batch& batch)
    {
        const auto frames = static_cast<uint32_t>(batch.context_end - batch.context_start);
        const auto lead = static_cast<uint32_t>(batch.first_frame - batch.context_start);
        const auto count = static_cast<uint32_t>(batch.count);
        ensure_capacity(frames);

        const auto audio = segment(batch);
        context->upload_shared_raw(0, Audio, reinterpret_cast<const uint8_t*>(audio.data()), audio.size() * sizeof(float));
        for (const Buffer buffer : { Features, Hidden, Between, Head }) {
            context->fill_shared(0, buffer, 0U);
        }

        std::vector<DependencyStage> stages;
        const uint64_t features = address(Features);
        const uint64_t features_inner = features + k_feature_stride * sizeof(float);

        for (uint32_t c = 0; c < net.spectrograms.size(); ++c) {
            const auto& transform = net.spectrograms[c];
            const uint64_t start = address(Audio) + (k_largest_window / 2 - transform.window / 2) * sizeof(float);
            stages.push_back(TensorKernels::frame_audio_stage(start, address(Frames), frames, hop, transform.window - hop, 0));
            stages.push_back(TensorKernels::conv1d_stage({ .c_in = transform.window, .c_out = 2 * transform.bins, .kernel = 1 },
                address(Frames), weight(transform.basis), 0, address(Spectrum), frames, 1));
            stages.push_back(TensorKernels::magnitude_stage(address(Spectrum), address(Magnitude), frames, transform.bins, 1));
            stages.push_back(TensorKernels::conv1d_stage({ .c_in = transform.bins, .c_out = k_rows, .kernel = 1 },
                address(Magnitude), weight(transform.filters), 0, address(Banded), frames, 1));
            stages.push_back(TensorKernels::map_stage(address(Banded), features_inner + c * k_rows * sizeof(float),
                frames, k_rows, k_rows, k_feature_stride, Activation::Log, 1.0F, k_log_floor));
        }

        const uint64_t hidden = address(Hidden);
        const uint64_t hidden_inner = hidden + k_hidden_stride * sizeof(float);
        const uint64_t between = address(Between);
        const uint64_t between_inner = between + k_hidden_stride * sizeof(float);
        const uint32_t hidden_count = frames * k_hidden_stride;

        time_conv(stages, net.stem, features, k_feature_stride, k_rows, hidden_inner, frames, Activation::Relu);

        for (size_t b = 0; b < k_blocks.size(); ++b) {
            const auto& [first, second] = net.blocks[b];
            if (k_blocks[b].time_width > 1) {
                time_conv(stages, first, hidden, k_hidden_stride, k_rows, between_inner, frames, Activation::Relu);
                time_conv(stages, second, between, k_hidden_stride, k_rows, address(Residual), frames, Activation::None);
            } else {
                frequency_conv(stages, first, hidden_inner, k_rows, between_inner, frames, Activation::Relu);
                frequency_conv(stages, second, between_inner, k_rows, address(Residual), frames, Activation::None);
            }
            stages.push_back(TensorKernels::add_stage(hidden_inner, address(Residual), hidden_inner, hidden_count));
            stages.push_back(TensorKernels::map_stage(hidden_inner, hidden_inner, 1, hidden_count, hidden_count, hidden_count, Activation::Relu));
        }

        time_conv(stages, net.proj, hidden, k_hidden_stride, k_rows, address(Projected), frames, Activation::Relu);
        stages.push_back(TensorKernels::map_stage(address(Projected), address(Cropped), frames * k_projected, bins, k_rows, bins));
        frequency_conv(stages, net.pitch, address(Cropped), bins, address(Scores), frames, Activation::None);

        const uint64_t head = address(Head);
        const uint64_t head_inner = head + k_head_inputs * sizeof(float);
        frequency_conv(stages, net.correctness, address(Cropped), bins, address(Pooled), frames, Activation::None);
        stages.push_back(TensorKernels::reduce_stage(address(Pooled), address(Peaks), frames * k_projected, bins, 1, Portal::Graphics::KernelOp::Max));
        stages.push_back(TensorKernels::map_stage(address(Peaks), head_inner, frames, k_projected, k_projected, k_head_inputs));
        stages.push_back(TensorKernels::reduce_stage(features_inner, address(Means), frames, k_feature_stride, 1,
            Portal::Graphics::KernelOp::Sum, 1.0F / static_cast<float>(k_feature_stride)));
        stages.push_back(TensorKernels::map_stage(address(Means), head_inner + k_projected * sizeof(float), frames, 1, 1, k_head_inputs));
        time_conv(stages, net.head, head, k_head_inputs, 1, address(HeadOut), frames, Activation::Relu);
        frequency_conv(stages, net.tail, address(HeadOut), 1, address(Verdict), frames, Activation::Sigmoid);

        stages.push_back(TensorKernels::map_stage(address(Scores) + static_cast<uint64_t>(lead) * bins * sizeof(float),
            address(ScoresOut), 1, count * bins, count * bins, count * bins));
        stages.push_back(TensorKernels::map_stage(address(Verdict) + lead * sizeof(float), address(ConfidenceOut), 1, count, count, count));

        context->record_stages(stages);
    }

    void restart()
    {
        history.clear();
        history_start = 0;
        received = 0;
        next = 0;
        ending = false;
    }

    /** Records the next batch of complete frames and moves the stream past it. */
    size_t advance()
    {
        const Batch batch = plan();
        if (batch.count > 0) {
            record_batch(batch);
            next += batch.count;
            resident = batch.count;
        }
        if (batch.last) {
            restart();
            return batch.count;
        }

        const size_t context_frame = next > k_time_context ? next - k_time_context : 0;
        const size_t centre = context_frame * hop;
        const size_t keep = centre > k_largest_window / 2 ? centre - k_largest_window / 2 : 0;
        if (keep > history_start) {
            history.erase(history.begin(), history.begin() + static_cast<std::ptrdiff_t>(keep - history_start));
            history_start = keep;
        }
        return batch.count;
    }

    [[nodiscard]] std::vector<float> read_back(size_t frames)
    {
        std::vector<float> scores(frames * bins);
        std::vector<float> confidence(frames);
        context->download_shared(0, ScoresOut, scores.data(), scores.size() * sizeof(float));
        context->download_shared(0, ConfidenceOut, confidence.data(), confidence.size() * sizeof(float));

        std::vector<float> out(frames * values_per_frame);
        for (size_t t = 0; t < frames; ++t) {
            std::copy_n(scores.begin() + static_cast<std::ptrdiff_t>(t * bins), bins,
                out.begin() + static_cast<std::ptrdiff_t>(t * values_per_frame));
            out[t * values_per_frame + bins] = confidence[t];
        }
        return out;
    }

    [[nodiscard]] std::vector<float> drain()
    {
        std::vector<float> out;
        for (size_t count = advance(); count > 0; count = advance()) {
            const auto part = read_back(count);
            out.insert(out.end(), part.begin(), part.end());
        }
        return out;
    }
};

float SwiftF0Model::bin_frequency(uint32_t bin) noexcept
{
    return static_cast<float>(k_min_hz * std::pow(2.0, bin / bins_per_octave()));
}

std::string SwiftF0Model::diagnose(const Kakshya::TensorSet& weights)
{
    return TensorKernels::check_tensors(weights, requirements());
}

SwiftF0Model::SwiftF0Model(const Kakshya::TensorSet& weights)
    : SwiftF0Model(weights, nullptr)
{
}

SwiftF0Model::SwiftF0Model(const Kakshya::TensorSet& weights, std::shared_ptr<GpuDispatchRecorder> recording)
{
    const auto packed = TensorKernels::pack_weights(weights, requirements());
    if (!packed) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "SwiftF0Model: {}", packed.error());
    }
    m_impl = std::make_unique<Impl>(*packed, std::move(recording));
}

SwiftF0Model::~SwiftF0Model() = default;

std::vector<float> SwiftF0Model::process(std::span<const float> samples)
{
    m_impl->runtime.refuse_outstanding();
    m_impl->append(samples);
    return m_impl->drain();
}

std::vector<float> SwiftF0Model::flush()
{
    m_impl->runtime.refuse_outstanding();
    if (m_impl->received == 0) {
        return {};
    }
    m_impl->ending = true;
    return m_impl->drain();
}

bool SwiftF0Model::submit(std::span<const float> samples, bool flush_tail)
{
    if (m_impl->runtime.busy()) {
        return false;
    }
    m_impl->append(samples);
    m_impl->ending = m_impl->ending || (flush_tail && m_impl->received > 0);
    m_impl->runtime.submit(m_impl->advance());
    return true;
}

bool SwiftF0Model::ready() const
{
    return m_impl->runtime.ready();
}

std::optional<std::vector<float>> SwiftF0Model::collect()
{
    const auto frames = m_impl->runtime.take();
    if (!frames) {
        return std::nullopt;
    }
    return *frames > 0 ? m_impl->read_back(*frames) : std::vector<float> {};
}

size_t SwiftF0Model::record(std::span<const float> samples)
{
    m_impl->runtime.refuse_outstanding();
    m_impl->append(samples);
    return m_impl->advance();
}

SharedSlot SwiftF0Model::confidence_buffer()
{
    m_impl->ensure_outputs();
    return m_impl->context->shared_slot(0, ConfidenceOut);
}

SharedSlot SwiftF0Model::score_buffer()
{
    m_impl->ensure_outputs();
    return m_impl->context->shared_slot(0, ScoresOut);
}

size_t SwiftF0Model::resident_count() const noexcept
{
    return m_impl->resident;
}

size_t SwiftF0Model::next_frame() const noexcept
{
    return m_impl->next;
}

void SwiftF0Model::reset()
{
    m_impl->runtime.discard();
    m_impl->restart();
    m_impl->resident = 0;
}

} // namespace MayaFlux::Yantra
