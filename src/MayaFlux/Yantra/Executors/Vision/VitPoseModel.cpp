#include "VitPoseModel.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/InferenceRuntime.hpp"
#include "MayaFlux/Yantra/Executors/TensorKernels/Blocks.hpp"
#include "MayaFlux/Yantra/Executors/TensorKernels/Weights.hpp"

namespace MayaFlux::Yantra {

namespace {

    using TensorKernels::Activation;
    using TensorKernels::NormAffine;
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
    constexpr double k_batch_norm_epsilon = 1.0e-5;

    enum Front : size_t {
        PatchWeight,
        PatchBias,
        FinalNormWeight,
        FinalNormBias,
        PositionTable
    };

    /** The shared and expert halves of the second dense layer lie one after the other, which concatenates them. */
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

    enum Head : size_t {
        UpWeight0,
        UpBias0,
        UpWeight1,
        UpBias1,
        JointWeight,
        JointBias
    };

    enum Buffer : uint32_t {
        Input,
        Patches,
        Position,
        Hidden,
        Normed,
        Stats,
        Query,
        Key,
        Value,
        Scores,
        Expanded,
        Features,
        Folded,
        Upsampled,
        Refinable,
        Heatmaps,
        Points,
        Refined,
        WeightsFront,
        WeightsHead,
        WeightsBlock0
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

    [[nodiscard]] constexpr size_t whole_vec4(size_t floats)
    {
        return (floats + 3) / 4 * 4;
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

    /**
     * The decoder as convolutions. A transposed convolution of kernel 4, stride 2 and padding 1 is a 3 by 3
     * convolution of four times the channels followed by a pixel shuffle, and its batch normalisation folds
     * into the weights and a bias.
     */
    PackedWeights fold_head(const PackedWeights& packed, uint32_t joints)
    {
        constexpr std::array<std::array<int, 3>, 2> taps { { { 3, 1, -1 }, { -1, 2, 0 } } };

        PackedWeights folded;
        uint32_t channels = k_width;
        for (size_t layer = 0; layer < 2; ++layer) {
            const size_t first = layer * k_transposed;
            const float* weight = packed.values.data() + packed.offsets[first];
            const float* gamma = packed.values.data() + packed.offsets[first + 1];
            const float* beta = packed.values.data() + packed.offsets[first + 2];
            const float* mean = packed.values.data() + packed.offsets[first + 3];
            const float* variance = packed.values.data() + packed.offsets[first + 4];

            std::vector<float> kernel(static_cast<size_t>(4 * k_up) * channels * 9, 0.0F);
            std::vector<float> bias(4ULL * k_up);
            for (uint32_t out = 0; out < k_up; ++out) {
                const double scale = static_cast<double>(gamma[out]) / std::sqrt(static_cast<double>(variance[out]) + k_batch_norm_epsilon);
                const auto shift = static_cast<float>(static_cast<double>(beta[out]) - static_cast<double>(mean[out]) * scale);
                for (uint32_t phase = 0; phase < 4; ++phase) {
                    const size_t channel = static_cast<size_t>(out) * 4 + phase;
                    bias[channel] = shift;
                    for (uint32_t in = 0; in < channels; ++in) {
                        const float* source = weight + (static_cast<size_t>(in) * k_up + out) * 16;
                        for (uint32_t ty = 0; ty < 3; ++ty) {
                            for (uint32_t tx = 0; tx < 3; ++tx) {
                                const int ky = taps[phase / 2][ty];
                                const int kx = taps[phase % 2][tx];
                                if (ky >= 0 && kx >= 0) {
                                    kernel[(channel * channels + in) * 9 + ty * 3 + tx] = static_cast<float>(source[ky * 4 + kx] * scale);
                                }
                            }
                        }
                    }
                }
            }
            folded.offsets.push_back(folded.values.size());
            folded.values.insert(folded.values.end(), kernel.begin(), kernel.end());
            folded.offsets.push_back(folded.values.size());
            folded.values.insert(folded.values.end(), bias.begin(), bias.end());
            channels = k_up;
        }
        for (const size_t index : { 2 * k_transposed, 2 * k_transposed + 1 }) {
            const size_t count = index == 2 * k_transposed ? static_cast<size_t>(joints) * k_up : joints;
            const float* from = packed.values.data() + packed.offsets[index];
            folded.offsets.push_back(folded.values.size());
            folded.values.insert(folded.values.end(), from, from + count);
        }
        return folded;
    }

}

struct VitPoseModel::Impl {
    InferenceRuntime runtime;
    ShaderExecutionContext<>* context;
    PackedWeights front;
    PackedWeights head;
    std::array<PackedWeights, k_blocks> blocks;
    uint32_t joints;
    size_t map_floats;
    size_t point_stride;
    size_t refined_stride;
    uint32_t people { 0 };
    uint32_t resident { 0 };

    Impl(const Kakshya::TensorSet& weights, const Kakshya::TensorSet* wholebody)
        : runtime("VitPoseModel",
              GpuComputeConfig { .shader_path = TensorKernels::conv1d_shader, .workgroup_size = { TensorKernels::element_workgroup, 1, 1 }, .push_constant_size = sizeof(TensorKernels::Conv1dPC) },
              nullptr)
        , context(&runtime.context())
        , joints(joints_of(wholebody))
        , map_floats(static_cast<size_t>(joints) * k_cells)
        , point_stride(whole_vec4(2ULL * joints))
        , refined_stride(whole_vec4(3ULL * joints))
    {
        front = pack(weights, front_specs());
        const float* table = front.values.data() + front.offsets[PositionTable];
        std::vector<float> positions(static_cast<size_t>(k_width) * k_tokens);
        for (uint32_t c = 0; c < k_width; ++c) {
            for (uint32_t token = 0; token < k_tokens; ++token) {
                positions[static_cast<size_t>(c) * k_tokens + token] = table[static_cast<size_t>(1 + token) * k_width + c] + table[c];
            }
        }
        front.values.resize(front.offsets[PositionTable]);
        TensorKernels::upload_packed_weights(*context, 0, WeightsFront, front);
        front.values = std::vector<float> {};

        head = fold_head(pack(wholebody ? *wholebody : weights, head_specs(wholebody != nullptr)), joints);
        TensorKernels::upload_packed_weights(*context, 0, WeightsHead, head);
        head.values = std::vector<float> {};

        for (uint32_t block = 0; block < k_blocks; ++block) {
            blocks[block] = pack(weights, block_specs(block, wholebody ? k_wholebody_expert : k_body_expert));
            TensorKernels::upload_packed_weights(*context, 0, WeightsBlock0 + block, blocks[block]);
            blocks[block].values = std::vector<float> {};
        }

        constexpr auto type = GpuBufferBinding::ElementType::FLOAT32;
        using Portal::Graphics::BufferUsageHint;
        const auto ensure = [&](uint32_t buffer, size_t floats) {
            context->ensure_shared_buffer(0, buffer, floats, type, BufferUsageHint::COMPUTE);
        };
        for (const uint32_t buffer : { Patches, Position, Hidden, Normed, Query, Key, Value, Features }) {
            ensure(buffer, static_cast<size_t>(k_width) * k_tokens);
        }
        ensure(Stats, 2ULL * k_tokens);
        ensure(Scores, static_cast<size_t>(k_heads) * k_tokens * k_tokens);
        ensure(Expanded, static_cast<size_t>(k_expanded) * k_tokens);
        ensure(Folded, 4ULL * k_up * (4ULL * k_tokens));
        ensure(Upsampled, static_cast<size_t>(k_up) * (4ULL * k_tokens));
        ensure(Refinable, static_cast<size_t>(k_up) * k_cells);
        context->upload_shared_raw(0, Position, reinterpret_cast<const uint8_t*>(positions.data()), positions.size() * sizeof(float));
    }

    [[nodiscard]] uint64_t address(uint32_t buffer) const
    {
        return runtime.address(buffer);
    }

    void ensure_people(uint32_t count)
    {
        constexpr auto type = GpuBufferBinding::ElementType::FLOAT32;
        using Portal::Graphics::BufferUsageHint;
        context->ensure_shared_buffer(0, Heatmaps, map_floats * count, type, BufferUsageHint::COMPUTE);
        context->ensure_shared_buffer(0, Points, point_stride * count, type, BufferUsageHint::COMPUTE);
        context->ensure_shared_buffer(0, Refined, refined_stride * count, type);
    }

    void append_person(std::vector<DependencyStage>& stages, uint64_t pixels, uint32_t person) const
    {
        const auto front_at = [&](size_t slot) { return front.address(address(WeightsFront), slot); };
        const auto head_at = [&](size_t slot) { return head.address(address(WeightsHead), slot); };
        const TensorKernels::TransformerBuffers buffers { .hidden = address(Hidden), .normed = address(Normed),
            .stats = address(Stats), .query = address(Query), .key = address(Key), .value = address(Value),
            .scores = address(Scores), .expanded = address(Expanded) };

        stages.push_back(TensorKernels::conv2d_stage(
            { .c_in = 3, .c_out = k_width, .kernel_h = k_patch, .kernel_w = k_patch, .stride = k_patch, .pad = k_patch_pad },
            pixels + person * k_crop_floats * sizeof(float), front_at(PatchWeight), front_at(PatchBias), address(Patches),
            1, VitPoseModel::input_height, VitPoseModel::input_width));
        stages.push_back(TensorKernels::add_stage(address(Patches), address(Position), buffers.hidden, k_width * k_tokens));

        for (uint32_t block = 0; block < k_blocks; ++block) {
            const auto at = [&](size_t slot) { return blocks[block].address(address(WeightsBlock0 + block), slot); };
            const TensorKernels::TransformerWeights weights {
                .norm_attention = at(NormAttentionWeight),
                .norm_attention_bias = at(NormAttentionBias),
                .query = at(QueryWeight),
                .query_bias = at(QueryBias),
                .key = at(KeyWeight),
                .key_bias = at(KeyBias),
                .value = at(ValueWeight),
                .value_bias = at(ValueBias),
                .output = at(OutputWeight),
                .output_bias = at(OutputBias),
                .norm_feed = at(NormFeedWeight),
                .norm_feed_bias = at(NormFeedBias),
                .expand = at(ExpandWeight),
                .expand_bias = at(ExpandBias),
                .reduce = at(ReduceWeight),
                .reduce_bias = at(ReduceBias),
            };
            TensorKernels::append_transformer_block(stages, weights, buffers, k_width, k_heads, k_expanded, k_tokens, k_norm_epsilon);
        }

        const uint64_t features = address(Features);
        stages.push_back(TensorKernels::normalize_stats_stage(buffers.hidden, buffers.stats, 1, k_width, k_tokens, k_norm_epsilon));
        stages.push_back(TensorKernels::normalize_apply_stage(buffers.hidden, buffers.stats, front_at(FinalNormWeight),
            front_at(FinalNormBias), features, 1, k_width, k_tokens, NormAffine::Along));

        const auto up = [&](uint32_t channels, uint32_t h, uint32_t w, uint64_t src, size_t weight, size_t bias, uint64_t dst) {
            stages.push_back(TensorKernels::conv2d_stage(
                { .c_in = channels, .c_out = 4 * k_up, .kernel_h = 3, .kernel_w = 3, .pad = 1, .activation = Activation::Relu },
                src, head_at(weight), head_at(bias), address(Folded), 1, h, w));
            stages.push_back(TensorKernels::pixel_shuffle_stage(k_up, h, w, 2, address(Folded), dst));
        };
        up(k_width, k_grid_h, k_grid_w, features, UpWeight0, UpBias0, address(Upsampled));
        up(k_up, 2 * k_grid_h, 2 * k_grid_w, address(Upsampled), UpWeight1, UpBias1, address(Refinable));

        const uint64_t maps = address(Heatmaps) + person * map_floats * sizeof(float);
        const uint64_t points = address(Points) + person * point_stride * sizeof(float);
        const uint64_t refined = address(Refined) + person * refined_stride * sizeof(float);
        stages.push_back(TensorKernels::linear_stage(k_up, joints, address(Refinable), head_at(JointWeight), head_at(JointBias), maps, k_cells));
        stages.push_back(TensorKernels::top_points_stage(joints, VitPoseModel::heatmap_height, VitPoseModel::heatmap_width, 1, maps, points));
        stages.push_back(TensorKernels::refine_peaks_stage(joints, VitPoseModel::heatmap_height, VitPoseModel::heatmap_width, maps, points, refined));
    }

    void record(uint64_t pixels, uint32_t count)
    {
        if (count == 0) {
            people = 0;
            return;
        }
        ensure_people(count);
        std::vector<DependencyStage> stages;
        for (uint32_t person = 0; person < count; ++person) {
            append_person(stages, pixels, person);
        }
        context->record_stages(stages);
        people = count;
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
    m_impl->runtime.discard();
}

std::shared_ptr<GpuDispatchRecorder> VitPoseModel::recording() const noexcept
{
    return m_impl->runtime.recording();
}

bool VitPoseModel::submit(std::span<const float> pixels, uint32_t people)
{
    if (m_impl->runtime.busy()) {
        return false;
    }
    if (pixels.size() != k_crop_floats * people) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "VitPoseModel: {} values were given for {} crops that need {}",
            pixels.size(), people, k_crop_floats * people);
    }
    if (people > 0) {
        m_impl->context->ensure_shared_buffer(0, Input, pixels.size(), GpuBufferBinding::ElementType::FLOAT32,
            Portal::Graphics::BufferUsageHint::COMPUTE);
        m_impl->context->upload_shared_raw(0, Input, reinterpret_cast<const uint8_t*>(pixels.data()), pixels.size() * sizeof(float));
        m_impl->record(m_impl->address(Input), people);
    } else {
        m_impl->record(0, 0);
    }
    m_impl->runtime.submit(people);
    return true;
}

bool VitPoseModel::submit_resident(uint64_t pixels, uint32_t people)
{
    if (m_impl->runtime.busy()) {
        return false;
    }
    m_impl->record(pixels, people);
    m_impl->runtime.submit(people);
    return true;
}

bool VitPoseModel::ready() const
{
    return m_impl->runtime.ready();
}

std::optional<std::vector<VitPoseModel::Joints>> VitPoseModel::collect()
{
    const auto count = m_impl->runtime.take();
    if (!count) {
        return std::nullopt;
    }
    std::vector<Joints> out(*count);
    if (*count == 0) {
        return out;
    }
    const size_t stride = m_impl->refined_stride;
    std::vector<float> raw(stride * *count);
    m_impl->context->download_shared(0, Refined, raw.data(), raw.size() * sizeof(float));
    for (size_t person = 0; person < *count; ++person) {
        const float* values = raw.data() + person * stride;
        out[person].resize(m_impl->joints);
        for (size_t joint = 0; joint < m_impl->joints; ++joint) {
            out[person][joint] = { values[3 * joint], values[3 * joint + 1], values[3 * joint + 2] };
        }
    }
    return out;
}

SharedSlot VitPoseModel::heatmap_buffer()
{
    return m_impl->context->shared_slot(0, Heatmaps);
}

std::vector<float> VitPoseModel::heatmaps(uint32_t person)
{
    if (person >= m_impl->people) {
        error<std::out_of_range>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "VitPoseModel: the latest run had {} people, so there is no person {}",
            m_impl->people, person);
    }
    std::vector<float> all(m_impl->map_floats * (person + 1));
    m_impl->context->download_shared(0, Heatmaps, all.data(), all.size() * sizeof(float));
    return { all.end() - static_cast<std::ptrdiff_t>(m_impl->map_floats), all.end() };
}

} // namespace MayaFlux::Yantra
