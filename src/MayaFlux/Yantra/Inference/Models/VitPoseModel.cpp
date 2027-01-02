#include "VitPoseModel.hpp"

#include "ModelRun.hpp"
#include "TransformerBlock.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/InferenceExecutionContext.hpp"
#include "MayaFlux/Yantra/Executors/TensorKernels/Stages.hpp"

namespace MayaFlux::Yantra {

namespace {

    using TensorKernels::Activation;
    using TensorKernels::PackedWeights;
    using TensorKernels::TensorRequirement;

    constexpr uint32_t k_width = 384;
    constexpr uint32_t k_blocks = 12;
    constexpr uint32_t k_heads = 12;
    constexpr uint32_t k_expanded = 4 * k_width;
    constexpr uint32_t k_shared = 288;
    constexpr uint32_t k_expert = k_width - k_shared;
    constexpr uint32_t k_patch = 16;
    constexpr uint32_t k_patch_pad = 2;
    constexpr uint32_t k_grid_w = VitPoseModel::input_width / k_patch;
    constexpr uint32_t k_grid_h = VitPoseModel::input_height / k_patch;
    constexpr uint32_t k_tokens = k_grid_w * k_grid_h;
    constexpr uint32_t k_up = 256;
    constexpr uint32_t k_body_expert = 0;
    constexpr uint32_t k_wholebody_expert = 5;
    constexpr uint32_t k_cells = VitPoseModel::heatmap_width * VitPoseModel::heatmap_height;
    constexpr size_t k_crop_floats = 3ULL * VitPoseModel::input_width * VitPoseModel::input_height;
    constexpr float k_norm_epsilon = 1.0e-12F;

    enum Front : size_t {
        PatchWeight,
        PatchBias,
        FinalNormWeight,
        FinalNormBias,
        PositionTable
    };

    enum Block : size_t {
        QueryWeight,
        QueryBias,
        KeyWeight,
        KeyBias,
        ValueWeight,
        ValueBias,
        OutputWeight,
        OutputBias,
        NormAttentionWeight,
        NormAttentionBias,
        NormFeedWeight,
        NormFeedBias,
        ExpandWeight,
        ExpandBias,
        ReduceWeight,
        ExpertWeight,
        ReduceBias,
        ExpertBias
    };

    std::vector<TensorRequirement> front_specs()
    {
        return {
            { "backbone.embeddings.patch_embeddings.projection.weight", { k_width, 3, k_patch, k_patch } },
            { "backbone.embeddings.patch_embeddings.projection.bias", { k_width } },
            { "backbone.layernorm.weight", { k_width } },
            { "backbone.layernorm.bias", { k_width } },
            { "backbone.embeddings.position_embeddings", { 1, 1 + k_tokens, k_width } },
        };
    }

    [[nodiscard]] uint32_t joints_of(const Kakshya::TensorSet* wholebody)
    {
        return static_cast<uint32_t>(wholebody ? Kinesis::Vision::wholebody_joint_count : Kinesis::Vision::joint_count);
    }

    std::vector<TensorRequirement> block_specs(uint32_t block, uint32_t expert)
    {
        const std::string prefix = std::format("backbone.encoder.layer.{}.", block);
        const auto named = [&](std::string_view name, std::vector<uint64_t> shape) {
            return TensorRequirement { prefix + std::string(name), std::move(shape) };
        };
        return {
            named("attention.attention.query.weight", { k_width, k_width }),
            named("attention.attention.query.bias", { k_width }),
            named("attention.attention.key.weight", { k_width, k_width }),
            named("attention.attention.key.bias", { k_width }),
            named("attention.attention.value.weight", { k_width, k_width }),
            named("attention.attention.value.bias", { k_width }),
            named("attention.output.dense.weight", { k_width, k_width }),
            named("attention.output.dense.bias", { k_width }),
            named("layernorm_before.weight", { k_width }),
            named("layernorm_before.bias", { k_width }),
            named("layernorm_after.weight", { k_width }),
            named("layernorm_after.bias", { k_width }),
            named("mlp.fc1.weight", { k_expanded, k_width }),
            named("mlp.fc1.bias", { k_expanded }),
            named("mlp.fc2.weight", { k_shared, k_expanded }),
            named(std::format("mlp.experts.{}.weight", expert), { k_expert, k_expanded }),
            named("mlp.fc2.bias", { k_shared }),
            named(std::format("mlp.experts.{}.bias", expert), { k_expert }),
        };
    }

    constexpr size_t k_transposed = 5;

    /** The decoder's tensors, in the order of Head, under the names of the checkpoint they come from. */
    std::vector<TensorRequirement> head_specs(bool wholebody)
    {
        const std::array<std::string_view, 2> transposed = wholebody
            ? std::array<std::string_view, 2> { "keypoint_head.deconv_layers.0", "keypoint_head.deconv_layers.3" }
            : std::array<std::string_view, 2> { "head.deconv1", "head.deconv2" };
        const std::array<std::string_view, 2> normed = wholebody
            ? std::array<std::string_view, 2> { "keypoint_head.deconv_layers.1", "keypoint_head.deconv_layers.4" }
            : std::array<std::string_view, 2> { "head.batchnorm1", "head.batchnorm2" };
        const std::string_view last = wholebody ? "keypoint_head.final_layer" : "head.conv";
        const uint64_t joints = wholebody ? Kinesis::Vision::wholebody_joint_count : Kinesis::Vision::joint_count;

        std::vector<TensorRequirement> specs;
        uint64_t channels = k_width;
        for (size_t layer = 0; layer < 2; ++layer) {
            specs.push_back({ std::format("{}.weight", transposed[layer]), { channels, k_up, 4, 4 } });
            for (const std::string_view name : { "weight", "bias", "running_mean", "running_var" }) {
                specs.push_back({ std::format("{}.{}", normed[layer], name), { k_up } });
            }
            channels = k_up;
        }
        specs.push_back({ std::format("{}.weight", last), { joints, k_up, 1, 1 } });
        specs.push_back({ std::format("{}.bias", last), { joints } });
        return specs;
    }

    PackedWeights pack(const Kakshya::TensorSet& weights, const std::vector<TensorRequirement>& specs)
    {
        auto packed = TensorKernels::pack_weights(weights, specs);
        if (!packed) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "VitPoseModel: {}", packed.error());
        }
        return std::move(*packed);
    }

    Kakshya::TensorData held(std::vector<float> values, std::vector<uint64_t> shape)
    {
        return *Kakshya::TensorData::from_values<float>(values, std::move(shape));
    }

    /** A transposed convolution as the convolution and bias that a pixel shuffle follows. */
    struct Upsampling {
        std::vector<float> kernel;
        std::vector<float> bias;
    };

    /**
     * A transposed convolution of kernel 4, stride 2 and padding 1 is a 3 by 3 convolution of four times the
     * channels followed by a pixel shuffle, and its batch normalisation folds into the weights and a bias.
     */
    Upsampling fold_upsampling(const PackedWeights& packed, size_t first, uint32_t channels)
    {
        constexpr std::array<std::array<int, 3>, 2> taps { { { 3, 1, -1 }, { -1, 2, 0 } } };
        const float* weight = packed.values.data() + packed.offsets[first];
        const float* gamma = packed.values.data() + packed.offsets[first + 1];
        const float* beta = packed.values.data() + packed.offsets[first + 2];
        const float* mean = packed.values.data() + packed.offsets[first + 3];
        const float* variance = packed.values.data() + packed.offsets[first + 4];

        const auto fold = TensorKernels::batch_norm_fold({ gamma, k_up }, { beta, k_up }, { mean, k_up }, { variance, k_up });
        Upsampling folded { .kernel = std::vector<float>(static_cast<size_t>(4 * k_up) * channels * 9, 0.0F), .bias = std::vector<float>(4ULL * k_up) };
        for (uint32_t out = 0; out < k_up; ++out) {
            const double scale = fold.scale[out];
            const auto shift = static_cast<float>(fold.shift[out]);
            for (uint32_t phase = 0; phase < 4; ++phase) {
                const size_t channel = static_cast<size_t>(out) * 4 + phase;
                folded.bias[channel] = shift;
                for (uint32_t in = 0; in < channels; ++in) {
                    const float* source = weight + (static_cast<size_t>(in) * k_up + out) * 16;
                    for (uint32_t ty = 0; ty < 3; ++ty) {
                        for (uint32_t tx = 0; tx < 3; ++tx) {
                            const int ky = taps[phase / 2][ty];
                            const int kx = taps[phase % 2][tx];
                            if (ky >= 0 && kx >= 0) {
                                folded.kernel[(channel * channels + in) * 9 + ty * 3 + tx] = static_cast<float>(source[ky * 4 + kx] * scale);
                            }
                        }
                    }
                }
            }
        }
        return folded;
    }

    /** The network over the crops of any number of people. */
    class VitPoseGraph {
    public:
        using Value = InferenceGraph::Value;
        using Weight = InferenceGraph::Weight;

        InferenceGraph graph;
        Value crops;
        Value heatmaps;
        Value refined;

        VitPoseGraph(const Kakshya::TensorSet& weights, const Kakshya::TensorSet* wholebody)
        {
            const auto front = front_specs();
            crops = graph.input(Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), { 0, 3, VitPoseModel::input_height, VitPoseModel::input_width }));
            const Value patches = graph.add(
                TensorKernels::Conv2d { .c_in = 3, .c_out = k_width, .kernel_h = k_patch, .kernel_w = k_patch, .stride = k_patch, .pad = k_patch_pad },
                { crops }, { graph.weight(front[PatchWeight]), graph.weight(front[PatchBias]) });
            const Value places = graph.add(TensorKernels::Constant {}, {}, { graph.weight(positions(weights)) });
            Value hidden = graph.add(TensorKernels::Combine { .op = TensorKernels::Arithmetic::Add }, { reshape(patches, { 0, k_width, k_tokens }), places });
            for (uint32_t block = 0; block < k_blocks; ++block) {
                hidden = add_transformer_block(graph, hidden, block_weights(weights, block_specs(block, wholebody ? k_wholebody_expert : k_body_expert)),
                    1, k_width, k_heads, k_expanded, k_norm_epsilon);
            }
            hidden = normalize_tokens(graph, hidden, { graph.weight(front[FinalNormWeight]), graph.weight(front[FinalNormBias]) }, 1, k_norm_epsilon);

            const uint32_t joints = joints_of(wholebody);
            const auto head = pack(wholebody ? *wholebody : weights, head_specs(wholebody != nullptr));
            Value features = upsample(reshape(hidden, { 0, k_width, k_grid_h, k_grid_w }), head, 0, k_width);
            features = upsample(features, head, k_transposed, k_up);
            const auto last = [&](size_t index, size_t count) {
                const auto from = head.values.begin() + static_cast<std::ptrdiff_t>(head.offsets[2 * k_transposed + index]);
                return std::vector<float>(from, from + static_cast<std::ptrdiff_t>(count));
            };
            const auto joint_weight = graph.weight(held(last(0, static_cast<size_t>(joints) * k_up), { joints, k_up }));
            heatmaps = graph.add(TensorKernels::Linear { .in = k_up, .out = joints }, { reshape(features, { 0, k_up, k_cells }) },
                { joint_weight, graph.weight(held(last(1, joints), { joints })) });
            refined = refine(heatmaps);
            graph.keep(heatmaps);
            graph.output(refined);
        }

    private:
        Value reshape(Value from, std::vector<uint64_t> shape)
        {
            return graph.add(TensorKernels::Reshape { std::move(shape) }, { from });
        }

        /** The learned position of every patch, the class token's added to each, one row for each channel. */
        static Kakshya::TensorData positions(const Kakshya::TensorSet& weights)
        {
            const auto table = pack(weights, { front_specs()[PositionTable] }).values;
            std::vector<float> values(static_cast<size_t>(k_width) * k_tokens);
            for (uint32_t c = 0; c < k_width; ++c) {
                for (uint32_t token = 0; token < k_tokens; ++token) {
                    values[static_cast<size_t>(c) * k_tokens + token] = table[static_cast<size_t>(1 + token) * k_width + c] + table[c];
                }
            }
            return held(std::move(values), { k_width, k_tokens });
        }

        /** The second dense layer is shared for its first rows and an expert's for the rest, so the two are joined. */
        TransformerBlock block_weights(const Kakshya::TensorSet& weights, const std::vector<TensorRequirement>& specs)
        {
            const auto layer = [&](size_t weight) -> TransformerBlock::Layer {
                const Weight first = graph.weight(specs[weight]);
                return { first, graph.weight(specs[weight + 1]) };
            };
            const auto joined = [&](size_t shared, size_t expert, std::vector<uint64_t> shape) {
                return graph.weight(held(pack(weights, { specs[shared], specs[expert] }).values, std::move(shape)));
            };
            TransformerBlock block { .norm_attention = layer(NormAttentionWeight), .query = layer(QueryWeight), .key = layer(KeyWeight),
                .value = layer(ValueWeight), .output = layer(OutputWeight), .norm_feed = layer(NormFeedWeight), .expand = layer(ExpandWeight), .reduce = {} };
            block.reduce = { joined(ReduceWeight, ExpertWeight, { k_width, k_expanded }), joined(ReduceBias, ExpertBias, { k_width }) };
            return block;
        }

        Value upsample(Value from, const PackedWeights& head, size_t first, uint32_t channels)
        {
            auto folded = fold_upsampling(head, first, channels);
            const Weight kernel = graph.weight(held(std::move(folded.kernel), { 4 * k_up, channels, 3, 3 }));
            const Value wide = graph.add(
                TensorKernels::Conv2d { .c_in = channels, .c_out = 4 * k_up, .kernel_h = 3, .kernel_w = 3, .pad = 1, .activation = Activation::Relu },
                { from }, { kernel, graph.weight(held(std::move(folded.bias), { 4 * k_up })) });
            return graph.add(TensorKernels::PixelShuffle { .factor = 2 }, { wide });
        }

        /** The peak of every map, [maps, 3]: its place below a cell and its height. */
        Value refine(Value maps)
        {
            using Specs = std::span<const Kakshya::TensorSpec>;
            using Shaped = std::expected<Kakshya::TensorSpec, std::string>;
            const auto rows = [](Specs inputs) { return static_cast<uint32_t>(*inputs.front().element_count() / k_cells); };
            const auto each = [rows](uint64_t values) {
                return [rows, values](Specs inputs) -> Shaped {
                    return Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), { rows(inputs), values });
                };
            };
            const Value peaks = graph.add(InferenceGraph::Custom {
                                              .shape = each(2),
                                              .stages = [rows](const InferenceGraph::CustomCall& call) {
                                                  return std::vector { TensorKernels::top_points_stage(rows(call.inputs), VitPoseModel::heatmap_height,
                                                      VitPoseModel::heatmap_width, 1, call.input_addresses[0], call.result_address) };
                                              },
                                          },
                { maps });
            return graph.add(InferenceGraph::Custom {
                                 .shape = each(3),
                                 .stages = [rows](const InferenceGraph::CustomCall& call) {
                                     return std::vector { TensorKernels::refine_peaks_stage(rows(call.inputs), VitPoseModel::heatmap_height,
                                         VitPoseModel::heatmap_width, call.input_addresses[0], call.input_addresses[1], call.result_address) };
                                 },
                             },
                { maps, peaks });
        }
    };

}

struct VitPoseModel::Impl {
    ModelRun run;
    std::shared_ptr<GpuDispatchRecorder> recording;
    VitPoseGraph network;
    InferenceExecutionContext context;
    uint32_t joints;
    uint32_t people { 0 };

    Impl(const Kakshya::TensorSet& weights, const Kakshya::TensorSet* wholebody)
        : run("VitPoseModel")
        , recording(std::make_shared<GpuDispatchRecorder>(true))
        , network(weights, wholebody)
        , context(std::move(network.graph), weights, recording)
        , joints(joints_of(wholebody))
    {
    }

    [[nodiscard]] size_t map_floats() const { return static_cast<size_t>(joints) * k_cells; }

    void refuse_absent(uint32_t person) const
    {
        if (person >= people) {
            error<std::out_of_range>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "VitPoseModel: the latest run had {} people, so there is no person {}", people, person);
        }
    }

    /** @param crops A span of values or a device address. */
    template <typename Crops>
    void submit(Crops crops, uint32_t count)
    {
        if (count > 0) {
            context.set(network.crops, { count, 3, input_height, input_width }, crops);
            context.record();
        }
        people = count;
        run.submit(context, count);
    }
};

std::string VitPoseModel::diagnose(const Kakshya::TensorSet& weights, const Kakshya::TensorSet* wholebody)
{
    if (std::string why = TensorKernels::check_tensors(weights, front_specs()); !why.empty()) {
        return why;
    }
    for (uint32_t block = 0; block < k_blocks; ++block) {
        const uint32_t expert = wholebody ? k_wholebody_expert : k_body_expert;
        if (std::string why = TensorKernels::check_tensors(weights, block_specs(block, expert)); !why.empty()) {
            return why;
        }
    }
    return TensorKernels::check_tensors(wholebody ? *wholebody : weights, head_specs(wholebody != nullptr));
}

VitPoseModel::VitPoseModel(const Kakshya::TensorSet& weights, const Kakshya::TensorSet* wholebody)
{
    if (const std::string reason = diagnose(weights, wholebody); !reason.empty()) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "VitPoseModel: {}", reason);
    }
    m_impl = std::make_unique<Impl>(weights, wholebody);
}

uint32_t VitPoseModel::joint_count() const noexcept
{
    return m_impl->joints;
}

VitPoseModel::~VitPoseModel()
{
    m_impl->run.discard();
}

std::shared_ptr<GpuDispatchRecorder> VitPoseModel::recording() const noexcept
{
    return m_impl->recording;
}

bool VitPoseModel::submit(std::span<const float> pixels, uint32_t people)
{
    if (m_impl->run.busy()) {
        return false;
    }
    if (pixels.size() != k_crop_floats * people) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "VitPoseModel: {} values were given for {} crops that need {}",
            pixels.size(), people, k_crop_floats * people);
    }
    m_impl->submit(pixels, people);
    return true;
}

bool VitPoseModel::submit_resident(uint64_t pixels, uint32_t people)
{
    if (m_impl->run.busy()) {
        return false;
    }
    m_impl->submit(pixels, people);
    return true;
}

bool VitPoseModel::ready() const
{
    return m_impl->run.ready();
}

std::optional<std::vector<VitPoseModel::Joints>> VitPoseModel::collect()
{
    const auto count = m_impl->run.take();
    if (!count) {
        return std::nullopt;
    }
    std::vector<Joints> out(*count);
    if (*count == 0) {
        return out;
    }
    const size_t stride = 3ULL * m_impl->joints;
    const auto raw = m_impl->context.read(m_impl->network.refined);
    for (size_t person = 0; person < *count; ++person) {
        const float* values = raw.data() + person * stride;
        out[person].resize(m_impl->joints);
        for (size_t joint = 0; joint < m_impl->joints; ++joint) {
            out[person][joint] = { values[3 * joint], values[3 * joint + 1], values[3 * joint + 2] };
        }
    }
    return out;
}

std::shared_ptr<Kakshya::TensorContainer> VitPoseModel::heatmap_tensor(std::optional<uint32_t> person)
{
    if (m_impl->people == 0) {
        return nullptr;
    }
    const uint32_t first = person.value_or(0);
    m_impl->refuse_absent(first);
    return m_impl->context.tensor(m_impl->network.heatmaps, first * m_impl->map_floats(),
        Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), { person ? 1 : m_impl->people, m_impl->joints, heatmap_height, heatmap_width }, "heatmaps"));
}

SharedSlot VitPoseModel::heatmap_buffer()
{
    return m_impl->context.slot(m_impl->network.heatmaps);
}

std::vector<float> VitPoseModel::heatmaps(uint32_t person)
{
    m_impl->refuse_absent(person);
    return m_impl->context.read(m_impl->network.heatmaps, person * m_impl->map_floats(), m_impl->map_floats());
}

} // namespace MayaFlux::Yantra
