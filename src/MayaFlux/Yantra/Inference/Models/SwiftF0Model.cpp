#include "SwiftF0Model.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Inference/StreamedModel.hpp"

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
    constexpr uint32_t k_head_inputs = k_projected + 1;
    constexpr uint32_t k_head_width = 16;
    constexpr uint32_t k_time_context = 7;
    constexpr uint32_t k_max_frames = 512;
    constexpr float k_log_floor = 1.0e-8F;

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
        specs.push_back({ "correctness_head.0.weight", { k_head_width, k_head_inputs, 2 } });
        specs.push_back({ "correctness_head.0.bias", { k_head_width } });
        require_norm(specs, "correctness_head.1", k_head_width);
        specs.push_back({ "correctness_head.3.weight", { 1, k_head_width, 1 } });
        specs.push_back({ "correctness_head.3.bias", { 1 } });
        return specs;
    }

    std::vector<float> fourier_basis(uint32_t window)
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
        return basis;
    }

    /** One row of weights over the linear bins for each of the log spaced rows. */
    std::vector<float> band_filters(uint32_t linear)
    {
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

        return filters;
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

    /** One time plane of weights stored [out, in, kernel, planes]. */
    std::vector<float> plane(const std::vector<float>& stored, uint32_t out, uint32_t in, uint32_t kernel,
        uint32_t planes, uint32_t index)
    {
        const auto whole = Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), { out, in, kernel, planes });
        const std::array<uint64_t, 4> origin { 0, 0, 0, index };
        const std::array<uint64_t, 4> extent { out, in, kernel, 1 };
        return TensorKernels::float32_values(stored, *whole.window(origin, extent));
    }

    struct LayerSource {
        std::string weight;
        std::string norm;
        std::string bias;
        uint32_t in {};
        uint32_t out {};
        uint32_t kernel { 1 };
        uint32_t planes { 1 };
        uint32_t dilation { 1 };
        Activation activation { Activation::None };
    };

    /** The network over the audio of any number of frames, as a stream. */
    class SwiftF0Graph {
    public:
        using Value = InferenceGraph::Value;

        InferenceGraph graph;
        Value audio;

        explicit SwiftF0Graph(const Checkpoint& checkpoint)
        {
            const auto convolve = [&](Value from, const LayerSource& source) { return convolution(checkpoint, from, source); };
            audio = graph.input(Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), { 0 }));
            std::vector<Value> spectra;
            for (const uint32_t window : k_windows) {
                spectra.push_back(spectrogram(window));
            }
            const Value features = graph.add(TensorKernels::Concat { .axis = 1 }, spectra);

            constexpr auto relu = Activation::Relu;
            Value hidden = convolve(features, { .weight = "stem.0.weight", .norm = "stem.1", .in = 3, .out = k_channels, .kernel = 3, .planes = 2, .activation = relu });
            for (size_t b = 0; b < k_blocks.size(); ++b) {
                const auto& shape = k_blocks[b];
                Value change = hidden;
                for (const uint32_t i : { 1U, 2U }) {
                    change = convolve(change,
                        { .weight = std::format("blocks.{}.c{}.weight", b, i), .norm = std::format("blocks.{}.n{}", b, i),
                            .in = k_channels, .out = k_channels, .kernel = shape.freq_width, .planes = shape.time_width / 2 + 1,
                            .dilation = block_dilation(shape), .activation = i == 1 ? relu : Activation::None });
                }
                hidden = graph.add(TensorKernels::Map { .function = relu }, { graph.add(TensorKernels::Add {}, { hidden, change }) });
            }

            const Value projected = graph.add(TensorKernels::Slice { .axis = 2, .count = SwiftF0Model::bins },
                { convolve(hidden, { .weight = "proj.0.weight", .norm = "proj.1", .in = k_channels, .out = k_projected, .kernel = 3, .planes = 2, .activation = relu }) });
            graph.output(convolve(projected, { .weight = "pitch.weight", .bias = "pitch.bias", .in = k_projected, .out = 1 }));

            const Value peaks = graph.add(TensorKernels::Reduce { .axis = 2, .op = Portal::Graphics::KernelOp::Max },
                { convolve(projected, { .weight = "correctness_proj.weight", .bias = "correctness_proj.bias", .in = k_projected, .out = k_projected, .kernel = 5 }) });
            const Value level = graph.add(TensorKernels::Reduce { .axis = 1, .mean = true }, { reshape(features, { 0, 3 * k_rows }) });
            const Value seen = graph.add(TensorKernels::Concat { .axis = 1 }, { peaks, reshape(level, { 0, 1 }) });
            const Value head = convolve(reshape(seen, { 0, k_head_inputs, 1 }),
                { .weight = "correctness_head.0.weight", .norm = "correctness_head.1", .bias = "correctness_head.0.bias",
                    .in = k_head_inputs, .out = k_head_width, .planes = 2, .activation = relu });
            graph.output(convolve(head,
                { .weight = "correctness_head.3.weight", .bias = "correctness_head.3.bias", .in = k_head_width, .out = 1, .activation = Activation::Sigmoid }));
            graph.stream(audio, { .hop_size = SwiftF0Model::hop, .before = k_largest_window / 2, .after = k_largest_window / 2,
                                    .context = k_time_context, .max_results = k_max_frames });
        }

    private:
        InferenceGraph::Weight weight(const std::vector<float>& values, std::vector<uint64_t> shape)
        {
            return graph.weight(*Kakshya::TensorData::from_values<float>(values, std::move(shape)));
        }

        Value reshape(Value from, std::vector<uint64_t> shape)
        {
            return graph.add(TensorKernels::Reshape { std::move(shape) }, { from });
        }

        /** The log of the band powers around each frame's centre, [frames, 1, rows]. */
        Value spectrogram(uint32_t window)
        {
            const uint32_t linear = window / 2 + 1;
            const uint32_t margin = (k_largest_window - window) / 2;
            const Value samples = margin == 0 ? audio : graph.add(TensorKernels::Slice { .axis = 0, .first = margin, .leave = margin }, { audio });
            Value value = graph.add(TensorKernels::Conv1d { .c_in = 1, .c_out = 2 * linear, .kernel = window, .stride = SwiftF0Model::hop },
                { reshape(samples, { 1, 1, 0 }) }, { weight(fourier_basis(window), { 2 * linear, 1, window }) });
            value = graph.add(TensorKernels::Conv1d { .c_in = linear, .c_out = k_rows, .kernel = 1 }, { graph.add(TensorKernels::Magnitude {}, { value }) },
                { weight(band_filters(linear), { k_rows, linear, 1 }) });
            value = graph.add(TensorKernels::Map { .function = Activation::Log, .shift = k_log_floor }, { value });
            return reshape(graph.add(TensorKernels::Permute { { 1, 0 } }, { reshape(value, { k_rows, 0 }) }), { 0, 1, k_rows });
        }

        /**
         * A convolution along frequency, its batch normalisation folded in. One of two planes is three frames wide with
         * the same weights for the frames either side: the second plane runs on the sum of those, past the ends zeros.
         */
        Value convolution(const Checkpoint& checkpoint, Value from, const LayerSource& source)
        {
            const auto stored = checkpoint.read(source.weight);
            auto centre = plane(stored, source.out, source.in, source.kernel, source.planes, 0);
            std::vector<float> neighbour;
            if (source.planes > 1) {
                neighbour = plane(stored, source.out, source.in, source.kernel, source.planes, 1);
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

            const bool wide = !neighbour.empty();
            const std::vector<uint64_t> shape { source.out, source.in, source.kernel };
            TensorKernels::Conv1d layer { .c_in = source.in, .c_out = source.out, .kernel = source.kernel,
                .pad = source.dilation * (source.kernel / 2), .dilation = source.dilation, .activation = wide ? Activation::None : source.activation };
            const auto taps = weight(centre, shape);
            const Value own = graph.add(layer, { from }, { taps, weight(bias, { source.out }) });
            if (!wide) {
                return own;
            }

            const Value padded = graph.add(TensorKernels::Pad { .axis = 0, .before = 1, .after = 1 }, { from });
            const Value around = graph.add(TensorKernels::Add {},
                { graph.add(TensorKernels::Slice { .axis = 0, .leave = 2 }, { padded }), graph.add(TensorKernels::Slice { .axis = 0, .first = 2 }, { padded }) });
            const Value sum = graph.add(TensorKernels::Add {}, { own, graph.add(layer, { around }, { weight(neighbour, shape) }) });
            return source.activation == Activation::None ? sum : graph.add(TensorKernels::Map { .function = source.activation }, { sum });
        }
    };

}

struct SwiftF0Model::Impl {
    StreamedModel model;

    Impl(const StreamSource& source, std::shared_ptr<GpuDispatchRecorder> shared)
        : model(source, std::move(shared))
    {
    }

    /** The scores and the confidence of each frame, side by side. */
    [[nodiscard]] static std::vector<float> joined(const StreamedModel::Values& values)
    {
        const size_t frames = values[1].size();
        std::vector<float> out(frames * values_per_frame);
        for (size_t t = 0; t < frames; ++t) {
            std::copy_n(values[0].begin() + static_cast<std::ptrdiff_t>(t * bins), bins,
                out.begin() + static_cast<std::ptrdiff_t>(t * values_per_frame));
            out[t * values_per_frame + bins] = values[1][t];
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

InferenceGraph SwiftF0Model::graph(const Kakshya::TensorSet& weights)
{
    const auto packed = TensorKernels::pack_weights(weights, requirements());
    if (!packed) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "SwiftF0Model: {}", packed.error());
    }
    return std::move(SwiftF0Graph(Checkpoint(*packed)).graph);
}

SwiftF0Model::SwiftF0Model(const Kakshya::TensorSet& weights)
    : SwiftF0Model(weights, nullptr)
{
}

SwiftF0Model::SwiftF0Model(const Kakshya::TensorSet& weights, std::shared_ptr<GpuDispatchRecorder> recording)
{
    StreamSource source { .name = "SwiftF0Model", .graph = graph(weights), .weights = {}, .values = {}, .width = bins };
    source.values = source.graph.outputs();
    m_impl = std::make_unique<Impl>(source, std::move(recording));
}

SwiftF0Model::~SwiftF0Model() = default;

std::vector<float> SwiftF0Model::process(std::span<const float> samples) { return Impl::joined(m_impl->model.process(samples)); }

std::vector<float> SwiftF0Model::flush() { return Impl::joined(m_impl->model.process({}, true)); }

bool SwiftF0Model::submit(std::span<const float> samples, bool flush_tail) { return m_impl->model.submit(samples, flush_tail); }

bool SwiftF0Model::ready() const { return m_impl->model.ready(); }

std::optional<std::vector<float>> SwiftF0Model::collect()
{
    const auto values = m_impl->model.collect();
    return values ? std::optional(Impl::joined(*values)) : std::nullopt;
}

size_t SwiftF0Model::record(std::span<const float> samples) { return m_impl->model.record(samples); }

SharedSlot SwiftF0Model::confidence_buffer() { return m_impl->model.buffer(1); }

SharedSlot SwiftF0Model::score_buffer() { return m_impl->model.buffer(0); }

size_t SwiftF0Model::resident_count() const noexcept { return m_impl->model.resident_count(); }

size_t SwiftF0Model::next_frame() const noexcept { return m_impl->model.next_result(); }

void SwiftF0Model::reset() { m_impl->model.reset(); }

} // namespace MayaFlux::Yantra
