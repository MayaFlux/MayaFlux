#include "InferenceExecutionContext.hpp"

#include "SharedSeries.hpp"
#include "TensorKernels/Stages.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/NDData/SmallFloat.hpp"

namespace MayaFlux::Yantra {

namespace {

    using namespace TensorKernels;
    using Kakshya::TensorSpec;
    using Portal::Graphics::BufferUsageHint;
    using Shape = std::vector<uint64_t>;

    enum BufferSet : uint32_t {
        InputSet,
        WeightSet,
        StateSet,
        ScratchSet,
        OwnSet,
        StreamSet,
        GroupsSet
    };

    constexpr auto k_float = GpuBufferBinding::ElementType::FLOAT32;
    constexpr size_t k_weight_buffer_floats = size_t { 16 } * 1024 * 1024;

    /** @brief Whether these are floats on the device that nothing writes any more. */
    bool is_uploaded(const Kakshya::TensorContainer& values)
    {
        return values.spec().dtype == Kakshya::TensorDType::of<float>() && std::dynamic_pointer_cast<WrittenOnce>(values.device_work()) != nullptr;
    }

    template <typename Exception, typename... Args>
    [[noreturn]] void fail(std::source_location where, std::format_string<Args...> format, Args&&... args)
    {
        error<Exception>(Journal::Component::Yantra, Journal::Context::ComputeMatrix, where,
            "InferenceExecutionContext: {}", std::format(format, std::forward<Args>(args)...));
    }

    [[nodiscard]] uint64_t bytes(uint64_t floats) { return floats * sizeof(float); }

    [[nodiscard]] uint64_t product(const Shape& shape, size_t first, size_t last)
    {
        uint64_t out = 1;
        for (size_t axis = first; axis < last; ++axis) {
            out *= shape[axis];
        }
        return out;
    }

    [[nodiscard]] TensorSpec floats_of(Shape shape) { return TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), std::move(shape)); }

    [[nodiscard]] bool same_layout(const TensorSpec& a, const TensorSpec& b)
    {
        return a.shape == b.shape && std::ranges::equal(a.axes, b.axes, {}, &Kakshya::DataDimension::role, &Kakshya::DataDimension::role);
    }

    [[nodiscard]] uint32_t narrow(uint64_t extent) { return static_cast<uint32_t>(extent); }

    /** A context records into a piece for as long as one of these lives. */
    class RecordingInto {
    public:
        RecordingInto(GpuDispatchCore& context, std::shared_ptr<GpuDispatchRecorder::Piece> piece)
            : m_context(context)
        {
            m_context.record_into(std::move(piece));
        }
        ~RecordingInto() { m_context.record_into(nullptr); }

        RecordingInto(const RecordingInto&) = delete;
        RecordingInto& operator=(const RecordingInto&) = delete;
        RecordingInto(RecordingInto&&) = delete;
        RecordingInto& operator=(RecordingInto&&) = delete;

    private:
        GpuDispatchCore& m_context;
    };

    /**
     * Puts the stages of steps that run at the same time into one list: the first of each step beside one another, then
     * the second of each, where stages that are concurrent already count as one.
     */
    void run_together(std::vector<std::vector<DependencyStage>>& steps, std::vector<DependencyStage>& out)
    {
        std::vector<size_t> next(steps.size(), 0);
        for (bool more = true; more;) {
            more = false;
            bool first = true;
            for (size_t step = 0; step < steps.size(); ++step) {
                auto& stages = steps[step];
                for (bool begins = true; next[step] < stages.size() && (begins || stages[next[step]].concurrent); begins = false) {
                    auto& stage = stages[next[step]++];
                    stage.concurrent = !first;
                    first = false;
                    out.push_back(std::move(stage));
                }
                more = more || next[step] < stages.size();
            }
        }
    }

    /**
     * How many workgroups a step takes, in numbers the device multiplies with a count. Nothing for a step whose kernel
     * does not go along that axis last, which then runs over all there is room for.
     */
    [[nodiscard]] std::optional<GroupsPC> groups_by_count(const InferenceGraph::Step& step, const std::vector<DependencyStage>& stages, const Shape& result)
    {
        if (stages.size() != 1 || !stages.front().explicit_groups) {
            return std::nullopt;
        }
        const size_t axis = step.limit->axis;
        const auto& groups = *stages.front().explicit_groups;
        if (std::holds_alternative<Linear>(step.layer)) {
            return axis + 1 == result.size() && result.back() > linear_few_columns ? std::optional(GroupsPC { .per_row = 1, .local = tile_extent, .rows = groups[1] }) : std::nullopt;
        }
        const bool in_order = std::visit([]<typename Layer>(const Layer&) {
            return std::same_as<Layer, Map> || std::same_as<Layer, Add> || std::same_as<Layer, Combine> || std::same_as<Layer, Slice> || std::same_as<Layer, Gather>
                || std::same_as<Layer, Permute> || std::same_as<Layer, Pad> || std::same_as<Layer, Reduce> || std::same_as<Layer, Conv1d>;
        },
            step.layer);
        if (!in_order || product(result, 0, axis) != 1 || groups != TensorKernels::detail::group_grid(product(result, 0, result.size()), element_workgroup)) {
            return std::nullopt;
        }
        return GroupsPC { .per_row = narrow(product(result, axis + 1, result.size())), .local = element_workgroup, .rows = 0 };
    }

    /**
     * Which weights only kernels that take halves read. A part begins at a word of the whole, and the two are read alike.
     */
    [[nodiscard]] std::vector<uint8_t> may_be_halved(const InferenceGraph& graph)
    {
        const auto& weights = graph.weights();
        std::vector<uint8_t> may(weights.size(), graph.halves_weights() ? 1 : 0);
        if (!graph.halves_weights()) {
            return may;
        }
        std::vector<uint32_t> whole(weights.size());
        std::vector<uint8_t> read(weights.size(), 0);
        for (uint32_t i = 0; i < weights.size(); ++i) {
            const auto* part = std::get_if<InferenceGraph::Part>(&weights[i].from);
            whole[i] = part && part->of.index < i ? whole[part->of.index] : i;
            if (std::holds_alternative<std::shared_ptr<Kakshya::TensorContainer>>(weights[i].from) || (part && part->first % 2 != 0)) {
                may[whole[i]] = 0;
            }
        }
        for (const auto& step : graph.steps()) {
            const bool takes = std::holds_alternative<Linear>(step.layer) || std::holds_alternative<Lookup>(step.layer)
                || std::holds_alternative<Conv1d>(step.layer) || std::holds_alternative<Conv2d>(step.layer);
            for (size_t at = 0; at < step.weights.size(); ++at) {
                const uint32_t weight = whole[step.weights[at].index];
                read[weight] = 1;
                if (at > 0 || !takes) {
                    may[weight] = 0;
                }
            }
        }
        for (uint32_t i = 0; i < weights.size(); ++i) {
            may[i] = may[whole[i]] && read[whole[i]] ? 1 : 0;
        }
        return may;
    }

    /** Whether every value has a half next to it. */
    [[nodiscard]] bool fits_halves(const Kakshya::TensorData& tensor)
    {
        constexpr float largest = 65504.0F;
        bool fits = false;
        const auto view = tensor.access();
        return view && with_float32(*view, [&](std::span<const float> values) {
            fits = std::ranges::all_of(values, [](float value) { return std::abs(value) <= largest; });
        }).empty()
            && fits;
    }

    [[nodiscard]] std::vector<uint16_t> halved(std::span<const float> values)
    {
        std::vector<uint16_t> out(values.size());
        std::ranges::transform(values, out.begin(), &Kakshya::float_to_half);
        return out;
    }

    /** The stages of one step, given where everything it reads and writes lies. */
    struct StepStages {
        std::vector<DependencyStage>& out;
        std::vector<TensorSpec> inputs;
        std::vector<uint64_t> from;
        std::vector<uint64_t> weights;
        std::vector<uint64_t> states;
        std::vector<uint32_t> numbers;
        const TensorSpec& result;
        uint64_t to {};
        uint64_t work {};
        bool copies_input {};

        [[nodiscard]] const Shape& shape(size_t input) const { return inputs[input].shape; }
        [[nodiscard]] uint64_t bias() const { return weights.size() > 1 ? weights[1] : 0; }

        /** Runs make(index), which gives a stage, for each index of the axes before the last inner ones, all at once. */
        void for_each_before(size_t inner, const std::function<DependencyStage(uint64_t)>& make) const
        {
            const uint64_t repeats = product(shape(0), 0, shape(0).size() - inner);
            for (uint64_t repeat = 0; repeat < repeats; ++repeat) {
                beside(make(repeat), repeat > 0);
            }
        }

        void beside(DependencyStage stage, bool concurrent) const
        {
            stage.concurrent = concurrent;
            out.push_back(std::move(stage));
        }

        void all(std::vector<DependencyStage> stages) const { std::ranges::move(stages, std::back_inserter(out)); }

        /** The elements of one repeat, over the last inner axes. */
        [[nodiscard]] static uint64_t step_of(const Shape& of, size_t inner) { return product(of, of.size() - inner, of.size()); }

        void operator()(const FrameAudio& layer) const
        {
            out.push_back(frame_audio_stage(from[0], to, narrow(result.shape[0]), layer.chunk_size, layer.context, layer.pad));
        }

        void operator()(const Conv1d& layer) const
        {
            out.push_back(conv1d_stage(layer, from[0], weights[0], bias(), to, narrow(shape(0)[0]), narrow(shape(0)[2])));
        }

        void operator()(const GroupedConv1d& layer) const
        {
            out.push_back(grouped_conv1d_stage(layer, from[0], weights[0], bias(), to, narrow(shape(0)[0]), narrow(shape(0)[2])));
        }

        void operator()(const Conv2d& layer) const
        {
            out.push_back(conv2d_stage(layer, from[0], weights[0], bias(), to,
                narrow(shape(0)[0]), narrow(shape(0)[2]), narrow(shape(0)[3])));
        }

        void operator()(const Conv3d& layer) const
        {
            out.push_back(conv3d_stage(layer, from[0], weights[0], bias(), to, narrow(shape(0)[0]), volume()));
        }

        void operator()(const Pool& layer) const
        {
            const Shape& of = shape(0);
            out.push_back(pool_stage(layer, from[0], to, narrow(product(of, 0, of.size() - 3)), volume()));
        }

        void operator()(const Scan& layer) const
        {
            const auto [outer, extent, inner] = around(layer.axis);
            all(scan_stages(from[0], work, to, outer, extent, inner, layer.op, layer.places));
        }

        void operator()(const Fourier& layer) const
        {
            const auto [outer, extent, inner] = around(layer.axis);
            all(fourier_stages(from[0], work, to, outer, extent, layer.inverse || layer.complex ? inner / 2 : inner,
                narrow(fourier_points(layer, extent)), layer.inverse, layer.complex));
        }

        void operator()(const ConvTranspose& layer) const
        {
            const Shape& of = shape(0);
            out.push_back(conv_transpose_stage(layer, from[0], weights[0], bias(), to, narrow(of[0]), of.size() == 3 ? 1U : narrow(of[of.size() - 2]), narrow(of.back()),
                of.size() == 5 ? narrow(of[2]) : 1U));
        }

        void operator()(const Linear& layer) const
        {
            for_each_before(2, [&](uint64_t i) {
                return linear_stage(layer.in, layer.out, from[0] + bytes(i * step_of(shape(0), 2)), weights[0], bias(),
                    to + bytes(i * step_of(result.shape, 2)), narrow(shape(0).back()), layer.activation);
            });
        }

        void operator()(const Lstm& layer) const { recur(layer, 2); }

        void operator()(const Gru& layer) const { recur(layer, 1); }

        void operator()(const Rnn& layer) const { recur(layer, 1); }

        void operator()(const Recall& /*layer*/) const { copy(states[0], to, narrow(*result.element_count())); }

        void operator()(const Retain& /*layer*/) const { copy(from[0], states[0], narrow(*result.element_count())); }

        void operator()(const Normalize& layer) const
        {
            const auto [outer, extent, inner] = around(layer.axis);
            const bool affine = layer.affine != NormAffine::None;
            out.push_back(normalize_stats_stage(from[0], work, outer, extent, inner, layer.epsilon, layer.centred));
            out.push_back(normalize_apply_stage(from[0], work, affine ? weights[0] : 0, affine ? weights[1] : 0, to,
                outer, extent, inner, layer.affine, layer.activation));
        }

        void operator()(const Softmax& layer) const
        {
            const auto [outer, extent, inner] = around(layer.axis);
            if (copies_input) {
                copy(from[0], to, outer * extent * inner);
            }
            out.push_back(inner == 1 ? softmax_rows_stage(to, outer, extent) : softmax_stage(to, outer, extent, inner));
        }

        void operator()(const AttentionScores& layer) const
        {
            const uint32_t width = narrow(shape(0)[shape(0).size() - 2]) / layer.heads;
            const float scale = layer.scale != 0.0F ? layer.scale : 1.0F / std::sqrt(static_cast<float>(width));
            for_each_before(2, [&](uint64_t i) {
                return attention_scores_stage(from[0] + bytes(i * step_of(shape(0), 2)), from[1] + bytes(i * step_of(shape(1), 2)),
                    to + bytes(i * step_of(result.shape, 3)), layer.heads, width, narrow(shape(0).back()), scale,
                    narrow(shape(1).back()), 0, from.size() > 2 ? from[2] : 0, layer.cosine, layer.causal);
            });
        }

        void operator()(const AttentionMix& /*layer*/) const
        {
            const Shape& scores = shape(0);
            const uint64_t heads = scores[scores.size() - 3];
            for_each_before(3, [&](uint64_t i) {
                return attention_mix_stage(from[0] + bytes(i * step_of(scores, 3)), from[1] + bytes(i * step_of(shape(1), 2)),
                    to + bytes(i * step_of(result.shape, 2)), narrow(heads), narrow(shape(1)[shape(1).size() - 2] / heads),
                    narrow(scores[scores.size() - 2]), narrow(scores.back()));
            });
        }

        void operator()(const DeformAttention& layer) const
        {
            out.push_back(deform_attention_stage(layer, from[0], from[1], from[2], from[3], to));
        }

        void operator()(const Add& /*layer*/) const
        {
            out.push_back(add_stage(from[0], from[1], to, narrow(*result.element_count())));
        }

        void operator()(const Map& layer) const
        {
            const uint32_t count = narrow(*result.element_count());
            out.push_back(map_stage(from[0], to, 1, count, count, count, layer.function, layer.scale, layer.shift, layer.first, layer.second));
        }

        void operator()(const Combine& layer) const
        {
            out.push_back(combine_stage(layer.op, from[0], shape(0), from[1], shape(1), to, layer.value));
        }

        void operator()(const Lookup& layer) const
        {
            out.push_back(lookup_stage(layer, weights[0], from[0], to, narrow(*inputs[0].element_count())));
        }

        void operator()(const Positions& /*layer*/) const
        {
            out.push_back(positions_stage(to, narrow(result.shape[0])));
        }

        void operator()(const Pad& layer) const
        {
            const auto [outer, extent, inner] = around(layer.axis);
            out.push_back(pad_stage(layer, from[0], to, outer, extent, inner));
        }

        void operator()(const Reduce& layer) const
        {
            const auto [outer, extent, inner] = around(layer.axis);
            if (extent == 0) {
                const auto count = narrow(*result.element_count());
                out.push_back(map_stage(to, to, 1, count, count, count, Activation::Clamp, 1.0F, 0.0F, 0.0F, 0.0F));
                return;
            }
            out.push_back(reduce_stage(from[0], to, outer, extent, inner, layer.op, layer.mean ? layer.scale / static_cast<float>(extent) : layer.scale));
        }

        void operator()(const Magnitude& /*layer*/) const
        {
            out.push_back(magnitude_stage(from[0], to, narrow(result.shape[0]), narrow(result.shape[1]), narrow(result.shape[2])));
        }

        void operator()(const MaxPool& layer) const
        {
            planes([&](uint32_t channels, uint32_t height, uint32_t width, uint64_t src, uint64_t dst) {
                return max_pool_stage(channels, height, width, layer.kernel, layer.stride, layer.pad, src, dst);
            });
        }

        void operator()(const Rotate& layer) const
        {
            const auto [outer, extent, inner] = around(layer.axis);
            out.push_back(rotate_stage(from[0], from[1], from[2], to, outer, extent, inner));
        }

        void operator()(const PixelShuffle& layer) const
        {
            planes([&](uint32_t channels, uint32_t height, uint32_t width, uint64_t src, uint64_t dst) {
                return pixel_shuffle_stage(channels / (layer.factor * layer.factor), height, width, layer.factor, src, dst);
            });
        }

        void operator()(const Resize& layer) const
        {
            planes([&](uint32_t channels, uint32_t height, uint32_t width, uint64_t src, uint64_t dst) {
                return resize_stage(channels, height, width, layer.height, layer.width, src, dst, layer.nearest);
            });
        }

        void operator()(const GridSample& layer) const
        {
            const Shape& of = shape(0);
            const auto extents = [](const Shape& shape) {
                return std::array { shape.size() == 5 ? narrow(shape[2]) : 0U, narrow(shape[shape.size() - 2]), narrow(shape.back()) };
            };
            out.push_back(grid_sample_stage(layer, from[0], from[1], to, narrow(of[0]), narrow(of[1]), extents(of), extents(result.shape)));
        }

        void operator()(const Largest& layer) const
        {
            const Shape& of = shape(0);
            out.push_back(largest_stage(layer, from[0], to, narrow(product(of, 0, of.size() - 1)), narrow(of.back())));
        }

        void operator()(const Sort& layer) const
        {
            const auto [outer, extent, inner] = around(layer.axis);
            all(sort_stages(from[0], work, to, outer, extent, inner, layer.descending, layer.places));
        }

        void operator()(const Gather& layer) const
        {
            out.push_back(gather_stage(*pick_shapes(shape(0), shape(1), layer.axis), from[0], from[1], to));
        }

        void operator()(const Scatter& layer) const
        {
            const auto [outer, extent, inner] = around(layer.axis);
            if (copies_input) {
                copy(from[0], to, outer * extent * inner);
            }
            const Shape& places = shape(1);
            all(scatter_stages(layer.op, from[2], from[1], work, to, outer, extent, inner, narrow(shape(2)[layer.axis]),
                product(places, 0, layer.axis) == outer, product(places, layer.axis + 1, places.size()) == inner));
        }

        void operator()(const Columns& layer) const
        {
            out.push_back(columns_stage(layer, from[0], to, from.size() > 1 ? from[1] : 0));
        }

        void operator()(const Constant& /*layer*/) const
        {
            if (to != weights[0]) {
                copy(weights[0], to, narrow(*result.element_count()));
            }
        }

        void operator()(const Concat& layer) const
        {
            const uint64_t outer = product(result.shape, 0, layer.axis);
            const uint64_t inner = product(result.shape, layer.axis + 1, result.shape.size());
            uint64_t first = 0;
            for (size_t i = 0; i < from.size(); ++i) {
                const uint64_t run = shape(i)[layer.axis] * inner;
                if (run == 0) {
                    continue;
                }
                beside(map_stage(from[i], to + bytes(first), narrow(outer), narrow(run), narrow(run),
                           narrow(result.shape[layer.axis] * inner)),
                    first > 0);
                first += run;
            }
        }

        void operator()(const Slice& written) const
        {
            const Slice layer = with_numbers(written, numbers);
            const auto [outer, extent, inner] = around(layer.axis);
            const uint32_t run = narrow(result.shape[layer.axis]) * inner;
            out.push_back(map_stage(from[0] + bytes(static_cast<uint64_t>(layer.from_end ? extent - layer.first : layer.first) * inner), to, outer, run, extent * inner, run));
        }

        void operator()(const Permute& layer) const
        {
            out.push_back(permute_stage(layer, shape(0), from[0], to));
        }

        void operator()(const Reshape& /*layer*/) const { }

        void operator()(const InferenceGraph::Custom& layer) const
        {
            auto read = from;
            if (copies_input) {
                copy(from[0], to, narrow(*inputs[0].element_count()));
            }
            if (layer.in_place) {
                read[0] = to;
            }
            auto stages = layer.stages({ .inputs = inputs, .input_addresses = read, .weight_addresses = weights,
                .state_addresses = states, .numbers = numbers, .result = result, .result_address = to });
            if (!stages.empty()) {
                stages.front().concurrent = false;
            }
            all(std::move(stages));
        }

    private:
        struct Around {
            uint32_t outer;
            uint32_t extent;
            uint32_t inner;
        };

        [[nodiscard]] Around around(size_t axis) const
        {
            const Shape& of = shape(0);
            return { narrow(product(of, 0, axis)), narrow(of[axis]), narrow(product(of, axis + 1, of.size())) };
        }

        /** The last three extents. */
        [[nodiscard]] std::array<uint32_t, 3> volume() const
        {
            const Shape& of = shape(0);
            return { narrow(of[of.size() - 3]), narrow(of[of.size() - 2]), narrow(of.back()) };
        }

        /** Puts the value a recurrence starts from into its state, when it was given one. */
        void start(uint64_t floats) const
        {
            if (from.size() > 1) {
                copy(from[1], states[0], narrow(floats));
            }
        }

        template <typename Cell>
        void recur(const Cell& layer, uint64_t kept) const
        {
            const Shape& of = shape(0);
            const uint64_t sequences = product(of, 0, of.size() - 2);
            start(sequences * kept * layer.hidden);
            const bool biased = weights.size() > 3;
            const bool projects = weights.size() % 2 == 1;
            out.push_back(recurrent_stage(layer,
                { .x = from[0], .w_ih = weights[0], .w_hh = weights[1], .b_ih = biased ? weights[2] : 0, .b_hh = biased ? weights[3] : 0, .state = states[0], .hs = to, .w_hr = projects ? weights.back() : 0 },
                narrow(sequences), narrow(of[of.size() - 2])));
        }

        void copy(uint64_t src, uint64_t dst, uint32_t count) const
        {
            if (src == dst) {
                return;
            }
            out.push_back(map_stage(src, dst, 1, count, count, count));
        }

        template <typename Make>
        void planes(Make make) const
        {
            const Shape& of = shape(0);
            const size_t rank = of.size();
            for_each_before(3, [&](uint64_t i) {
                return make(narrow(of[rank - 3]), narrow(of[rank - 2]), narrow(of[rank - 1]),
                    from[0] + bytes(i * step_of(of, 3)), to + bytes(i * step_of(result.shape, 3)));
            });
        }
    };

}

std::string InferenceExecutionContext::diagnose(const InferenceGraph& graph, const Kakshya::TensorSet& weights)
{
    std::vector<TensorRequirement> needed;
    for (const auto& weight : graph.weights()) {
        if (const auto* tensor = std::get_if<TensorRequirement>(&weight.from)) {
            needed.push_back(*tensor);
        }
    }
    if (std::string why = check_tensors(weights, needed); !why.empty()) {
        return why;
    }
    for (const auto& need : needed) {
        const std::string why = Kakshya::diagnose_conversion(weights.find(need.name)->spec(), Kakshya::TensorDType::of<float>());
        if (!why.empty()) {
            return std::format("tensor '{}' cannot become float32: {}", need.name, why);
        }
    }
    return {};
}

InferenceExecutionContext::InferenceExecutionContext(
    InferenceGraph graph, const Kakshya::TensorSet& weights, std::shared_ptr<GpuDispatchRecorder> recording)
    : GpuExecutionContext(GpuComputeConfig { .shader_path = linear_shader, .workgroup_size = { 16, 16, 1 }, .push_constant_size = sizeof(LinearPC) },
          !recording || recording->compute_isolated())
    , m_graph(std::move(graph))
    , m_recording(recording ? recording : std::make_shared<GpuDispatchRecorder>(true))
    , m_recording_is_private(!recording)
    , m_joins(!recording)
    , m_given(m_graph.inputs().size())
    , m_numbers(m_graph.number_count())
    , m_kept_states(m_graph.states().size())
{
    if (const std::string why = diagnose(m_graph, weights); !why.empty()) {
        fail<std::invalid_argument>(std::source_location::current(), "{}", why);
    }
    if (!ensure_gpu_ready()) {
        fail<std::runtime_error>(std::source_location::current(), "needs a graphics device and none is available");
    }
    upload_weights(weights);
    m_graph.release_values();
    if (const auto& streamed = m_graph.streamed()) {
        for (const auto& [input, settings] : streamed->every()) {
            const size_t index = input_index(input);
            const auto& shape = m_graph.input_specs()[index].shape;
            m_heard.push_back({ .input = index, .settings = settings, .outer = product(shape, 0, *settings.axis), .inner = product(shape, *settings.axis + 1, shape.size()) });
        }
    }

    for (size_t i = 0; i < m_graph.states().size(); ++i) {
        const auto& shape = m_graph.states()[i];
        const uint64_t count = TensorKernels::detail::element_count(shape);
        if (std::ranges::contains(shape, 0U) && (shape.back() != 0 || m_graph.grows_along({ static_cast<uint32_t>(i) }))) {
            continue;
        }
        if (count == 0) {
            fail<std::invalid_argument>(std::source_location::current(), "state {} has the shape {}, which holds nothing",
                i, TensorKernels::detail::shape_text(shape));
        }
        ensure_shared_buffer(StateSet, i, count, k_float, BufferUsageHint::COMPUTE);
    }
    zero_states();
    set_recording(m_recording);
    if (std::ranges::any_of(m_graph.start_weights(), &std::optional<InferenceGraph::Weight>::has_value)) {
        record_piece([this](GpuDispatchRecorder::Piece&) { copy_starts(); });
    }
}

InferenceExecutionContext::InferenceExecutionContext(const ExportedModel& model, std::shared_ptr<GpuDispatchRecorder> recording)
    : InferenceExecutionContext(model.graph, model.weights, std::move(recording))
{
}

InferenceExecutionContext::~InferenceExecutionContext()
{
    if (m_busy && Portal::Graphics::get_command_relay().is_initialized()) {
        discard();
    }
}

/**
 * Runs before the recording is attached, so the values go straight from the tensor to device memory. The host holds
 * one tensor at a time, and only where its elements are not float32 already.
 */
void InferenceExecutionContext::upload_weights(const Kakshya::TensorSet& weights)
{
    struct Placed {
        const Kakshya::TensorData* values;
        size_t weight;
    };
    std::vector<Placed> placed;
    std::vector<size_t> sizes;
    const auto halves = may_be_halved(m_graph);

    for (size_t i = 0; i < m_graph.weights().size(); ++i) {
        const auto& weight = m_graph.weights()[i];
        if (const auto* part = std::get_if<InferenceGraph::Part>(&weight.from)) {
            if (part->of.index >= i) {
                fail<std::invalid_argument>(std::source_location::current(), "weight {} is part of weight {}, which was not made before it", i, part->of.index);
            }
            const Packed whole = m_weights[part->of.index];
            m_weights.push_back({ .buffer = whole.buffer, .offset = whole.offset + (whole.half ? part->first / 2 : part->first), .address = whole.address, .half = whole.half });
            continue;
        }
        if (const auto* held = std::get_if<Tensor>(&weight.from)) {
            m_weights.push_back({ .address = (*held)->device_address() });
            continue;
        }
        const auto* needed = std::get_if<TensorRequirement>(&weight.from);
        const auto* values = needed ? weights.find(needed->name) : std::get<std::shared_ptr<const Kakshya::TensorData>>(weight.from).get();
        if (!values) {
            fail<std::invalid_argument>(std::source_location::current(), "the graph has let go of the values of weight {}", i);
        }
        const bool half = halves[i] != 0 && fits_halves(*values);
        const size_t elements = TensorKernels::detail::element_count(values->spec().shape);
        const size_t count = half ? (elements + 1) / 2 : elements;
        if (sizes.empty() || (sizes.back() > 0 && sizes.back() + count > k_weight_buffer_floats)) {
            sizes.push_back(0);
        }
        m_weights.push_back({ .buffer = sizes.size() - 1, .offset = sizes.back(), .half = half });
        placed.push_back({ .values = values, .weight = i });
        sizes.back() += (count + 3) / 4 * 4;
    }

    for (size_t buffer = 0; buffer < sizes.size(); ++buffer) {
        if (sizes[buffer] > 0) {
            ensure_shared_buffer(WeightSet, buffer, sizes[buffer], k_float, BufferUsageHint::COMPUTE);
        }
    }
    for (const auto& [values, weight] : placed) {
        const Packed at = m_weights[weight];
        const auto view = values->access();
        const std::string why = view
            ? with_float32(*view, [&](std::span<const float> floats) {
                  if (at.half) {
                      const auto halves_of_it = halved(floats);
                      upload_shared_part(WeightSet, at.buffer, bytes(at.offset), std::as_bytes(std::span(halves_of_it)));
                  } else {
                      upload_shared_part(WeightSet, at.buffer, bytes(at.offset), std::as_bytes(floats));
                  }
              })
            : std::string { "holds nothing that can be read" };
        if (!why.empty()) {
            fail<std::invalid_argument>(std::source_location::current(), "weight {}, '{}', {}", weight, values->spec().name, why);
        }
    }
}

std::vector<GpuBufferBinding> InferenceExecutionContext::declare_buffer_bindings() const
{
    return {};
}

size_t InferenceExecutionContext::input_index(InferenceGraph::Value input) const
{
    const auto& inputs = m_graph.inputs();
    const auto at = std::ranges::find(inputs, input.index, &InferenceGraph::Value::index);
    if (at == inputs.end()) {
        fail<std::invalid_argument>(std::source_location::current(), "value {} is not an input of the graph", input.index);
    }
    return static_cast<size_t>(at - inputs.begin());
}

void InferenceExecutionContext::refuse_streamed(size_t input) const
{
    if (std::ranges::contains(m_heard, input, &Heard::input)) {
        fail<std::invalid_argument>(std::source_location::current(), "input {} is a stream, whose samples are given to advance or append", input);
    }
}

void InferenceExecutionContext::set(InferenceGraph::Value input, std::vector<uint64_t> shape, std::span<const float> values)
{
    const size_t index = input_index(input);
    refuse_streamed(index);
    if (values.empty() || TensorKernels::detail::element_count(shape) != values.size()) {
        fail<std::invalid_argument>(std::source_location::current(), "{} values were given for an input of {}",
            values.size(), TensorKernels::detail::shape_text(shape));
    }
    give(index, std::move(shape), values);
}

void InferenceExecutionContext::give(size_t input, std::vector<uint64_t> shape, std::span<const float> values)
{
    make_room(InputSet, input, values.size(), BufferUsageHint::COMPUTE);
    record_piece([&](GpuDispatchRecorder::Piece&) {
        upload_shared_raw(InputSet, input, reinterpret_cast<const uint8_t*>(values.data()), values.size_bytes());
    });
    m_given[input] = Given { .spec = floats_of(std::move(shape)), .device_address = std::nullopt, .hold = nullptr, .work = nullptr };
}

void InferenceExecutionContext::cut_stream(std::span<const uint64_t> samples, uint64_t lead, uint64_t count)
{
    for (size_t i = 0; i < m_heard.size(); ++i) {
        const size_t index = m_heard[i].input;
        auto shape = m_graph.input_specs()[index].shape;
        shape[*m_heard[i].settings.axis] = samples[i];
        m_given[index] = Given { .spec = floats_of(std::move(shape)), .device_address = std::nullopt, .hold = nullptr, .work = nullptr };
    }
    for (const auto& cut : m_graph.streamed()->cuts) {
        set(cut.first, static_cast<uint32_t>(lead * cut.size));
        set(cut.count, static_cast<uint32_t>(count * cut.size));
    }
}

/**
 * Sample s of the stream lies at s modulo the size of the buffer, so samples stay where they are until others take
 * their place. A larger buffer takes over what is still read.
 */
void InferenceExecutionContext::ensure_heard(Heard& heard, uint64_t until)
{
    const uint64_t needed = until - std::min(heard.first, until);
    if (needed <= heard.room) {
        return;
    }
    const size_t binding = stream_binding(heard);
    const uint64_t had = heard.room;
    const auto hold = shared_hold(StreamSet, binding);
    const uint64_t before = shared_buffer_address(StreamSet, binding);
    heard.room = std::max<uint64_t>(needed, had + had / 2);
    renew_shared_buffer(StreamSet, binding, heard.room * heard.floats(), k_float, BufferUsageHint::COMPUTE);
    const uint64_t now = shared_buffer_address(StreamSet, binding);
    std::vector<DependencyStage> moves;
    for (uint64_t at = heard.first; at < heard.on_device;) {
        const uint64_t run = std::min({ heard.on_device - at, had - at % had, heard.room - at % heard.room });
        moves.push_back(map_stage(before + bytes(at % had * heard.inner), now + bytes(at % heard.room * heard.inner),
            narrow(heard.outer), narrow(run * heard.inner), narrow(had * heard.inner), narrow(heard.room * heard.inner)));
        moves.back().concurrent = moves.size() > 1;
        at += run;
    }
    if (!moves.empty()) {
        record_piece([&](GpuDispatchRecorder::Piece& piece) {
            record_stages(moves);
            piece.release_after([hold] { });
        });
    }
}

void InferenceExecutionContext::for_each_heard(const Heard& heard, uint64_t from, uint64_t until, const std::function<void(uint64_t, uint64_t, uint64_t)>& use) const
{
    for (uint64_t at = from; at < until;) {
        const uint64_t run = std::min(until - at, heard.room - at % heard.room);
        use(at, shared_buffer_address(StreamSet, stream_binding(heard)) + bytes(at % heard.room * heard.inner), run);
        at += run;
    }
}

/** What no result reads any more is left out. */
void InferenceExecutionContext::put_heard(Heard& heard, uint64_t until)
{
    if (until <= heard.on_device) {
        return;
    }
    const uint64_t from = std::max(heard.on_device, std::min(heard.first, until));
    const size_t skipped = static_cast<size_t>((from - heard.on_device) * heard.floats());
    const size_t taken = static_cast<size_t>((until - heard.on_device) * heard.floats());
    const auto fresh = std::span(heard.fresh).subspan(heard.fresh_from);
    heard.on_device = from;
    ensure_heard(heard, until);
    if (until > from && heard.outer == 1) {
        record_piece([&](GpuDispatchRecorder::Piece&) {
            for (uint64_t at = from; at < until;) {
                const uint64_t run = std::min(until - at, heard.room - at % heard.room);
                upload_shared_part(StreamSet, stream_binding(heard), bytes(at % heard.room * heard.inner),
                    std::as_bytes(fresh.subspan(skipped + static_cast<size_t>((at - from) * heard.inner), static_cast<size_t>(run * heard.inner))));
                at += run;
            }
        });
    } else if (until > from) {
        const uint64_t count = until - from;
        std::vector<float> laid(count * heard.floats());
        for (uint64_t sample = 0; sample < count; ++sample) {
            for (uint64_t lane = 0; lane < heard.outer; ++lane) {
                const auto values = fresh.subspan(skipped + static_cast<size_t>((sample * heard.outer + lane) * heard.inner), static_cast<size_t>(heard.inner));
                std::ranges::copy(values, laid.begin() + static_cast<std::ptrdiff_t>((lane * count + sample) * heard.inner));
            }
        }
        const size_t staged = m_heard.size() + stream_binding(heard);
        ensure_shared_buffer(StreamSet, staged, laid.size(), k_float, BufferUsageHint::COMPUTE);
        record_piece([&](GpuDispatchRecorder::Piece&) {
            upload_shared_part(StreamSet, staged, 0, std::as_bytes(std::span(laid)));
            std::vector<DependencyStage> copies;
            for_each_heard(heard, from, until, [&](uint64_t at, uint64_t address, uint64_t run) {
                copies.push_back(map_stage(shared_buffer_address(StreamSet, staged) + bytes((at - from) * heard.inner), address,
                    narrow(heard.outer), narrow(run * heard.inner), narrow(count * heard.inner), narrow(heard.room * heard.inner)));
                copies.back().concurrent = copies.size() > 1;
            });
            record_stages(copies);
        });
    }
    heard.on_device = until;
    heard.fresh_from += taken;
    if (heard.fresh_from >= heard.fresh.size() / 2) {
        heard.fresh.erase(heard.fresh.begin(), heard.fresh.begin() + static_cast<std::ptrdiff_t>(heard.fresh_from));
        heard.fresh_from = 0;
    }
}

/** The input is the samples from first up to last, and zeros where there are none. */
void InferenceExecutionContext::give_heard(Heard& heard, int64_t first, int64_t last)
{
    const size_t index = heard.input;
    const auto from = static_cast<uint64_t>(std::max<int64_t>(first, 0));
    const uint64_t until = std::min(static_cast<uint64_t>(std::max<int64_t>(last, 0)), heard.received);
    const auto length = static_cast<uint64_t>(last - first);
    put_heard(heard, until);
    make_room(InputSet, index, length * heard.floats(), BufferUsageHint::COMPUTE);
    record_piece([&](GpuDispatchRecorder::Piece&) {
        if (first < 0 || last > static_cast<int64_t>(until)) {
            fill_shared(InputSet, index, 0);
        }
        std::vector<DependencyStage> copies;
        for_each_heard(heard, from, until, [&](uint64_t at, uint64_t address, uint64_t run) {
            copies.push_back(map_stage(address, shared_buffer_address(InputSet, index) + bytes(static_cast<uint64_t>(static_cast<int64_t>(at) - first) * heard.inner),
                narrow(heard.outer), narrow(run * heard.inner), narrow(heard.room * heard.inner), narrow(length * heard.inner)));
            copies.back().concurrent = copies.size() > 1;
        });
        record_stages(copies);
    });
}

void InferenceExecutionContext::forget_streams()
{
    m_come = {};
    for (auto& heard : m_heard) {
        heard.fresh.clear();
        heard.fresh_from = 0;
        heard.first = heard.on_device = heard.received = 0;
    }
}

void InferenceExecutionContext::begin_part(bool has_samples)
{
    refuse_outstanding();
    if (!m_graph.streamed()) {
        fail<std::logic_error>(std::source_location::current(), "no input of the graph is a stream; declare one with InferenceGraph::stream");
    }
    if (has_samples && m_come.ending) {
        fail<std::logic_error>(std::source_location::current(), "the stream is ending; run its last results or call reset_state before adding samples");
    }
    if (m_come.follows_another) {
        reset_state();
    }
}

InferenceExecutionContext::Heard& InferenceExecutionContext::heard_as(InferenceGraph::Value input)
{
    const size_t index = input_index(input);
    const auto heard = std::ranges::find(m_heard, index, &Heard::input);
    if (heard == m_heard.end()) {
        fail<std::invalid_argument>(std::source_location::current(), "input {} is not a stream; give it with set", index);
    }
    return *heard;
}

void InferenceExecutionContext::take_samples(Heard& heard, std::span<const float> samples)
{
    if (samples.size() % heard.floats() != 0) {
        fail<std::invalid_argument>(std::source_location::current(), "{} values are no whole samples of a stream that has {} in each", samples.size(), heard.floats());
    }
    const uint64_t count = samples.size() / heard.floats();
    if (heard.outer == 1) {
        heard.fresh.insert(heard.fresh.end(), samples.begin(), samples.end());
    } else {
        for (uint64_t sample = 0; sample < count; ++sample) {
            for (uint64_t lane = 0; lane < heard.outer; ++lane) {
                const auto values = samples.subspan(static_cast<size_t>((lane * count + sample) * heard.inner), static_cast<size_t>(heard.inner));
                heard.fresh.insert(heard.fresh.end(), values.begin(), values.end());
            }
        }
    }
    heard.received += count;
}

size_t InferenceExecutionContext::advance(std::span<const float> samples, bool flush_tail)
{
    begin_part(!samples.empty());
    take_samples(m_heard.front(), samples);
    return next_part(flush_tail);
}

size_t InferenceExecutionContext::advance_by(const Tensor& samples, bool flush_tail)
{
    const bool none = !samples || samples->get_total_elements() == 0;
    begin_part(!none);
    if (!none) {
        take_samples(m_heard.front(), samples);
    }
    return next_part(flush_tail);
}

void InferenceExecutionContext::append(InferenceGraph::Value input, std::span<const float> samples)
{
    begin_part(!samples.empty());
    take_samples(heard_as(input), samples);
}

void InferenceExecutionContext::append(InferenceGraph::Value input, const Tensor& samples)
{
    const bool none = !samples || samples->get_total_elements() == 0;
    begin_part(!none);
    auto& heard = heard_as(input);
    if (!none) {
        take_samples(heard, samples);
    }
}

void InferenceExecutionContext::take_samples(Heard& heard, const Tensor& samples)
{
    const uint64_t count = samples->get_total_elements() / heard.floats();
    auto wanted = m_graph.input_specs()[heard.input].shape;
    wanted[*heard.settings.axis] = count;
    const auto several = std::views::filter([](uint64_t extent) { return extent != 1; });
    if (!std::ranges::equal(samples->spec().shape | several, wanted | several)) {
        fail<std::invalid_argument>(std::source_location::current(), "a stream of {} along axis {} was given {}",
            TensorKernels::detail::shape_text(m_graph.input_specs()[heard.input].shape), *heard.settings.axis, TensorKernels::detail::shape_text(samples->spec().shape));
    }
    const bool here = is_uploaded(*samples) || held_here(samples, "the stream");
    if (!here) {
        const auto view = samples->view();
        const std::string why = view ? with_float32(*view, [&](std::span<const float> values) { take_samples(heard, values); })
                                     : std::string { "holds nothing that can be read" };
        if (!why.empty()) {
            fail<std::invalid_argument>(std::source_location::current(), "the tensor {}", why);
        }
        return;
    }

    put_heard(heard, heard.received);
    const uint64_t begin = heard.received;
    const uint64_t until = begin + count;
    const uint64_t from = std::max(begin, std::min(heard.first, until));
    heard.on_device = from;
    ensure_heard(heard, until);
    record_piece([&](GpuDispatchRecorder::Piece& piece) {
        std::vector<DependencyStage> copies;
        for_each_heard(heard, from, until, [&](uint64_t at, uint64_t address, uint64_t run) {
            copies.push_back(map_stage(samples->device_address() + bytes((at - begin) * heard.inner), address,
                narrow(heard.outer), narrow(run * heard.inner), narrow(count * heard.inner), narrow(heard.room * heard.inner)));
            copies.back().concurrent = copies.size() > 1;
        });
        record_stages(copies);
        piece.release_after([hold = samples->device_hold()] { });
    });
    heard.received = until;
    heard.on_device = until;
}

size_t InferenceExecutionContext::next_part(bool flush_tail)
{
    const bool any = std::ranges::any_of(m_heard, [](const Heard& heard) { return heard.received > 0; });
    m_come.ending = m_come.ending || (flush_tail && any);

    const uint64_t context = m_heard.front().settings.context;
    const auto complete = [](const Heard& heard, uint64_t ahead) {
        const uint64_t hop = heard.settings.hop_size;
        const uint64_t reach = heard.settings.after + ahead * hop;
        return heard.received >= reach && heard.received > 0 ? (heard.received - reach) / hop + 1 : 0;
    };
    uint64_t total = 1;
    uint64_t available = std::numeric_limits<uint64_t>::max();
    uint64_t most = available;
    for (const auto& heard : m_heard) {
        total = std::max({ total, heard.received / heard.settings.hop_size, complete(heard, 0) });
        available = std::min(available, complete(heard, context));
        most = std::min<uint64_t>(most, heard.settings.max_results);
    }
    available = m_come.ending ? total : available;
    const uint64_t next = m_come.next;
    const uint64_t count = available > next ? std::min<uint64_t>(available - next, most) : 0;

    if (count > 0) {
        const uint64_t begin = next > context ? next - context : 0;
        const uint64_t end = m_come.ending ? std::min(next + count + context, total) : next + count + context;
        std::vector<uint64_t> lengths;
        for (auto& heard : m_heard) {
            const uint64_t hop = heard.settings.hop_size;
            const int64_t first = static_cast<int64_t>(begin * hop) - static_cast<int64_t>(heard.settings.before);
            int64_t last = static_cast<int64_t>((end - 1) * hop + heard.settings.after);
            if (m_come.ending && context > 0 && end == total && m_heard.size() == 1) {
                last = std::max(last, static_cast<int64_t>(heard.received));
            }
            give_heard(heard, first, last);
            lengths.push_back(static_cast<uint64_t>(last - first));
        }
        cut_stream(lengths, next - begin, count);
        m_come.next += count;
    }

    if (m_come.ending && m_come.next >= total) {
        forget_streams();
        m_come.follows_another = true;
        return static_cast<size_t>(count);
    }
    const uint64_t begin = m_come.next > context ? m_come.next - context : 0;
    for (auto& heard : m_heard) {
        const uint64_t at = begin * heard.settings.hop_size;
        const uint64_t needed = at > heard.settings.before ? at - heard.settings.before : 0;
        heard.first = std::max(heard.first, std::min(needed, heard.received));
    }
    return static_cast<size_t>(count);
}

void InferenceExecutionContext::set(InferenceGraph::Value input, std::vector<uint64_t> shape, uint64_t device_address)
{
    const size_t index = input_index(input);
    refuse_streamed(index);
    if (device_address == 0) {
        fail<std::invalid_argument>(std::source_location::current(), "input {} was given no device address", index);
    }
    m_given[index] = Given { .spec = floats_of(std::move(shape)), .device_address = device_address, .hold = nullptr, .work = nullptr };
}

void InferenceExecutionContext::set(InferenceGraph::Value input, std::vector<uint64_t> shape, const Tensor& values)
{
    const size_t index = input_index(input);
    refuse_streamed(index);
    if (!values) {
        fail<std::invalid_argument>(std::source_location::current(), "input {} was given no tensor", index);
    }
    if (TensorKernels::detail::element_count(shape) != values->get_total_elements()) {
        fail<std::invalid_argument>(std::source_location::current(), "a tensor of {} was given for an input of {}",
            TensorKernels::detail::shape_text(values->spec().shape), TensorKernels::detail::shape_text(shape));
    }

    auto spec = with_roles_of(values->spec(), shape);
    if (is_uploaded(*values)) {
        m_given[index] = Given { .spec = std::move(spec), .device_address = values->device_address(), .hold = values->device_hold(), .work = nullptr };
        return;
    }
    if (const auto work = held_here(values, std::format("input {}", index))) {
        m_given[index] = Given { .spec = std::move(spec), .device_address = values->device_address(), .hold = values->device_hold(), .work = work };
        return;
    }

    const auto view = values->view();
    if (!view) {
        fail<std::invalid_argument>(std::source_location::current(), "the tensor holds nothing that can be read");
    }
    const std::string why = with_float32(*view, [&](std::span<const float> floats) { set(input, std::move(shape), floats); });
    if (!why.empty()) {
        fail<std::invalid_argument>(std::source_location::current(), "the tensor {}", why);
    }
    m_given[index]->spec = std::move(spec);
}

std::shared_ptr<RecordedWork> InferenceExecutionContext::held_here(const Tensor& values, std::string_view what)
{
    const auto work = std::dynamic_pointer_cast<RecordedWork>(values->device_work());
    if (!work || values->spec().dtype != Kakshya::TensorDType::of<float>()
        || work->recorder()->compute_isolated() != m_recording->compute_isolated()) {
        return nullptr;
    }
    const bool joins = m_joins && work->is_open_to_others();
    if (work->has_failed() || (work->recorder() != m_recording && !joins && !work->start())) {
        fail<std::runtime_error>(std::source_location::current(), "the work that writes {} failed", what);
    }
    if (joins) {
        move_to(work->recorder());
    }
    return work;
}

void InferenceExecutionContext::set(InferenceGraph::Number number, uint32_t value)
{
    if (number.index >= m_numbers.size()) {
        fail<std::invalid_argument>(std::source_location::current(), "the graph has {} numbers and no number {}", m_numbers.size(), number.index);
    }
    m_numbers[number.index] = value;
}

SharedSlot InferenceExecutionContext::input_slot(InferenceGraph::Value input, std::vector<uint64_t> shape)
{
    const size_t index = input_index(input);
    refuse_streamed(index);
    const uint64_t count = TensorKernels::detail::element_count(shape);
    if (count == 0) {
        fail<std::invalid_argument>(std::source_location::current(), "input {} of {} holds nothing", index, TensorKernels::detail::shape_text(shape));
    }
    m_joins = false;
    make_room(InputSet, index, count, BufferUsageHint::COMPUTE);
    m_given[index] = Given { .spec = floats_of(std::move(shape)), .device_address = std::nullopt, .hold = nullptr, .work = nullptr };
    return shared_slot(InputSet, index);
}

InferenceExecutionContext::Tensor InferenceExecutionContext::weight(InferenceGraph::Weight weight) const
{
    if (weight.index >= m_weights.size()) {
        fail<std::invalid_argument>(std::source_location::current(), "the graph has {} weights and no weight {}", m_weights.size(), weight.index);
    }
    const auto& source = m_graph.weights()[weight.index];
    if (const auto* held = std::get_if<Tensor>(&source.from)) {
        return *held;
    }
    const Packed at = m_weights[weight.index];
    if (at.address != 0) {
        fail<std::invalid_argument>(std::source_location::current(), "weight {} is part of one that another context holds", weight.index);
    }
    if (at.half) {
        fail<std::invalid_argument>(std::source_location::current(), "weight {} is kept in half precision, and a graph takes float32", weight.index);
    }
    const auto lies_in = shared_slot(WeightSet, at.buffer);
    return Kakshya::TensorContainer::holding(TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), source.shape),
        { .address = weight_address(weight.index), .keep = lies_in.hold(), .read = lies_in.reader(bytes(at.offset)) });
}

void InferenceExecutionContext::hand_over(InferenceGraph::Value value, GpuDispatchRecorder& next)
{
    if (!held_slot(value)) {
        fail<std::invalid_argument>(std::source_location::current(), "value {} has no buffer to hand over", value.index);
    }
    const auto& place = m_plan->places[value.index];
    static_cast<void>(recording());
    if (place.home == InferencePlan::Home::Own) {
        hand_over_shared(OwnSet, place.root, next);
    } else {
        hand_over_shared(InputSet, input_index({ .index = place.root }), next);
    }
}

void InferenceExecutionContext::move_to(std::shared_ptr<GpuDispatchRecorder> recording)
{
    if (recording == m_recording) {
        return;
    }
    if (m_last) {
        static_cast<void>(m_last->start());
    }
    for (size_t i = 0; i < m_given.size(); ++i) {
        if (m_given[i] && m_given[i]->work && !m_given[i]->work->start()) {
            fail<std::runtime_error>(std::source_location::current(), "the work that writes input {} failed", i);
        }
    }
    move_to_recording(recording);
    m_recording = std::move(recording);

    if (m_last && !m_last->is_complete()) {
        const auto behind = m_recording->begin_piece();
        static_cast<void>(behind->command());
        m_recording->push(behind);
    }
}

void InferenceExecutionContext::share_recording(std::shared_ptr<GpuDispatchRecorder> recording)
{
    const bool given = recording != nullptr;
    move_to(given ? std::move(recording) : std::make_shared<GpuDispatchRecorder>(m_recording->compute_isolated()));
    m_recording_is_private = !given;
    m_joins = !given;
}

std::shared_ptr<GpuDispatchRecorder> InferenceExecutionContext::recording()
{
    if (m_recording_is_private) {
        share_recording(std::make_shared<GpuDispatchRecorder>(m_recording->compute_isolated()));
    }
    return m_recording;
}

void InferenceExecutionContext::record_piece(const std::function<void(GpuDispatchRecorder::Piece&)>& work)
{
    const auto piece = m_recording->begin_piece();
    {
        const RecordingInto into(*this, piece);
        work(*piece);
    }
    m_recording->push(piece);
    m_last = std::make_shared<RecordedWork>(m_recording, piece, m_recording_is_private);
}

void InferenceExecutionContext::make_room(uint32_t set, size_t binding, uint64_t floats, BufferUsageHint hint)
{
    const auto given_out = m_given_out.find({ set, binding });
    const bool held = given_out != m_given_out.end() && !given_out->second.expired();
    if (given_out != m_given_out.end()) {
        m_given_out.erase(given_out);
    }
    if (held) {
        renew_shared_buffer(set, binding, floats, k_float, hint);
    } else {
        ensure_shared_buffer(set, binding, floats, k_float, hint);
    }
}

/**
 * The roles of the inputs are labels here. A graph that would refuse one runs as if none had been given.
 */
void InferenceExecutionContext::replan()
{
    std::vector<TensorSpec> specs;
    specs.reserve(m_given.size());
    for (size_t i = 0; i < m_given.size(); ++i) {
        if (!m_given[i]) {
            fail<std::logic_error>(std::source_location::current(), "input {} was never set", i);
        }
        specs.push_back(m_given[i]->spec);
    }
    std::vector<uint32_t> numbers;
    numbers.reserve(m_numbers.size());
    for (size_t i = 0; i < m_numbers.size(); ++i) {
        if (!m_numbers[i]) {
            fail<std::logic_error>(std::source_location::current(), "number {} was never set", i);
        }
        numbers.push_back(*m_numbers[i]);
    }
    std::vector<uint64_t> lengths;
    std::ranges::transform(m_kept_states, std::back_inserter(lengths), &Kept::length);
    if (m_plan && lengths == m_planned_lengths && std::ranges::equal(specs, m_planned, same_layout) && (numbers == m_planned_numbers || m_graph.holds_for(*m_plan, numbers))) {
        m_planned_numbers = std::move(numbers);
        return;
    }
    auto plan = m_graph.plan(specs, numbers, lengths);
    if (!plan) {
        auto plain = specs;
        std::ranges::for_each(plain, [](TensorSpec& spec) { spec.axes.clear(); });
        plan = m_graph.plan(plain, numbers, lengths);
    }
    if (!plan) {
        fail<std::invalid_argument>(std::source_location::current(), "{}", plan.error());
    }
    m_plan = std::move(*plan);
    m_planned = std::move(specs);
    m_planned_numbers = std::move(numbers);
    m_planned_lengths = std::move(lengths);
}

void InferenceExecutionContext::ensure_memory()
{
    if (m_plan->scratch > 0) {
        ensure_shared_buffer(ScratchSet, 0, m_plan->scratch, k_float, BufferUsageHint::COMPUTE);
    }
    for (size_t i = 0; i < m_plan->states.size(); ++i) {
        if (!std::ranges::contains(m_graph.states()[i], 0U)) {
            continue;
        }
        const uint64_t floats = TensorKernels::detail::element_count(m_plan->states[i]);
        if (std::ranges::contains(m_graph.fresh_states(), i, &InferenceGraph::State::index)) {
            ensure_shared_buffer(StateSet, i, floats, k_float, BufferUsageHint::COMPUTE);
        } else if (!m_graph.grows_along({ static_cast<uint32_t>(i) })) {
            keep_rows(i, floats);
        }
    }
    for (size_t i = 0; i < m_plan->states.size(); ++i) {
        if (!m_kept_states[i].hold) {
            m_kept_states[i].address = shared_buffer_address(StateSet, i);
        }
        const auto info = shared_buffer_info(StateSet, i);
        if (const uint64_t floats = TensorKernels::detail::element_count(m_plan->next_states[i]); floats > (info ? info->element_count : 0)) {
            renew_state(i, floats);
        }
    }
    const auto own = [&](InferenceGraph::Value value) {
        const auto& place = m_plan->places[value.index];
        if (place.home == InferencePlan::Home::Own) {
            make_room(OwnSet, place.root, *m_plan->values[value.index].element_count(), BufferUsageHint::COMPUTE);
        }
    };
    for (const auto& list : { m_graph.outputs(), m_graph.kept() }) {
        std::ranges::for_each(list, own);
    }
    if (const auto limited = std::ranges::count_if(m_graph.steps(), [](const InferenceGraph::Step& step) { return step.limit.has_value(); }); limited > 0) {
        ensure_shared_buffer(GroupsSet, 0, 3 * static_cast<size_t>(limited), GpuBufferBinding::ElementType::UINT32, BufferUsageHint::COMPUTE);
    }
}

void InferenceExecutionContext::renew_state(size_t state, uint64_t floats)
{
    const auto info = shared_buffer_info(StateSet, state);
    const uint64_t room = info ? info->element_count : 0;
    if (auto& hold = m_kept_states[state].hold; !hold) {
        hold = shared_hold(StateSet, state);
    }
    renew_shared_buffer(StateSet, state, std::max<uint64_t>(floats, room + room / 2), k_float, BufferUsageHint::COMPUTE);
}

void InferenceExecutionContext::keep_rows(size_t state, uint64_t floats)
{
    auto& kept = m_kept_states[state];
    const float start = m_graph.state_starts()[state];
    const auto info = shared_buffer_info(StateSet, state);
    if (floats > (info ? info->element_count : 0)) {
        const uint64_t before = shared_buffer_address(StateSet, state);
        renew_state(state, floats);
        record_piece([&](GpuDispatchRecorder::Piece& piece) {
            fill_shared(StateSet, state, std::bit_cast<uint32_t>(start));
            if (kept.held > 0) {
                const auto count = narrow(kept.held);
                record_stages({ TensorKernels::map_stage(before, shared_buffer_address(StateSet, state), 1, count, count, count) });
            }
            piece.release_after([hold = std::move(kept.hold)] { });
        });
    } else if (floats > kept.held) {
        record_piece([&](GpuDispatchRecorder::Piece&) {
            const uint64_t fresh = shared_buffer_address(StateSet, state) + bytes(kept.held);
            const auto count = narrow(floats - kept.held);
            record_stages({ TensorKernels::map_stage(fresh, fresh, 1, count, count, count, TensorKernels::Activation::Clamp, 1.0F, 0.0F, start, start) });
        });
    }
    kept.held = floats;
}

uint64_t InferenceExecutionContext::value_address(uint32_t value) const
{
    const auto& place = m_plan->places[value];
    switch (place.home) {
    case InferencePlan::Home::Input: {
        const size_t index = input_index({ place.root });
        return m_given[index]->device_address ? *m_given[index]->device_address : shared_buffer_address(InputSet, index);
    }
    case InferencePlan::Home::Own:
        return shared_buffer_address(OwnSet, place.root);
    case InferencePlan::Home::Weight:
        return weight_address(place.weight);
    case InferencePlan::Home::State:
        return m_kept_states[place.state].address;
    default:
        return shared_buffer_address(ScratchSet, 0) + bytes(place.offset);
    }
}

uint64_t InferenceExecutionContext::weight_address(uint32_t weight) const
{
    const Packed at = m_weights[weight];
    return (at.address != 0 ? at.address : shared_buffer_address(WeightSet, at.buffer)) + bytes(at.offset);
}

void InferenceExecutionContext::refuse_outstanding() const
{
    if (m_busy) {
        fail<std::logic_error>(std::source_location::current(), "an earlier submit has not been taken");
    }
}

void InferenceExecutionContext::plan_run()
{
    refuse_outstanding();
    m_reading.clear();
    replan();
    ensure_memory();
}

void InferenceExecutionContext::prepare()
{
    refuse_outstanding();
    if (!m_heard.empty() && !m_given[m_heard.front().input]) {
        std::vector<uint64_t> samples;
        for (const auto& heard : m_heard) {
            samples.push_back(uint64_t { heard.settings.before } + heard.settings.after);
            make_room(InputSet, heard.input, samples.back() * heard.floats(), BufferUsageHint::COMPUTE);
        }
        cut_stream(samples, 0, 1);
    }
    plan_run();
}

std::vector<DependencyStage> InferenceExecutionContext::stages_of(uint32_t index) const
{
    const auto& step = m_graph.steps()[index];
    const auto& planned = m_plan->steps[index];
    std::vector<DependencyStage> stages;
    StepStages make { .out = stages, .inputs = {}, .from = {}, .weights = {}, .states = {}, .numbers = {},
        .result = m_plan->values[step.result.index], .to = value_address(step.result.index),
        .work = planned.work ? shared_buffer_address(ScratchSet, 0) + bytes(*planned.work) : 0,
        .copies_input = planned.copies_input };
    for (const auto value : step.from) {
        make.inputs.push_back(m_plan->values[value.index]);
        make.from.push_back(value_address(value.index));
    }
    for (const auto weight : step.weights) {
        make.weights.push_back(weight_address(weight.index));
    }
    for (const auto state : step.states) {
        make.states.push_back(std::holds_alternative<Recall>(step.layer) ? m_kept_states[state.index].address : shared_buffer_address(StateSet, state.index));
    }
    for (const auto number : step.numbers) {
        make.numbers.push_back(m_planned_numbers[number.index]);
    }
    if (std::ranges::contains(make.result.shape, 0U)) {
        return stages;
    }
    std::visit(make, step.layer);
    if (!step.weights.empty() && m_weights[step.weights.front().index].half) {
        for (auto& stage : stages) {
            stage = with_half_weights(std::move(stage));
        }
    }
    return stages;
}

/** The workgroups of every step that a count limits are worked out at once, ahead of the first group that needs them. */
void InferenceExecutionContext::record()
{
    plan_run();
    const auto& order = m_plan->order;
    std::vector<std::vector<DependencyStage>> made;
    made.reserve(order.size());
    std::map<uint32_t, std::vector<DependencyStage>> counted;
    uint32_t limited = 0;
    for (const uint32_t i : order) {
        auto& stages = made.emplace_back(stages_of(i));
        const auto& step = m_graph.steps()[i];
        if (!step.limit) {
            continue;
        }
        if (auto groups = groups_by_count(step, stages, m_plan->values[step.result.index].shape)) {
            const size_t offset = size_t { 3 } * sizeof(uint32_t) * limited++;
            groups->count = value_address(step.limit->count.index);
            groups->most_rows = narrow(m_plan->values[step.result.index].shape[step.limit->axis]);
            groups->dst = shared_buffer_address(GroupsSet, 0) + offset;
            auto& before = counted[step.limit->count.index];
            before.push_back(groups_stage(*groups));
            before.back().concurrent = before.size() > 1;
            stages.front().indirect_groups = IndirectGroupsSource { .set = GroupsSet, .binding = 0, .offset_bytes = static_cast<uint32_t>(offset) };
        }
    }

    std::vector<DependencyStage> stages;
    for (size_t begin = 0, end = 0; begin < order.size(); begin = end) {
        std::vector<std::vector<DependencyStage>> group;
        std::vector<std::vector<DependencyStage>> groups_ahead;
        for (; end < order.size() && m_plan->steps[order[end]].group == m_plan->steps[order[begin]].group; ++end) {
            if (const auto& limit = m_graph.steps()[order[end]].limit; limit && counted.contains(limit->count.index)) {
                groups_ahead.push_back(std::move(counted.extract(limit->count.index).mapped()));
            }
            group.push_back(std::move(made[end]));
        }
        run_together(groups_ahead, stages);
        run_together(group, stages);
    }
    record_piece([&](GpuDispatchRecorder::Piece& piece) {
        for (const auto state : m_graph.fresh_states()) {
            fill_shared(StateSet, state.index, std::bit_cast<uint32_t>(m_graph.state_starts()[state.index]));
        }
        record_stages(stages);
        for (const auto& given : m_given) {
            if (given->hold) {
                piece.release_after([hold = given->hold] { });
            }
        }
        for (auto& kept : m_kept_states) {
            if (kept.hold) {
                piece.release_after([hold = std::move(kept.hold)] { });
            }
        }
    });
    for (uint32_t i = 0; i < m_kept_states.size(); ++i) {
        if (const auto along = m_graph.grows_along({ i })) {
            m_kept_states[i].length = m_plan->next_states[i][*along];
        }
    }
    m_run = m_last;
}

void InferenceExecutionContext::submit()
{
    refuse_outstanding();
    if (m_run) {
        for (const auto value : m_graph.outputs()) {
            const auto& place = m_plan->places[value.index];
            if (place.home != InferencePlan::Home::Own || m_reading.contains(place.root)) {
                continue;
            }
            const auto back = std::make_shared<ReadBack>(shared_slot(OwnSet, place.root), 0, bytes(*m_plan->values[value.index].element_count()), m_run);
            if (auto copied = back->record_on(m_recording)) {
                m_last = std::move(copied);
                m_reading.emplace(place.root, back);
            }
        }
    }
    static_cast<void>(m_recording->submit());
    m_outstanding = m_last;
    m_busy = true;
}

bool InferenceExecutionContext::ready() const
{
    return !m_outstanding || m_outstanding->is_complete();
}

bool InferenceExecutionContext::take()
{
    if (!m_busy || !ready()) {
        return false;
    }
    m_outstanding.reset();
    m_busy = false;
    return true;
}

void InferenceExecutionContext::discard()
{
    if (m_outstanding) {
        static_cast<void>(m_outstanding->wait());
        m_outstanding.reset();
    }
    m_busy = false;
}

void InferenceExecutionContext::reset_state()
{
    forget_streams();
    if (!m_graph.states().empty()) {
        record_piece([this](GpuDispatchRecorder::Piece&) {
            zero_states();
            copy_starts();
        });
    }
}

void InferenceExecutionContext::zero_states()
{
    for (size_t i = 0; i < m_graph.states().size(); ++i) {
        if (!std::ranges::contains(m_graph.states()[i], 0U)) {
            fill_shared(StateSet, i, std::bit_cast<uint32_t>(m_graph.state_starts()[i]));
        }
        m_kept_states[i] = {};
    }
}

void InferenceExecutionContext::copy_starts()
{
    std::vector<DependencyStage> copies;
    for (size_t i = 0; i < m_graph.states().size(); ++i) {
        if (const auto& start = m_graph.start_weights()[i]) {
            const auto count = narrow(TensorKernels::detail::element_count(m_graph.states()[i]));
            copies.push_back(TensorKernels::map_stage(weight_address(start->index), shared_buffer_address(StateSet, i), 1, count, count, count));
            copies.back().concurrent = copies.size() > 1;
        }
    }
    if (!copies.empty()) {
        record_stages(copies);
    }
}

std::optional<TensorSpec> InferenceExecutionContext::spec(InferenceGraph::Value value) const
{
    return m_plan && value.index < m_plan->values.size() ? std::optional(m_plan->values[value.index]) : std::nullopt;
}

SharedSlot InferenceExecutionContext::slot(InferenceGraph::Value value) const
{
    m_joins = false;
    return held_slot(value);
}

SharedSlot InferenceExecutionContext::held_slot(InferenceGraph::Value value) const
{
    if (!m_plan || value.index >= m_plan->places.size()) {
        return {};
    }
    const auto& place = m_plan->places[value.index];
    if (place.home == InferencePlan::Home::Own) {
        return shared_slot(OwnSet, place.root);
    }
    if (place.home == InferencePlan::Home::Input) {
        const size_t index = input_index({ place.root });
        return m_given[index]->device_address ? SharedSlot {} : shared_slot(InputSet, index);
    }
    return {};
}

std::shared_ptr<RecordedWork> InferenceExecutionContext::work_of(InferenceGraph::Value value) const
{
    return m_plan->places[value.index].home == InferencePlan::Home::Own ? m_run : m_last;
}

InferenceExecutionContext::Tensor InferenceExecutionContext::tensor(InferenceGraph::Value value) const
{
    if (!held_slot(value)) {
        return nullptr;
    }
    auto spec = m_plan->values[value.index];
    if (std::ranges::count(spec.axes, Kakshya::DataDimension::Role::CHANNEL, &Kakshya::DataDimension::role) > 1) {
        spec.axes.clear();
    }
    return tensor(value, 0, std::move(spec));
}

InferenceExecutionContext::Tensor InferenceExecutionContext::tensor(InferenceGraph::Value value, uint64_t first, TensorSpec layout) const
{
    const auto held = held_slot(value);
    if (!held) {
        return nullptr;
    }
    const auto count = layout.element_count();
    if (layout.dtype != Kakshya::TensorDType::of<float>() || !layout.is_contiguous() || !count) {
        fail<std::invalid_argument>(std::source_location::current(), "part of a value is contiguous float32");
    }
    refuse_past(value, first, *count);
    const auto& place = m_plan->places[value.index];
    const bool own = place.home == InferencePlan::Home::Own;
    auto& given_out = m_given_out[{ own ? OwnSet : InputSet, own ? place.root : input_index({ .index = place.root }) }];
    auto keep = given_out.lock();
    if (!keep) {
        keep = std::make_shared<const std::shared_ptr<const void>>(held.hold());
        given_out = keep;
    }
    const auto work = work_of(value);
    const auto back = work ? std::make_shared<ReadBack>(held, bytes(first), bytes(*count), work) : nullptr;
    return Kakshya::TensorContainer::holding(std::move(layout),
        { .address = held.address() + bytes(first), .keep = std::move(keep),
            .read = back ? [back](std::span<std::byte> destination) { return back->read(destination); } : held.reader(bytes(first)),
            .work = back ? work->with_values(back) : nullptr });
}

void InferenceExecutionContext::refuse_past(InferenceGraph::Value value, uint64_t first, uint64_t count) const
{
    const uint64_t whole = *m_plan->values[value.index].element_count();
    if (first > whole || count > whole - first) {
        fail<std::invalid_argument>(std::source_location::current(), "value {} has {} elements, and {} from {} on were asked for", value.index, whole, count, first);
    }
}

std::vector<float> InferenceExecutionContext::read(InferenceGraph::Value value)
{
    return held_slot(value) ? read(value, 0, *m_plan->values[value.index].element_count()) : std::vector<float> {};
}

std::vector<float> InferenceExecutionContext::read(InferenceGraph::Value value, uint64_t first, uint64_t count)
{
    const auto held = held_slot(value);
    if (!held) {
        return {};
    }
    refuse_past(value, first, count);
    std::vector<float> out(count);
    const auto destination = std::as_writable_bytes(std::span(out));
    const auto& place = m_plan->places[value.index];
    if (const auto back = m_reading.find(place.root); back != m_reading.end() && place.home == InferencePlan::Home::Own && first == 0) {
        return back->second->read(destination) ? out : std::vector<float> {};
    }
    const auto work = work_of(value);
    const bool done = work ? ReadBack(held, bytes(first), bytes(count), work).read(destination) : held.reader(bytes(first))(destination);
    return done ? out : std::vector<float> {};
}

std::vector<float> InferenceExecutionContext::run(std::span<const float> values)
{
    if (m_graph.inputs().size() != 1 || m_graph.outputs().size() != 1) {
        fail<std::logic_error>(std::source_location::current(), "a graph with {} inputs and {} outputs is run with set, record and read",
            m_graph.inputs().size(), m_graph.outputs().size());
    }
    if (m_graph.streamed()) {
        if (advance(values) == 0) {
            return {};
        }
        record();
        return read(m_graph.outputs().front());
    }
    Shape shape = m_graph.input_specs().front().shape;
    const auto open = std::ranges::find(shape, 0U);
    if (open != shape.end()) {
        *open = 1;
        if (std::ranges::find(shape, 0U) != shape.end()) {
            fail<std::invalid_argument>(std::source_location::current(), "the input leaves more than one extent free, so its shape is given with set");
        }
        *open = values.size() / TensorKernels::detail::element_count(shape);
    }
    set(m_graph.inputs().front(), std::move(shape), values);
    record();
    return read(m_graph.outputs().front());
}

InferenceExecutionContext::output_type InferenceExecutionContext::execute(const input_type& input, const ExecutionContext& /*ctx*/)
{
    if (m_graph.inputs().size() != 1 || m_graph.outputs().size() != 1) {
        fail<std::logic_error>(std::source_location::current(),
            "a graph with {} inputs and {} outputs is run with set and record, not as an operation",
            m_graph.inputs().size(), m_graph.outputs().size());
    }
    if (!input.data) {
        fail<std::invalid_argument>(std::source_location::current(), "there is no tensor to run on");
    }
    if (m_graph.streamed()) {
        const size_t count = advance(input.data);
        if (count == 0) {
            return output_type(std::make_shared<Kakshya::TensorContainer>(floats_of({ 0 })));
        }
    } else {
        set(m_graph.inputs().front(), input.data->spec().shape, input.data);
    }
    record();
    return output_type(tensor(m_graph.outputs().front()));
}

} // namespace MayaFlux::Yantra
