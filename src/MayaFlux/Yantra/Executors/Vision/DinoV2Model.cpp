#include "DinoV2Model.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/InferenceRuntime.hpp"
#include "MayaFlux/Yantra/Executors/TensorKernels/Blocks.hpp"
#include "MayaFlux/Yantra/Executors/TensorKernels/Weights.hpp"

namespace MayaFlux::Yantra {

namespace {

    using Kinesis::Vision::label_count;
    using Kinesis::Vision::LabelVocabulary;
    using TensorKernels::Activation;
    using TensorKernels::NormAffine;
    using TensorKernels::TensorRequirement;

    constexpr uint32_t k_patch = DinoV2Model::patch_size;
    constexpr uint32_t k_grid = DinoV2Model::reference_grid;
    constexpr uint32_t k_head_width = 64;
    constexpr uint32_t k_expansion = 4;
    constexpr float k_norm_epsilon = 1.0e-6F;
    constexpr float k_batch_norm_epsilon = 1.0e-5F;
    constexpr double k_cubic = -0.75;
    constexpr double k_interpolate_offset = 0.1;
    constexpr size_t k_vocabularies = 3;
    constexpr uint32_t k_stacked_blocks = 4;
    constexpr uint32_t k_depth_bins = 256;
    constexpr float k_depth_floor = 0.1F;
    constexpr std::string_view k_depth_anchor = "decode_head.conv_depth.weight";

    struct Layout {
        uint32_t width {};
        uint32_t blocks {};
        uint32_t heads {};
    };

    enum Front : size_t {
        PatchWeight,
        PatchBias,
        ClassToken,
        PositionTable,
        FinalNormWeight,
        FinalNormBias,
        FrontCount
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
        ScaleAttention,
        NormAttentionWeight,
        NormAttentionBias,
        NormFeedWeight,
        NormFeedBias,
        ExpandWeight,
        ExpandBias,
        ReduceWeight,
        ReduceBias,
        ScaleFeed,
        BlockCount
    };

    enum Buffer : uint32_t {
        Input,
        Patches,
        Hidden,
        Normed,
        Stats,
        Query,
        Key,
        Value,
        Scores,
        Expanded,
        Position,
        Tokens,
        Pooled,
        Stacked,
        ScoresImageNet,
        ScoresAde20k,
        ScoresVoc2012,
        DepthJoined,
        DepthLogits,
        DepthUpsampled,
        DepthCells,
        BaselineSum,
        Departures,
        WeightsDepth,
        WeightsFront,
        WeightsImageNet,
        WeightsAde20k,
        WeightsVoc2012,
        WeightsBlock0
    };

    constexpr size_t vocabulary_slot(LabelVocabulary vocabulary)
    {
        return static_cast<size_t>(vocabulary);
    }

    constexpr uint32_t score_binding(LabelVocabulary vocabulary)
    {
        return ScoresImageNet + static_cast<uint32_t>(vocabulary);
    }

    constexpr uint32_t head_weight_binding(LabelVocabulary vocabulary)
    {
        return WeightsImageNet + static_cast<uint32_t>(vocabulary);
    }

    std::string block_prefix(uint32_t block)
    {
        return std::format("encoder.layer.{}.", block);
    }

    std::optional<Layout> read_layout(const Kakshya::TensorSet& weights, std::string& reason)
    {
        const auto* cls = weights.find("embeddings.cls_token");
        if (cls == nullptr) {
            reason = "missing tensor 'embeddings.cls_token'";
            return std::nullopt;
        }
        const auto& shape = cls->spec().shape;
        if (shape.size() != 3 || shape[0] != 1 || shape[1] != 1 || shape[2] == 0 || shape[2] % k_head_width != 0) {
            reason = "tensor 'embeddings.cls_token' is not [1, 1, width] with a width of whole heads of 64";
            return std::nullopt;
        }
        Layout layout;
        layout.width = static_cast<uint32_t>(shape[2]);
        layout.heads = layout.width / k_head_width;
        while (weights.find(block_prefix(layout.blocks) + "norm1.weight") != nullptr) {
            ++layout.blocks;
        }
        if (layout.blocks == 0) {
            reason = "missing tensor 'encoder.layer.0.norm1.weight'";
            return std::nullopt;
        }
        return layout;
    }

    std::vector<TensorRequirement> front_specs(const Layout& layout)
    {
        const uint64_t width = layout.width;
        return {
            { "embeddings.patch_embeddings.projection.weight", { width, 3, k_patch, k_patch } },
            { "embeddings.patch_embeddings.projection.bias", { width } },
            { "embeddings.cls_token", { 1, 1, width } },
            { "embeddings.position_embeddings", { 1, 1 + static_cast<uint64_t>(k_grid) * k_grid, width } },
            { "layernorm.weight", { width } },
            { "layernorm.bias", { width } },
        };
    }

    std::vector<TensorRequirement> block_specs(const Layout& layout, uint32_t block)
    {
        const std::string prefix = block_prefix(block);
        const uint64_t width = layout.width;
        const uint64_t expanded = width * k_expansion;
        const auto dense = [&](std::vector<TensorRequirement>& specs, std::string_view name, uint64_t out, uint64_t in) {
            specs.push_back({ std::format("{}{}.weight", prefix, name), { out, in } });
            specs.push_back({ std::format("{}{}.bias", prefix, name), { out } });
        };
        const auto norm = [&](std::vector<TensorRequirement>& specs, std::string_view name) {
            specs.push_back({ std::format("{}{}.weight", prefix, name), { width } });
            specs.push_back({ std::format("{}{}.bias", prefix, name), { width } });
        };
        std::vector<TensorRequirement> specs;
        specs.reserve(BlockCount);
        dense(specs, "attention.attention.query", width, width);
        dense(specs, "attention.attention.key", width, width);
        dense(specs, "attention.attention.value", width, width);
        dense(specs, "attention.output.dense", width, width);
        specs.insert(specs.begin() + ScaleAttention, TensorRequirement { std::format("{}layer_scale1.lambda1", prefix), { width } });
        norm(specs, "norm1");
        norm(specs, "norm2");
        dense(specs, "mlp.fc1", expanded, width);
        dense(specs, "mlp.fc2", width, expanded);
        specs.push_back({ std::format("{}layer_scale2.lambda1", prefix), { width } });
        return specs;
    }

    std::vector<TensorRequirement> head_specs(LabelVocabulary vocabulary, uint32_t width, uint32_t scales, std::string_view prefix)
    {
        const uint64_t classes = label_count(vocabulary);
        if (vocabulary == LabelVocabulary::ImageNet1k) {
            return {
                { "weight", { classes, 2ULL * width } },
                { "bias", { classes } },
            };
        }
        const uint64_t channels = static_cast<uint64_t>(width) * scales;
        const std::string head = std::format("{}decode_head.", prefix);
        return {
            { head + "conv_seg.weight", { classes, channels, 1, 1 } },
            { head + "conv_seg.bias", { classes } },
            { head + "bn.weight", { channels } },
            { head + "bn.bias", { channels } },
            { head + "bn.running_mean", { channels } },
            { head + "bn.running_var", { channels } },
        };
    }

    /** Whatever precedes anchor in a set's tensor names, each a prefix a head may sit under, and then no prefix. */
    std::vector<std::string> prefixes_before(const Kakshya::TensorSet& weights, std::string_view anchor)
    {
        std::vector<std::string> prefixes;
        for (const auto& tensor : weights.tensors) {
            const std::string_view name = tensor.spec().name;
            if (name.size() > anchor.size() && name.ends_with(anchor)) {
                prefixes.emplace_back(name.substr(0, name.size() - anchor.size()));
            }
        }
        prefixes.emplace_back();
        return prefixes;
    }

    std::vector<TensorRequirement> depth_specs(uint32_t bins, uint32_t width, std::string_view prefix)
    {
        return {
            { std::format("{}decode_head.conv_depth.weight", prefix), { bins, 2ULL * width, 1, 1 } },
            { std::format("{}decode_head.conv_depth.bias", prefix), { bins } },
        };
    }

    struct DepthFit {
        std::string prefix;
        uint32_t bins {};
    };

    /** Whether a set is a depth head for a backbone of this width. Its bins are the rows of its weights. */
    std::optional<DepthFit> fit_depth_head(uint32_t width, const Kakshya::TensorSet& weights, std::string& reason)
    {
        bool first = true;
        for (const std::string& prefix : prefixes_before(weights, k_depth_anchor)) {
            const auto* found = weights.find(prefix + std::string(k_depth_anchor));
            const uint32_t bins = found != nullptr && !found->spec().shape.empty() && found->spec().shape[0] > 1
                ? static_cast<uint32_t>(found->spec().shape[0])
                : k_depth_bins;
            std::string why = TensorKernels::check_tensors(weights, depth_specs(bins, width, prefix));
            if (why.empty()) {
                return DepthFit { .prefix = prefix, .bins = bins };
            }
            if (first) {
                reason = std::move(why);
                first = false;
            }
        }
        return std::nullopt;
    }

    struct HeadFit {
        std::string prefix;
        uint32_t scales { 1 };
    };

    /**
     * Whether a set is a head of this vocabulary for a backbone of this width, and how it reads the backbone: one
     * scale reads the last block, four read the last four blocks stacked. A segmentation head may sit under any prefix: it
     * is whatever precedes decode_head.conv_seg.weight in the set's own names, tried before no prefix so that a refusal describes the head found.
     */
    std::optional<HeadFit> fit_head(LabelVocabulary vocabulary, uint32_t width, const Kakshya::TensorSet& weights, std::string& reason)
    {
        constexpr std::array<uint32_t, 2> scale_counts { 1, k_stacked_blocks };
        constexpr std::string_view anchor = "decode_head.conv_seg.weight";
        const bool segmentation = vocabulary != LabelVocabulary::ImageNet1k;
        const std::vector<std::string> prefixes = segmentation ? prefixes_before(weights, anchor) : std::vector<std::string> { {} };
        bool first = true;
        for (const uint32_t scales : scale_counts) {
            if (!segmentation && scales != 1) {
                continue;
            }
            for (size_t i = 0; i < prefixes.size(); ++i) {
                std::string why = TensorKernels::check_tensors(weights, head_specs(vocabulary, width, scales, prefixes[i]));
                if (why.empty()) {
                    return HeadFit { .prefix = prefixes[i], .scales = scales };
                }
                if (first) {
                    reason = std::move(why);
                    first = false;
                }
            }
        }
        return std::nullopt;
    }

    TensorKernels::PackedWeights pack(const Kakshya::TensorSet& weights, const std::vector<TensorRequirement>& specs)
    {
        auto packed = TensorKernels::pack_weights(weights, specs);
        if (!packed) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "DinoV2Model: {}", packed.error());
        }
        return std::move(*packed);
    }

    /**
     * Scale each output row of a layer and its bias by the layer scale that follows the layer, so that the
     * scale needs no kernel of its own.
     */
    void fold_layer_scale(TensorKernels::PackedWeights& packed, size_t weight, size_t bias, size_t scale, size_t rows, size_t columns)
    {
        for (size_t row = 0; row < rows; ++row) {
            const float factor = packed.values[packed.offsets[scale] + row];
            for (size_t column = 0; column < columns; ++column) {
                packed.values[packed.offsets[weight] + row * columns + column] *= factor;
            }
            packed.values[packed.offsets[bias] + row] *= factor;
        }
    }

    /**
     * The convolution a batch normalisation followed by a 1 by 1 convolution is: each input channel's scale
     * folds into the weights, and its shift into the bias.
     */
    TensorKernels::PackedWeights fold_segmentation_head(const TensorKernels::PackedWeights& packed, uint32_t classes, uint32_t width)
    {
        const float* weight = packed.values.data() + packed.offsets[0];
        const float* bias = packed.values.data() + packed.offsets[1];
        const float* gamma = packed.values.data() + packed.offsets[2];
        const float* beta = packed.values.data() + packed.offsets[3];
        const float* mean = packed.values.data() + packed.offsets[4];
        const float* variance = packed.values.data() + packed.offsets[5];

        std::vector<double> scale(width);
        std::vector<double> shift(width);
        for (uint32_t c = 0; c < width; ++c) {
            scale[c] = static_cast<double>(gamma[c]) / std::sqrt(static_cast<double>(variance[c]) + k_batch_norm_epsilon);
            shift[c] = static_cast<double>(beta[c]) - static_cast<double>(mean[c]) * scale[c];
        }

        TensorKernels::PackedWeights folded;
        folded.values.resize(static_cast<size_t>(classes) * width + classes);
        folded.offsets = { 0, static_cast<size_t>(classes) * width };
        for (uint32_t k = 0; k < classes; ++k) {
            double offset = bias[k];
            for (uint32_t c = 0; c < width; ++c) {
                const double w = weight[static_cast<size_t>(k) * width + c];
                folded.values[static_cast<size_t>(k) * width + c] = static_cast<float>(w * scale[c]);
                offset += w * shift[c];
            }
            folded.values[folded.offsets[1] + k] = static_cast<float>(offset);
        }
        return folded;
    }

    double cubic_near(double x)
    {
        return ((k_cubic + 2.0) * x - (k_cubic + 3.0)) * x * x + 1.0;
    }

    double cubic_far(double x)
    {
        return ((k_cubic * x - 5.0 * k_cubic) * x + 8.0 * k_cubic) * x - 4.0 * k_cubic;
    }

    std::array<double, 4> cubic_weights(double t)
    {
        return { cubic_far(t + 1.0), cubic_near(t), cubic_near(1.0 - t), cubic_far(2.0 - t) };
    }

    /**
     * One axis of the bicubic resampling the original code applies to the position grid: the source of output
     * index i is (i + 0.5) / scale - 0.5 with scale (extent + 0.1) / grid, taps clamped to the grid.
     */
    struct Taps {
        std::array<int, 4> index {};
        std::array<double, 4> weight {};
    };

    std::vector<Taps> axis_taps(uint32_t extent, double offset)
    {
        const double scale = (static_cast<double>(extent) + offset) / static_cast<double>(k_grid);
        std::vector<Taps> taps(extent);
        for (uint32_t i = 0; i < extent; ++i) {
            const double source = (static_cast<double>(i) + 0.5) / scale - 0.5;
            const double base = std::floor(source);
            const auto weights = cubic_weights(source - base);
            for (int k = 0; k < 4; ++k) {
                taps[i].index[k] = std::clamp(static_cast<int>(base) - 1 + k, 0, static_cast<int>(k_grid) - 1);
                taps[i].weight[k] = weights[k];
            }
        }
        return taps;
    }

    /**
     * The position of every token for a grid of h0 by w0 patches, one row per channel and one column per token.
     * The table holds the class position and then the learned grid, token after token.
     */
    std::vector<float> positions_for(std::span<const float> table, uint32_t width, uint32_t h0, uint32_t w0, double offset)
    {
        const size_t tokens = 1 + static_cast<size_t>(h0) * w0;
        std::vector<float> out(static_cast<size_t>(width) * tokens);
        for (uint32_t c = 0; c < width; ++c) {
            out[static_cast<size_t>(c) * tokens] = table[c];
        }
        const float* grid = table.data() + width;
        if (h0 == k_grid && w0 == k_grid) {
            for (size_t token = 1; token < tokens; ++token) {
                for (uint32_t c = 0; c < width; ++c) {
                    out[static_cast<size_t>(c) * tokens + token] = grid[(token - 1) * width + c];
                }
            }
            return out;
        }
        const auto rows = axis_taps(h0, offset);
        const auto columns = axis_taps(w0, offset);
        for (uint32_t y = 0; y < h0; ++y) {
            for (uint32_t x = 0; x < w0; ++x) {
                const size_t token = 1 + static_cast<size_t>(y) * w0 + x;
                for (uint32_t c = 0; c < width; ++c) {
                    double sum = 0.0;
                    for (int ky = 0; ky < 4; ++ky) {
                        double row = 0.0;
                        for (int kx = 0; kx < 4; ++kx) {
                            const size_t cell = static_cast<size_t>(rows[y].index[ky]) * k_grid + static_cast<size_t>(columns[x].index[kx]);
                            row += columns[x].weight[kx] * grid[cell * width + c];
                        }
                        sum += rows[y].weight[ky] * row;
                    }
                    out[static_cast<size_t>(c) * tokens + token] = static_cast<float>(sum);
                }
            }
        }
        return out;
    }

    std::vector<float> token_major(const std::vector<float>& rows, size_t channels, size_t tokens)
    {
        std::vector<float> out(rows.size());
        for (size_t channel = 0; channel < channels; ++channel) {
            for (size_t token = 0; token < tokens; ++token) {
                out[token * channels + channel] = rows[channel * tokens + token];
            }
        }
        return out;
    }

    uint32_t checked_tokens(uint32_t width, uint32_t height)
    {
        const uint32_t count = DinoV2Model::tokens(width, height);
        if (count == 0) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(),
                "DinoV2Model: an image of {} by {} pixels is not accepted: each side must be a multiple of {}, and it may have at most {} tokens",
                width, height, DinoV2Model::patch_size, DinoV2Model::max_tokens);
        }
        return count;
    }

}

struct DinoV2Model::Impl {
    struct Head {
        TensorKernels::PackedWeights packed;
        uint32_t scales { 1 };
    };

    struct Baseline {
        uint32_t frames {};
        uint32_t warmup {};
        uint32_t reach {};
        uint32_t passed { 0 };
        uint32_t taken { 0 };
        uint32_t grid_w { 0 };
        uint32_t grid_h { 0 };
    };

    struct DepthHead {
        TensorKernels::PackedWeights packed;
        uint32_t bins {};
        float min_depth {};
        float max_depth {};
    };

    InferenceRuntime runtime;
    ShaderExecutionContext<>* context;
    Layout layout;
    TensorKernels::PackedWeights front;
    std::vector<TensorKernels::PackedWeights> blocks;
    std::vector<float> position_table;
    std::array<std::optional<Head>, k_vocabularies> heads;
    std::optional<DepthHead> depth_head;
    size_t depth_cells { 0 };
    std::optional<Baseline> baseline;
    size_t departed { 0 };
    uint32_t grid_w { 0 };
    uint32_t grid_h { 0 };
    size_t resident { 0 };
    uint32_t placed_h { 0 };
    uint32_t placed_w { 0 };

    Impl(const Kakshya::TensorSet& weights, const Layout& shape, std::shared_ptr<GpuDispatchRecorder> shared)
        : runtime("DinoV2Model",
              GpuComputeConfig { .shader_path = TensorKernels::conv1d_shader, .workgroup_size = { TensorKernels::element_workgroup, 1, 1 }, .push_constant_size = sizeof(TensorKernels::Conv1dPC) },
              std::move(shared))
        , context(&runtime.context())
        , layout(shape)
    {
        front = pack(weights, front_specs(layout));
        const size_t table_size = (1 + static_cast<size_t>(k_grid) * k_grid) * layout.width;
        position_table.assign(front.values.begin() + static_cast<std::ptrdiff_t>(front.offsets[PositionTable]),
            front.values.begin() + static_cast<std::ptrdiff_t>(front.offsets[PositionTable] + table_size));
        TensorKernels::upload_packed_weights(*context, 0, WeightsFront, front);
        front.values = std::vector<float> {};

        blocks.resize(layout.blocks);
        const size_t width = layout.width;
        for (uint32_t block = 0; block < layout.blocks; ++block) {
            blocks[block] = pack(weights, block_specs(layout, block));
            fold_layer_scale(blocks[block], OutputWeight, OutputBias, ScaleAttention, width, width);
            fold_layer_scale(blocks[block], ReduceWeight, ReduceBias, ScaleFeed, width, width * k_expansion);
            TensorKernels::upload_packed_weights(*context, 0, WeightsBlock0 + block, blocks[block]);
            blocks[block].values = std::vector<float> {};
        }
    }

    [[nodiscard]] uint64_t address(uint32_t buffer) const
    {
        return runtime.address(buffer);
    }

    [[nodiscard]] bool stacked_blocks() const
    {
        return std::ranges::any_of(heads, [](const std::optional<Head>& head) { return head && head->scales == k_stacked_blocks; });
    }

    void ensure_capacity(uint32_t tokens, uint32_t patches)
    {
        using Portal::Graphics::BufferUsageHint;
        constexpr auto type = GpuBufferBinding::ElementType::FLOAT32;
        const size_t width = layout.width;
        context->ensure_shared_buffer(0, Patches, width * patches, type, BufferUsageHint::COMPUTE);
        for (const uint32_t buffer : { Hidden, Normed, Query, Key, Value, Tokens, Position }) {
            context->ensure_shared_buffer(0, buffer, width * tokens, type, BufferUsageHint::COMPUTE);
        }
        context->ensure_shared_buffer(0, Stats, 2ULL * tokens, type, BufferUsageHint::COMPUTE);
        context->ensure_shared_buffer(0, Scores, static_cast<size_t>(layout.heads) * tokens * tokens, type, BufferUsageHint::COMPUTE);
        context->ensure_shared_buffer(0, Expanded, width * k_expansion * tokens, type, BufferUsageHint::COMPUTE);
        context->ensure_shared_buffer(0, Pooled, 2 * width, type, BufferUsageHint::COMPUTE);
        if (stacked_blocks()) {
            context->ensure_shared_buffer(0, Stacked, k_stacked_blocks * width * tokens, type, BufferUsageHint::COMPUTE);
        }
        for (size_t slot = 0; slot < k_vocabularies; ++slot) {
            if (!heads[slot]) {
                continue;
            }
            const auto vocabulary = static_cast<LabelVocabulary>(slot);
            const size_t count = vocabulary == LabelVocabulary::ImageNet1k
                ? label_count(vocabulary)
                : static_cast<size_t>(label_count(vocabulary)) * tokens;
            context->ensure_shared_buffer(0, score_binding(vocabulary), count, type);
        }
        if (depth_head) {
            const size_t cells = static_cast<size_t>(patches) * depth_upsample * depth_upsample;
            context->ensure_shared_buffer(0, DepthJoined, 2 * width * patches, type, BufferUsageHint::COMPUTE);
            context->ensure_shared_buffer(0, DepthLogits, static_cast<size_t>(depth_head->bins) * patches, type, BufferUsageHint::COMPUTE);
            context->ensure_shared_buffer(0, DepthUpsampled, static_cast<size_t>(depth_head->bins) * cells, type, BufferUsageHint::COMPUTE);
            context->ensure_shared_buffer(0, DepthCells, cells, type, BufferUsageHint::COMPUTE);
        }
        if (baseline) {
            context->ensure_shared_buffer(0, BaselineSum, width * patches, type, BufferUsageHint::COMPUTE);
            context->ensure_shared_buffer(0, Departures, patches, type, BufferUsageHint::COMPUTE);
        }
    }

    /**
     * What this run does for the baseline: nothing while warming up, one addition while it is being
     * learned, and the comparison once it has its runs. A change of patch grid starts the learning over.
     */
    void append_baseline(std::vector<DependencyStage>& stages, uint32_t tokens, uint32_t h0, uint32_t w0)
    {
        departed = 0;
        if (!baseline) {
            return;
        }
        if (baseline->grid_w != w0 || baseline->grid_h != h0) {
            baseline->taken = 0;
            baseline->grid_w = w0;
            baseline->grid_h = h0;
        }
        if (baseline->passed < baseline->warmup) {
            ++baseline->passed;
            return;
        }

        const uint32_t patches = tokens - 1;
        const uint64_t features = address(Tokens) + sizeof(float);
        if (baseline->taken < baseline->frames) {
            stages.push_back(TensorKernels::feature_sum_stage(features, address(BaselineSum), layout.width, patches, tokens,
                baseline->taken == 0));
            ++baseline->taken;
            return;
        }
        stages.push_back(TensorKernels::feature_departure_stage(features, address(BaselineSum), address(Departures),
            layout.width, w0, h0, tokens, baseline->reach));
        departed = patches;
    }

    /**
     * Each patch joined with the class token, the head's convolution at patch resolution, its scores
     * upsampled, and the depth each cell expects. The convolution has a kernel of one, so doing it before
     * the upsampling, and not after as the repository does, gives the same values.
     */
    void append_depth(std::vector<DependencyStage>& stages, uint64_t hidden, uint32_t tokens, uint32_t h0, uint32_t w0) const
    {
        const uint32_t patches = tokens - 1;
        const uint32_t width = layout.width;
        const uint32_t bins = depth_head->bins;
        const uint64_t joined = address(DepthJoined);
        const uint64_t base = address(WeightsDepth);

        stages.push_back(TensorKernels::map_stage(hidden + sizeof(float), joined, width, patches, tokens, patches));
        stages.push_back(TensorKernels::columns_stage(
            { .rows = width, .count = patches, .src_columns = tokens, .dst_columns = patches, .src_step = 0 },
            hidden, joined + static_cast<uint64_t>(width) * patches * sizeof(float)));
        stages.push_back(TensorKernels::linear_stage(2 * width, bins, joined,
            depth_head->packed.address(base, 0), depth_head->packed.address(base, 1), address(DepthLogits), patches));
        stages.push_back(TensorKernels::resize_stage(bins, h0, w0, h0 * depth_upsample, w0 * depth_upsample,
            address(DepthLogits), address(DepthUpsampled)));
        stages.push_back(TensorKernels::bin_expectation_stage(address(DepthUpsampled), address(DepthCells), bins,
            patches * depth_upsample * depth_upsample, depth_head->min_depth,
            (depth_head->max_depth - depth_head->min_depth) / static_cast<float>(bins - 1), k_depth_floor));
    }

    void place_positions(uint32_t h0, uint32_t w0)
    {
        if (placed_h == h0 && placed_w == w0) {
            return;
        }
        const auto positions = positions_for(position_table, layout.width, h0, w0, k_interpolate_offset);
        context->upload_shared_raw(0, Position, reinterpret_cast<const uint8_t*>(positions.data()), positions.size() * sizeof(float));
        placed_h = h0;
        placed_w = w0;
    }

    [[nodiscard]] std::vector<float> read_tokens(uint32_t tokens)
    {
        std::vector<float> rows(static_cast<size_t>(layout.width) * tokens);
        context->download_shared(0, Tokens, rows.data(), rows.size() * sizeof(float));
        return token_major(rows, layout.width, tokens);
    }

    [[nodiscard]] uint64_t front_at(size_t slot) const
    {
        return front.address(address(WeightsFront), slot);
    }

    void append_embedding(std::vector<DependencyStage>& stages, uint32_t pixel_width, uint32_t pixel_height, uint32_t tokens,
        uint64_t image, uint64_t position, uint64_t patch_features, uint64_t hidden) const
    {
        const uint32_t patches = tokens - 1;
        const uint32_t width = layout.width;
        stages.push_back(TensorKernels::conv2d_stage(
            { .c_in = 3, .c_out = width, .kernel_h = k_patch, .kernel_w = k_patch, .stride = k_patch },
            image, front_at(PatchWeight), front_at(PatchBias), patch_features, 1, pixel_height, pixel_width));
        stages.push_back(TensorKernels::map_stage(front_at(ClassToken), hidden, width, 1, 1, tokens));
        stages.push_back(TensorKernels::map_stage(patch_features, hidden + sizeof(float), width, patches, patches, tokens));
        stages.push_back(TensorKernels::add_stage(hidden, position, hidden, width * tokens));
    }

    void append_block(std::vector<DependencyStage>& stages, uint32_t block, const TrunkBuffers& buffers, uint32_t tokens) const
    {
        const auto block_at = [&](size_t slot) { return blocks[block].address(address(WeightsBlock0 + block), slot); };
        const TensorKernels::TransformerWeights weights {
            .norm_attention = block_at(NormAttentionWeight),
            .norm_attention_bias = block_at(NormAttentionBias),
            .query = block_at(QueryWeight),
            .query_bias = block_at(QueryBias),
            .key = block_at(KeyWeight),
            .key_bias = block_at(KeyBias),
            .value = block_at(ValueWeight),
            .value_bias = block_at(ValueBias),
            .output = block_at(OutputWeight),
            .output_bias = block_at(OutputBias),
            .norm_feed = block_at(NormFeedWeight),
            .norm_feed_bias = block_at(NormFeedBias),
            .expand = block_at(ExpandWeight),
            .expand_bias = block_at(ExpandBias),
            .reduce = block_at(ReduceWeight),
            .reduce_bias = block_at(ReduceBias),
        };
        TensorKernels::append_transformer_block(stages, weights, buffers, layout.width, layout.heads,
            layout.width * k_expansion, tokens, k_norm_epsilon);
    }

    [[nodiscard]] uint32_t record(uint32_t pixel_width, uint32_t pixel_height, uint64_t image)
    {
        const uint32_t tokens = checked_tokens(pixel_width, pixel_height);
        const uint32_t h0 = pixel_height / k_patch;
        const uint32_t w0 = pixel_width / k_patch;
        const uint32_t patches = tokens - 1;
        const uint32_t width = layout.width;

        ensure_capacity(tokens, patches);
        place_positions(h0, w0);

        std::vector<DependencyStage> stages;
        const auto norm_into = [&](uint64_t src, uint64_t dst, uint64_t weight, uint64_t bias) {
            stages.push_back(TensorKernels::normalize_stats_stage(src, address(Stats), 1, width, tokens, k_norm_epsilon));
            stages.push_back(TensorKernels::normalize_apply_stage(src, address(Stats), weight, bias, dst, 1, width, tokens, NormAffine::Along));
        };

        const uint64_t hidden = address(Hidden);
        append_embedding(stages, pixel_width, pixel_height, tokens, image, address(Position), address(Patches), hidden);

        const TrunkBuffers trunk { .hidden = hidden, .normed = address(Normed), .stats = address(Stats), .query = address(Query),
            .key = address(Key), .value = address(Value), .scores = address(Scores), .expanded = address(Expanded) };
        const bool stacked = stacked_blocks();
        for (uint32_t block = 0; block < layout.blocks; ++block) {
            append_block(stages, block, trunk, tokens);

            if (stacked && block + k_stacked_blocks >= layout.blocks) {
                const uint64_t slot = static_cast<uint64_t>(block + k_stacked_blocks - layout.blocks) * width * tokens * sizeof(float);
                norm_into(hidden, address(Stacked) + slot, front_at(FinalNormWeight), front_at(FinalNormBias));
            }
        }

        norm_into(hidden, address(Tokens), front_at(FinalNormWeight), front_at(FinalNormBias));

        const uint64_t pooled = address(Pooled);
        stages.push_back(TensorKernels::map_stage(address(Tokens), pooled, width, 1, tokens, 1));
        stages.push_back(TensorKernels::map_stage(address(Tokens) + sizeof(float), address(Patches), width, patches, tokens, patches));
        stages.push_back(TensorKernels::reduce_stage(address(Patches), pooled + static_cast<uint64_t>(width) * sizeof(float), width, patches, 1,
            Portal::Graphics::KernelOp::Sum, 1.0F / static_cast<float>(patches)));

        for (size_t slot = 0; slot < k_vocabularies; ++slot) {
            if (!heads[slot]) {
                continue;
            }
            const auto vocabulary = static_cast<LabelVocabulary>(slot);
            const uint32_t classes = label_count(vocabulary);
            const uint64_t base = address(head_weight_binding(vocabulary));
            const auto& packed = heads[slot]->packed;
            if (vocabulary == LabelVocabulary::ImageNet1k) {
                stages.push_back(TensorKernels::conv1d_stage({ .c_in = 2 * width, .c_out = classes, .kernel = 1 },
                    pooled, packed.address(base, 0), packed.address(base, 1), address(score_binding(vocabulary)), 1, 1));
            } else {
                const uint32_t scales = heads[slot]->scales;
                stages.push_back(TensorKernels::linear_stage(width * scales, classes, scales == 1 ? address(Tokens) : address(Stacked),
                    packed.address(base, 0), packed.address(base, 1), address(score_binding(vocabulary)), tokens));
            }
        }

        if (depth_head) {
            append_depth(stages, hidden, tokens, h0, w0);
        }
        append_baseline(stages, tokens, h0, w0);

        context->record_stages(stages);
        depth_cells = depth_head ? static_cast<size_t>(patches) * depth_upsample * depth_upsample : 0;
        resident = tokens;
        grid_h = h0;
        grid_w = w0;
        return tokens;
    }
};

void DinoV2Model::learn_baseline(uint32_t frames, uint32_t warmup, uint32_t reach)
{
    m_impl->runtime.refuse_outstanding();
    if (frames == 0 || reach > max_baseline_reach) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: a baseline averages at least 1 run and reaches at most {} patches, not {} and {}",
            max_baseline_reach, frames, reach);
    }
    m_impl->baseline = Impl::Baseline { .frames = frames, .warmup = warmup, .reach = reach };
    m_impl->departed = 0;
}

void DinoV2Model::forget_baseline()
{
    m_impl->runtime.refuse_outstanding();
    m_impl->baseline.reset();
    m_impl->departed = 0;
}

bool DinoV2Model::learns_baseline() const noexcept
{
    return m_impl->baseline.has_value();
}

bool DinoV2Model::has_baseline() const noexcept
{
    return m_impl->baseline && m_impl->baseline->taken == m_impl->baseline->frames;
}

std::vector<float> DinoV2Model::departures()
{
    std::vector<float> out(m_impl->departed);
    if (!out.empty()) {
        m_impl->context->download_shared(0, Departures, out.data(), out.size() * sizeof(float));
    }
    return out;
}

SharedSlot DinoV2Model::departure_buffer()
{
    m_impl->context->ensure_shared_buffer(0, Departures, 1, GpuBufferBinding::ElementType::FLOAT32,
        Portal::Graphics::BufferUsageHint::COMPUTE);
    return m_impl->context->shared_slot(0, Departures);
}

std::string DinoV2Model::diagnose(const Kakshya::TensorSet& weights)
{
    std::string reason;
    const auto layout = read_layout(weights, reason);
    if (!layout) {
        return reason;
    }
    if (std::string why = TensorKernels::check_tensors(weights, front_specs(*layout)); !why.empty()) {
        return why;
    }
    for (uint32_t block = 0; block < layout->blocks; ++block) {
        if (std::string why = TensorKernels::check_tensors(weights, block_specs(*layout, block)); !why.empty()) {
            return why;
        }
    }
    return {};
}

std::string DinoV2Model::diagnose_head(LabelVocabulary vocabulary, uint32_t width, const Kakshya::TensorSet& weights)
{
    std::string reason;
    return fit_head(vocabulary, width, weights, reason) ? std::string {} : reason;
}

uint32_t DinoV2Model::grid_extent(uint32_t pixels) noexcept
{
    return pixels % patch_size == 0 ? pixels / patch_size : 0;
}

uint32_t DinoV2Model::tokens(uint32_t width, uint32_t height) noexcept
{
    const uint32_t across = grid_extent(width);
    const uint32_t down = grid_extent(height);
    if (across == 0 || down == 0) {
        return 0;
    }
    const uint64_t count = 1ULL + static_cast<uint64_t>(across) * down;
    return count > max_tokens ? 0U : static_cast<uint32_t>(count);
}

DinoV2Model::DinoV2Model(const Kakshya::TensorSet& weights)
    : DinoV2Model(weights, nullptr)
{
}

DinoV2Model::DinoV2Model(const Kakshya::TensorSet& weights, std::shared_ptr<GpuDispatchRecorder> recording)
{
    if (const std::string reason = diagnose(weights); !reason.empty()) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: {}", reason);
    }
    std::string reason;
    m_impl = std::make_unique<Impl>(weights, *read_layout(weights, reason), std::move(recording));
}

DinoV2Model::~DinoV2Model() = default;

std::shared_ptr<GpuDispatchRecorder> DinoV2Model::recording() const noexcept
{
    return m_impl->runtime.recording();
}

uint32_t DinoV2Model::width() const noexcept
{
    return m_impl->layout.width;
}

void DinoV2Model::attach_head(LabelVocabulary vocabulary, const Kakshya::TensorSet& weights)
{
    m_impl->runtime.refuse_outstanding();
    std::string reason;
    const auto fit = fit_head(vocabulary, width(), weights, reason);
    if (!fit) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: {}", reason);
    }
    if (fit->scales == k_stacked_blocks && m_impl->layout.blocks < k_stacked_blocks) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: a head that reads {} blocks needs a backbone of at least that many", k_stacked_blocks);
    }
    auto packed = pack(weights, head_specs(vocabulary, width(), fit->scales, fit->prefix));
    if (vocabulary != LabelVocabulary::ImageNet1k) {
        packed = fold_segmentation_head(packed, label_count(vocabulary), width() * fit->scales);
    }
    TensorKernels::upload_packed_weights(*m_impl->context, 0, head_weight_binding(vocabulary), packed);
    packed.values = std::vector<float> {};
    m_impl->heads[vocabulary_slot(vocabulary)] = Impl::Head { .packed = std::move(packed), .scales = fit->scales };
}

bool DinoV2Model::has_head(LabelVocabulary vocabulary) const noexcept
{
    return m_impl->heads[vocabulary_slot(vocabulary)].has_value();
}

std::string DinoV2Model::diagnose_depth_head(uint32_t width, const Kakshya::TensorSet& weights)
{
    std::string reason;
    return fit_depth_head(width, weights, reason) ? std::string {} : reason;
}

void DinoV2Model::attach_depth_head(const Kakshya::TensorSet& weights, float min_depth, float max_depth)
{
    m_impl->runtime.refuse_outstanding();
    if (!std::isfinite(min_depth) || !std::isfinite(max_depth) || !(max_depth > min_depth)) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: the depth range {} to {} is empty or not finite", min_depth, max_depth);
    }
    std::string reason;
    const auto fit = fit_depth_head(width(), weights, reason);
    if (!fit) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: {}", reason);
    }
    auto packed = pack(weights, depth_specs(fit->bins, width(), fit->prefix));
    TensorKernels::upload_packed_weights(*m_impl->context, 0, WeightsDepth, packed);
    packed.values = std::vector<float> {};
    m_impl->depth_head = Impl::DepthHead { .packed = std::move(packed), .bins = fit->bins, .min_depth = min_depth, .max_depth = max_depth };
    m_impl->depth_cells = 0;
}

bool DinoV2Model::has_depth_head() const noexcept
{
    return m_impl->depth_head.has_value();
}

std::vector<float> DinoV2Model::process(std::span<const float> pixels, uint32_t width, uint32_t height)
{
    m_impl->runtime.refuse_outstanding();
    const uint32_t count = checked_tokens(width, height);
    if (pixels.size() != 3ULL * width * height) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: {} values were given for an image of {} by {} that needs {}",
            pixels.size(), width, height, 3ULL * width * height);
    }
    static_cast<void>(input_buffer(width, height));
    m_impl->context->upload_shared_raw(0, Input, reinterpret_cast<const uint8_t*>(pixels.data()), pixels.size() * sizeof(float));
    static_cast<void>(m_impl->record(width, height, m_impl->address(Input)));
    return m_impl->read_tokens(count);
}

bool DinoV2Model::submit(std::span<const float> pixels, uint32_t width, uint32_t height)
{
    if (m_impl->runtime.busy()) {
        return false;
    }
    const uint32_t count = checked_tokens(width, height);
    if (pixels.size() != 3ULL * width * height) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: {} values were given for an image of {} by {} that needs {}",
            pixels.size(), width, height, 3ULL * width * height);
    }
    static_cast<void>(input_buffer(width, height));
    m_impl->context->upload_shared_raw(0, Input, reinterpret_cast<const uint8_t*>(pixels.data()), pixels.size() * sizeof(float));
    static_cast<void>(m_impl->record(width, height, m_impl->address(Input)));
    m_impl->runtime.submit(count);
    return true;
}

bool DinoV2Model::ready() const
{
    return m_impl->runtime.ready();
}

std::optional<std::vector<float>> DinoV2Model::collect()
{
    const auto count = m_impl->runtime.take();
    if (!count) {
        return std::nullopt;
    }
    return m_impl->read_tokens(static_cast<uint32_t>(*count));
}

bool DinoV2Model::submit_resident(uint64_t pixels, uint32_t width, uint32_t height)
{
    if (m_impl->runtime.busy()) {
        return false;
    }
    const uint32_t count = checked_tokens(width, height);
    static_cast<void>(m_impl->record(width, height, pixels));
    m_impl->runtime.submit(count);
    return true;
}

void DinoV2Model::hand_over_results(GpuDispatchRecorder& next)
{
    m_impl->runtime.refuse_outstanding();
    const auto hand_over = [&](uint32_t buffer, bool written) {
        if (written && m_impl->context->shared_slot(0, buffer)) {
            m_impl->context->hand_over_shared(0, buffer, next);
        }
    };
    hand_over(Tokens, true);
    for (const auto vocabulary : { LabelVocabulary::ImageNet1k, LabelVocabulary::Ade20k, LabelVocabulary::Voc2012 }) {
        hand_over(score_binding(vocabulary), true);
    }
    hand_over(DepthCells, m_impl->depth_cells > 0);
    hand_over(Departures, m_impl->departed > 0);
}

bool DinoV2Model::submit_image(uint32_t width, uint32_t height)
{
    if (m_impl->runtime.busy()) {
        return false;
    }
    const uint32_t count = checked_tokens(width, height);
    static_cast<void>(m_impl->record(width, height, m_impl->address(Input)));
    m_impl->runtime.submit(count);
    return true;
}

std::optional<uint32_t> DinoV2Model::finish()
{
    const auto count = m_impl->runtime.take();
    if (!count) {
        return std::nullopt;
    }
    return static_cast<uint32_t>(*count);
}

SharedSlot DinoV2Model::input_buffer(uint32_t width, uint32_t height)
{
    static_cast<void>(checked_tokens(width, height));
    m_impl->context->ensure_shared_buffer(0, Input, 3ULL * width * height, GpuBufferBinding::ElementType::FLOAT32,
        Portal::Graphics::BufferUsageHint::COMPUTE);
    return m_impl->context->shared_slot(0, Input);
}

size_t DinoV2Model::record(uint32_t width, uint32_t height)
{
    return m_impl->record(width, height, m_impl->address(Input));
}

std::vector<float> DinoV2Model::depth()
{
    if (m_impl->depth_cells == 0) {
        error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: no image has been run with a depth head attached");
    }
    std::vector<float> cells(m_impl->depth_cells);
    m_impl->context->download_shared(0, DepthCells, cells.data(), cells.size() * sizeof(float));
    return cells;
}

SharedSlot DinoV2Model::depth_buffer()
{
    m_impl->context->ensure_shared_buffer(0, DepthCells, depth_upsample * depth_upsample, GpuBufferBinding::ElementType::FLOAT32,
        Portal::Graphics::BufferUsageHint::COMPUTE);
    return m_impl->context->shared_slot(0, DepthCells);
}

SharedSlot DinoV2Model::token_buffer()
{
    m_impl->context->ensure_shared_buffer(0, Tokens, m_impl->layout.width, GpuBufferBinding::ElementType::FLOAT32,
        Portal::Graphics::BufferUsageHint::COMPUTE);
    return m_impl->context->shared_slot(0, Tokens);
}

std::vector<float> DinoV2Model::embedding()
{
    if (m_impl->resident == 0) {
        error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: no image has been run");
    }
    std::vector<float> pooled(2ULL * m_impl->layout.width);
    m_impl->context->download_shared(0, Pooled, pooled.data(), pooled.size() * sizeof(float));
    return pooled;
}

std::shared_ptr<Portal::Graphics::GpuBufferHandle> DinoV2Model::token_handle()
{
    m_impl->context->ensure_shared_buffer(0, Tokens, m_impl->layout.width, GpuBufferBinding::ElementType::FLOAT32,
        Portal::Graphics::BufferUsageHint::COMPUTE);
    return std::make_shared<Portal::Graphics::GpuBufferHandle>(m_impl->context->shared_buffer_handle(0, Tokens));
}

std::vector<float> DinoV2Model::class_scores()
{
    if (!has_head(LabelVocabulary::ImageNet1k) || m_impl->resident == 0) {
        error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: the ImageNet1k head is not attached or no image has been run");
    }
    std::vector<float> scores(label_count(LabelVocabulary::ImageNet1k));
    m_impl->context->download_shared(0, score_binding(LabelVocabulary::ImageNet1k), scores.data(), scores.size() * sizeof(float));
    return scores;
}

std::vector<float> DinoV2Model::patch_scores(LabelVocabulary vocabulary)
{
    if (vocabulary == LabelVocabulary::ImageNet1k) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: the ImageNet1k head scores the image, not its patches");
    }
    if (!has_head(vocabulary) || m_impl->resident == 0) {
        error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: the head is not attached or no image has been run");
    }
    const size_t classes = label_count(vocabulary);
    const size_t tokens = m_impl->resident;
    std::vector<float> rows(classes * tokens);
    m_impl->context->download_shared(0, score_binding(vocabulary), rows.data(), rows.size() * sizeof(float));
    std::vector<float> out(classes * (tokens - 1));
    for (size_t k = 0; k < classes; ++k) {
        std::copy_n(rows.begin() + static_cast<std::ptrdiff_t>(k * tokens + 1), tokens - 1, out.begin() + static_cast<std::ptrdiff_t>(k * (tokens - 1)));
    }
    return out;
}

SharedSlot DinoV2Model::score_buffer(LabelVocabulary vocabulary)
{
    m_impl->context->ensure_shared_buffer(0, score_binding(vocabulary), label_count(vocabulary), GpuBufferBinding::ElementType::FLOAT32);
    return m_impl->context->shared_slot(0, score_binding(vocabulary));
}

uint32_t DinoV2Model::blocks() const noexcept
{
    return m_impl->layout.blocks;
}

uint32_t DinoV2Model::heads() const noexcept
{
    return m_impl->layout.heads;
}

std::vector<float> DinoV2Model::positions(uint32_t width, uint32_t height, double offset) const
{
    static_cast<void>(checked_tokens(width, height));
    return positions_for(m_impl->position_table, m_impl->layout.width, height / k_patch, width / k_patch, offset);
}

uint32_t DinoV2Model::append_embedding(std::vector<DependencyStage>& stages, uint32_t width, uint32_t height,
    uint64_t image, uint64_t positions, uint64_t patches, uint64_t hidden) const
{
    const uint32_t count = checked_tokens(width, height);
    m_impl->append_embedding(stages, width, height, count, image, positions, patches, hidden);
    return count;
}

void DinoV2Model::append_blocks(std::vector<DependencyStage>& stages, uint32_t first, uint32_t count,
    const TrunkBuffers& buffers, uint32_t tokens) const
{
    if (tokens == 0 || first > m_impl->layout.blocks || count > m_impl->layout.blocks - first) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: blocks {} to {} of {} over {} tokens cannot be run",
            first, first + count, m_impl->layout.blocks, tokens);
    }
    for (uint32_t block = first; block < first + count; ++block) {
        m_impl->append_block(stages, block, buffers, tokens);
    }
}

uint32_t DinoV2Model::grid_width() const noexcept
{
    return m_impl->grid_w;
}

uint32_t DinoV2Model::grid_height() const noexcept
{
    return m_impl->grid_h;
}

} // namespace MayaFlux::Yantra
