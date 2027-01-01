#include "DinoV2Model.hpp"

#include "ModelRun.hpp"
#include "TransformerBlock.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/InferenceExecutionContext.hpp"
#include "MayaFlux/Yantra/Executors/TensorKernels/Stages.hpp"

namespace MayaFlux::Yantra {

namespace {

    using Kinesis::Vision::label_count;
    using Kinesis::Vision::LabelVocabulary;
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

    constexpr size_t vocabulary_slot(LabelVocabulary vocabulary)
    {
        return static_cast<size_t>(vocabulary);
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

    Kakshya::TensorData held(std::vector<float> values, std::vector<uint64_t> shape)
    {
        return *Kakshya::TensorData::from_values<float>(values, std::move(shape));
    }

    /** One tensor of a packed set. */
    std::vector<float> tensor_of(const TensorKernels::PackedWeights& packed, size_t index)
    {
        const size_t end = index + 1 < packed.offsets.size() ? packed.offsets[index + 1] : packed.values.size();
        return { packed.values.begin() + static_cast<std::ptrdiff_t>(packed.offsets[index]), packed.values.begin() + static_cast<std::ptrdiff_t>(end) };
    }

    Kakshya::TensorSpec free_rows(uint64_t rows)
    {
        return Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), { rows, 0 });
    }

    /** The tokens of an image [1, 3, height, width]: the patches after the class token, the positions added. */
    InferenceGraph::Value embed(InferenceGraph& graph, InferenceGraph::Value image, InferenceGraph::Value positions,
        const TransformerBlock::Layer& patch, InferenceGraph::Weight class_token, uint32_t width)
    {
        const auto patches = graph.add(TensorKernels::Conv2d { .c_in = 3, .c_out = width, .kernel_h = k_patch, .kernel_w = k_patch, .stride = k_patch },
            { image }, { patch[0], patch[1] });
        const auto first = graph.add(TensorKernels::Reshape { { width, 1 } }, { graph.add(TensorKernels::Constant {}, {}, { class_token }) });
        const auto placed = graph.add(TensorKernels::Concat { .axis = 1 }, { first, graph.add(TensorKernels::Reshape { { width, 0 } }, { patches }) });
        return graph.add(TensorKernels::Add {}, { placed, positions });
    }

    /** The backbone over one image of any accepted size. */
    struct BackboneGraph {
        using Value = InferenceGraph::Value;
        using Weight = InferenceGraph::Weight;

        InferenceGraph graph;
        Value image;
        Value positions;
        Value tokens;
        Value embedding;
        /** The tokens after each of the last blocks, before the final normalisation. */
        std::vector<Value> last_blocks;
        TransformerBlock::Layer patch {};
        Weight class_token {};
        TransformerBlock::Layer final_norm {};
        std::vector<TransformerBlock> blocks;

        BackboneGraph(const Kakshya::TensorSet& weights, const Layout& layout)
        {
            const uint64_t width = layout.width;
            const auto front = front_specs(layout);
            image = graph.input(Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), { 1, 3, 0, 0 }));
            positions = graph.input(free_rows(width));
            patch = pair(front[PatchWeight], front[PatchBias]);
            class_token = graph.weight(front[ClassToken]);
            final_norm = pair(front[FinalNormWeight], front[FinalNormBias]);

            Value hidden = embed(graph, image, positions, patch, class_token, layout.width);
            for (uint32_t block = 0; block < layout.blocks; ++block) {
                blocks.push_back(block_weights(weights, layout, block));
                hidden = add_transformer_block(graph, hidden, blocks.back(), 0, layout.width, layout.heads, layout.width * k_expansion, k_norm_epsilon);
                if (block + k_stacked_blocks >= layout.blocks) {
                    last_blocks.push_back(hidden);
                    graph.keep(hidden);
                }
            }
            tokens = normalize_tokens(graph, hidden, final_norm, 0, k_norm_epsilon);

            const Value of_class = graph.add(TensorKernels::Slice { .axis = 1, .count = 1 }, { tokens });
            const Value mean = graph.add(TensorKernels::Reduce { .axis = 1, .mean = true }, { graph.add(TensorKernels::Slice { .axis = 1, .first = 1 }, { tokens }) });
            embedding = graph.add(TensorKernels::Concat { .axis = 0 }, { graph.add(TensorKernels::Reshape { { width } }, { of_class }), mean });
            graph.keep(tokens);
            graph.keep(embedding);
        }

    private:
        TransformerBlock::Layer pair(const TensorRequirement& weight, const TensorRequirement& bias)
        {
            const Weight first = graph.weight(weight);
            return { first, graph.weight(bias) };
        }

        /** A block's weights, the layer scale that follows a dense layer folded into it. */
        TransformerBlock block_weights(const Kakshya::TensorSet& weights, const Layout& layout, uint32_t block)
        {
            const auto specs = block_specs(layout, block);
            const auto layer = [&](size_t weight) { return pair(specs[weight], specs[weight + 1]); };
            const auto scaled = [&](size_t weight, size_t scale) -> TransformerBlock::Layer {
                auto packed = pack(weights, { specs[weight], specs[weight + 1], specs[scale] });
                fold_layer_scale(packed, 0, 1, 2, specs[weight].shape[0], specs[weight].shape[1]);
                const Weight first = graph.weight(held(tensor_of(packed, 0), specs[weight].shape));
                return { first, graph.weight(held(tensor_of(packed, 1), specs[weight + 1].shape)) };
            };
            return { .norm_attention = layer(NormAttentionWeight), .query = layer(QueryWeight), .key = layer(KeyWeight), .value = layer(ValueWeight),
                .output = scaled(OutputWeight, ScaleAttention), .norm_feed = layer(NormFeedWeight), .expand = layer(ExpandWeight),
                .reduce = scaled(ReduceWeight, ScaleFeed) };
        }
    };

    /** A graph over what the backbone gives, and the context that runs it. */
    struct Attached {
        InferenceGraph graph;
        std::vector<InferenceGraph::Value> inputs;
        InferenceGraph::Value result;
        std::unique_ptr<InferenceExecutionContext> context;

        void start(const std::shared_ptr<GpuDispatchRecorder>& recording)
        {
            context = std::make_unique<InferenceExecutionContext>(std::move(graph), Kakshya::TensorSet {}, recording);
        }
    };

    Attached class_head(const TensorKernels::PackedWeights& head, uint32_t classes, uint32_t width)
    {
        Attached made;
        made.inputs.push_back(made.graph.input(Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), { 1, 2ULL * width, 1 })));
        const auto weight = made.graph.weight(held(tensor_of(head, 0), { classes, 2ULL * width, 1 }));
        made.result = made.graph.add(TensorKernels::Conv1d { .c_in = 2 * width, .c_out = classes, .kernel = 1 }, made.inputs,
            { weight, made.graph.weight(held(tensor_of(head, 1), { classes })) });
        made.graph.output(made.result);
        return made;
    }

    /**
     * A segmentation head over the tokens of one scale, or over those of several blocks, each through the final
     * normalisation.
     * @param norm The backbone's, on the device. Not read for one scale.
     */
    Attached segmentation_head(const TensorKernels::PackedWeights& head, uint32_t classes, uint32_t width, uint32_t scales,
        const std::array<InferenceExecutionContext::Tensor, 2>& norm)
    {
        Attached made;
        auto& graph = made.graph;
        for (uint32_t scale = 0; scale < scales; ++scale) {
            made.inputs.push_back(graph.input(free_rows(width)));
        }
        InferenceGraph::Value read = made.inputs.front();
        if (scales > 1) {
            const auto scale_by = graph.weight(norm[0]);
            const auto shift_by = graph.weight(norm[1]);
            std::vector<InferenceGraph::Value> normed;
            for (const auto input : made.inputs) {
                normed.push_back(normalize_tokens(graph, input, { scale_by, shift_by }, 0, k_norm_epsilon));
            }
            read = graph.add(TensorKernels::Concat { .axis = 0 }, normed);
        }
        const auto weight = graph.weight(held(tensor_of(head, 0), { classes, static_cast<uint64_t>(width) * scales }));
        made.result = graph.add(TensorKernels::Linear { .in = width * scales, .out = classes }, { read },
            { weight, graph.weight(held(tensor_of(head, 1), { classes })) });
        graph.output(made.result);
        return made;
    }

    using Specs = std::span<const Kakshya::TensorSpec>;
    using Shaped = std::expected<Kakshya::TensorSpec, std::string>;

    Kakshya::TensorSpec floats_of(std::vector<uint64_t> shape)
    {
        return Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), std::move(shape));
    }

    uint32_t extent_of(const Kakshya::TensorSpec& spec, size_t axis)
    {
        return static_cast<uint32_t>(spec.shape[axis]);
    }

    /**
     * Each patch joined with the class token, the head's convolution at patch resolution, its scores
     * upsampled, and the depth each cell expects. The convolution has a kernel of one, so doing it before
     * the upsampling, and not after as the repository does, gives the same values.
     *
     * The second input is read for its shape alone, the patches down and across.
     */
    Attached depth_graph(const TensorKernels::PackedWeights& head, uint32_t bins, uint32_t width, float min_depth, float max_depth)
    {
        constexpr uint32_t up = DinoV2Model::depth_upsample;
        Attached made;
        auto& graph = made.graph;
        const auto hidden = made.inputs.emplace_back(graph.input(free_rows(width)));
        const auto grid = made.inputs.emplace_back(graph.input(free_rows(0)));

        const auto joined = graph.add(InferenceGraph::Custom {
                                          .shape = [width](Specs inputs) -> Shaped { return floats_of({ 2ULL * width, inputs[0].shape[1] - 1 }); },
                                          .stages = [width](const InferenceGraph::CustomCall& call) {
                                              const uint32_t tokens = extent_of(call.inputs[0], 1);
                                              const uint32_t patches = tokens - 1;
                                              const uint64_t from = call.input_addresses[0];
                                              return std::vector {
                                                  TensorKernels::map_stage(from + sizeof(float), call.result_address, width, patches, tokens, patches),
                                                  TensorKernels::columns_stage({ .rows = width, .count = patches, .src_columns = tokens, .dst_columns = patches, .src_step = 0 },
                                                      from, call.result_address + static_cast<uint64_t>(width) * patches * sizeof(float)),
                                              };
                                          },
                                      },
            { hidden });
        const auto weight = graph.weight(held(tensor_of(head, 0), { bins, 2ULL * width }));
        const auto logits = graph.add(TensorKernels::Linear { .in = 2 * width, .out = bins }, { joined }, { weight, graph.weight(held(tensor_of(head, 1), { bins })) });
        const auto upsampled = graph.add(InferenceGraph::Custom {
                                             .shape = [](Specs inputs) -> Shaped { return floats_of({ inputs[0].shape[0], inputs[1].shape[0] * up, inputs[1].shape[1] * up }); },
                                             .stages = [](const InferenceGraph::CustomCall& call) {
                                                 const uint32_t h0 = extent_of(call.inputs[1], 0);
                                                 const uint32_t w0 = extent_of(call.inputs[1], 1);
                                                 return std::vector { TensorKernels::resize_stage(extent_of(call.inputs[0], 0), h0, w0, h0 * up, w0 * up,
                                                     call.input_addresses[0], call.result_address) };
                                             },
                                         },
            { logits, grid });
        made.result = graph.add(InferenceGraph::Custom {
                                    .shape = [](Specs inputs) -> Shaped { return floats_of({ inputs[0].shape[1], inputs[0].shape[2] }); },
                                    .stages = [min_depth, max_depth](const InferenceGraph::CustomCall& call) {
                                        const uint32_t rows = extent_of(call.inputs[0], 0);
                                        return std::vector { TensorKernels::bin_expectation_stage(call.input_addresses[0], call.result_address, rows,
                                            extent_of(call.inputs[0], 1) * extent_of(call.inputs[0], 2), min_depth,
                                            (max_depth - min_depth) / static_cast<float>(rows - 1), k_depth_floor) };
                                    },
                                },
            { upsampled });
        graph.keep(made.result);
        return made;
    }

    struct Baseline {
        uint32_t frames {};
        uint32_t warmup {};
        uint32_t passed { 0 };
        uint32_t taken { 0 };
        uint32_t grid_w { 0 };
        uint32_t grid_h { 0 };
    };

    /** What a run does with the baseline, as the number of its graph. */
    enum BaselineStep : uint32_t {
        BeginSum,
        AddToSum,
        Compare
    };

    /** The graph of a baseline and the number that says what a run of it does. */
    struct Comparison {
        Attached runs;
        InferenceGraph::Number step;
    };

    /**
     * One addition to the sum of the baseline while it is learned, and the comparison with it once it has
     * its runs. The second input is read for its shape alone, as in the depth head.
     */
    Comparison baseline_graph(uint32_t reach, uint32_t width)
    {
        Comparison made;
        auto& graph = made.runs.graph;
        made.step = graph.number();
        made.runs.inputs = { graph.input(free_rows(width)), graph.input(free_rows(0)) };
        made.runs.result = graph.add(InferenceGraph::Custom {
                                         .shape = [](Specs inputs) -> Shaped { return floats_of(inputs[1].shape); },
                                         .stages = [reach, width](const InferenceGraph::CustomCall& call) {
                                             const uint32_t tokens = extent_of(call.inputs[0], 1);
                                             const uint64_t features = call.input_addresses[0] + sizeof(float);
                                             if (call.numbers[0] != Compare) {
                                                 return std::vector { TensorKernels::feature_sum_stage(
                                                     features, call.state_addresses[0], width, tokens - 1, tokens, call.numbers[0] == BeginSum) };
                                             }
                                             return std::vector { TensorKernels::feature_departure_stage(features, call.state_addresses[0], call.result_address,
                                                 width, extent_of(call.inputs[1], 1), extent_of(call.inputs[1], 0), tokens, reach) };
                                         },
                                     },
            made.runs.inputs, {}, { graph.state({ width, DinoV2Model::max_tokens }) }, { made.step });
        graph.keep(made.runs.result);
        return made;
    }

}

struct DinoV2Model::Impl {
    struct Head {
        Attached runs;
        uint32_t scales { 1 };
    };

    ModelRun run;
    std::shared_ptr<GpuDispatchRecorder> recording;
    Layout layout;
    BackboneGraph network;
    InferenceExecutionContext trunk;
    /** The context that recorded last of this run. */
    InferenceExecutionContext* last { nullptr };
    std::vector<float> position_table;
    std::array<std::optional<Head>, k_vocabularies> heads;
    std::optional<Attached> depth_head;
    size_t depth_cells { 0 };
    std::optional<Baseline> baseline;
    std::optional<Comparison> comparison;
    size_t departed { 0 };
    uint32_t grid_w { 0 };
    uint32_t grid_h { 0 };
    size_t resident { 0 };
    uint32_t placed_h { 0 };
    uint32_t placed_w { 0 };

    Impl(const Kakshya::TensorSet& weights, const Layout& shape, std::shared_ptr<GpuDispatchRecorder> shared)
        : run("DinoV2Model")
        , recording(shared ? std::move(shared) : std::make_shared<GpuDispatchRecorder>(true))
        , layout(shape)
        , network(weights, layout)
        , trunk(std::move(network.graph), weights, recording)
        , position_table(pack(weights, { front_specs(layout)[PositionTable] }).values)
    {
    }

    void run_on(InferenceExecutionContext& context)
    {
        context.record();
        last = &context;
    }

    [[nodiscard]] uint64_t address(InferenceGraph::Value value) const { return trunk.slot(value).address(); }

    void place_positions(uint32_t h0, uint32_t w0)
    {
        if (placed_h == h0 && placed_w == w0) {
            return;
        }
        const auto positions = positions_for(position_table, layout.width, h0, w0, k_interpolate_offset);
        trunk.set(network.positions, { layout.width, positions.size() / layout.width }, positions);
        placed_h = h0;
        placed_w = w0;
    }

    /** Gives a head the tokens it reads: of the last blocks as they are, or the normalised ones of the last. */
    void feed(Head& head, uint32_t tokens)
    {
        for (size_t scale = 0; scale < head.runs.inputs.size(); ++scale) {
            head.runs.context->set(head.runs.inputs[scale], { layout.width, tokens },
                address(head.scales == 1 ? network.tokens : network.last_blocks[scale]));
        }
    }

    void feed_grid(Attached& attached, InferenceGraph::Value from, uint32_t tokens, uint32_t h0, uint32_t w0)
    {
        attached.context->set(attached.inputs[0], { layout.width, tokens }, address(from));
        attached.context->set(attached.inputs[1], { h0, w0 }, address(from));
    }

    /** The buffers of the backbone's results, made for the smallest image when nothing has been run. */
    [[nodiscard]] SharedSlot result_slot(InferenceGraph::Value value)
    {
        if (!trunk.slot(value)) {
            static_cast<void>(trunk.input_slot(network.image, { 1, 3, k_patch, k_patch }));
            place_positions(1, 1);
            trunk.prepare();
        }
        return trunk.slot(value);
    }

    [[nodiscard]] SharedSlot slot_of(Attached& attached, const std::function<void()>& give_inputs)
    {
        if (!attached.context->slot(attached.result)) {
            static_cast<void>(result_slot(network.tokens));
            give_inputs();
            attached.context->prepare();
        }
        return attached.context->slot(attached.result);
    }

    /**
     * What this run does for the baseline: nothing while warming up, one addition while it is being
     * learned, and the comparison once it has its runs. A change of patch grid starts the learning over.
     */
    void record_baseline(uint32_t tokens, uint32_t h0, uint32_t w0)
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
        auto& runs = comparison->runs;
        const bool learning = baseline->taken < baseline->frames;
        runs.context->set(comparison->step, !learning ? Compare : (baseline->taken == 0 ? BeginSum : AddToSum));
        feed_grid(runs, network.tokens, tokens, h0, w0);
        run_on(*runs.context);
        if (learning) {
            ++baseline->taken;
        } else {
            departed = tokens - 1;
        }
    }

    /** Runs the image that was given last, of an accepted size. */
    [[nodiscard]] uint32_t record(uint32_t pixel_width, uint32_t pixel_height)
    {
        const uint32_t tokens = checked_tokens(pixel_width, pixel_height);
        const uint32_t h0 = pixel_height / k_patch;
        const uint32_t w0 = pixel_width / k_patch;
        place_positions(h0, w0);
        run_on(trunk);

        for (size_t slot = 0; slot < k_vocabularies; ++slot) {
            if (!heads[slot]) {
                continue;
            }
            auto& head = *heads[slot];
            if (static_cast<LabelVocabulary>(slot) == LabelVocabulary::ImageNet1k) {
                head.runs.context->set(head.runs.inputs[0], { 1, 2ULL * layout.width, 1 }, address(network.embedding));
            } else {
                feed(head, tokens);
            }
            run_on(*head.runs.context);
        }
        if (depth_head) {
            feed_grid(*depth_head, network.last_blocks.back(), tokens, h0, w0);
            run_on(*depth_head->context);
        }
        record_baseline(tokens, h0, w0);

        depth_cells = depth_head ? static_cast<size_t>(tokens - 1) * depth_upsample * depth_upsample : 0;
        resident = tokens;
        grid_h = h0;
        grid_w = w0;
        return tokens;
    }

    uint32_t record(std::span<const float> pixels, uint32_t width, uint32_t height)
    {
        static_cast<void>(checked_tokens(width, height));
        if (pixels.size() != 3ULL * width * height) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "DinoV2Model: {} values were given for an image of {} by {} that needs {}",
                pixels.size(), width, height, 3ULL * width * height);
        }
        trunk.set(network.image, { 1, 3, height, width }, pixels);
        return record(width, height);
    }

    uint32_t record_input_buffer(uint32_t width, uint32_t height)
    {
        static_cast<void>(checked_tokens(width, height));
        static_cast<void>(trunk.input_slot(network.image, { 1, 3, height, width }));
        return record(width, height);
    }

    void submit(uint32_t tokens) { run.submit(*last, tokens); }

    [[nodiscard]] std::vector<float> read_tokens()
    {
        return TensorKernels::transposed(trunk.read(network.tokens), layout.width, resident);
    }
};

void DinoV2Model::learn_baseline(uint32_t frames, uint32_t warmup, uint32_t reach)
{
    m_impl->run.refuse_outstanding();
    if (frames == 0 || reach > max_baseline_reach) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: a baseline averages at least 1 run and reaches at most {} patches, not {} and {}",
            max_baseline_reach, frames, reach);
    }
    m_impl->baseline = Baseline { .frames = frames, .warmup = warmup };
    m_impl->comparison = baseline_graph(reach, m_impl->layout.width);
    m_impl->comparison->runs.start(m_impl->recording);
    m_impl->comparison->runs.context->set(m_impl->comparison->step, BeginSum);
    m_impl->departed = 0;
}

void DinoV2Model::forget_baseline()
{
    m_impl->run.refuse_outstanding();
    m_impl->baseline.reset();
    m_impl->comparison.reset();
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
    return m_impl->departed > 0 ? m_impl->comparison->runs.context->read(m_impl->comparison->runs.result) : std::vector<float> {};
}

SharedSlot DinoV2Model::departure_buffer()
{
    if (!m_impl->comparison) {
        return {};
    }
    auto& comparison = m_impl->comparison->runs;
    return m_impl->slot_of(comparison, [&] { m_impl->feed_grid(comparison, m_impl->network.tokens, 2, 1, 1); });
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
    return m_impl->recording;
}

uint32_t DinoV2Model::width() const noexcept
{
    return m_impl->layout.width;
}

void DinoV2Model::attach_head(LabelVocabulary vocabulary, const Kakshya::TensorSet& weights)
{
    m_impl->run.refuse_outstanding();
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
    const auto& norm = m_impl->network.final_norm;
    Impl::Head head { .runs = vocabulary == LabelVocabulary::ImageNet1k
            ? class_head(packed, label_count(vocabulary), width())
            : segmentation_head(packed, label_count(vocabulary), width(), fit->scales, { m_impl->trunk.weight(norm[0]), m_impl->trunk.weight(norm[1]) }),
        .scales = fit->scales };
    head.runs.start(m_impl->recording);
    m_impl->heads[vocabulary_slot(vocabulary)] = std::move(head);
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
    m_impl->run.refuse_outstanding();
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
    m_impl->depth_head = depth_graph(pack(weights, depth_specs(fit->bins, width(), fit->prefix)), fit->bins, width(), min_depth, max_depth);
    m_impl->depth_head->start(m_impl->recording);
    m_impl->depth_cells = 0;
}

bool DinoV2Model::has_depth_head() const noexcept
{
    return m_impl->depth_head.has_value();
}

std::vector<float> DinoV2Model::process(std::span<const float> pixels, uint32_t width, uint32_t height)
{
    m_impl->run.refuse_outstanding();
    m_impl->record(pixels, width, height);
    return m_impl->read_tokens();
}

bool DinoV2Model::submit(std::span<const float> pixels, uint32_t width, uint32_t height)
{
    if (m_impl->run.busy()) {
        return false;
    }
    m_impl->submit(m_impl->record(pixels, width, height));
    return true;
}

bool DinoV2Model::ready() const
{
    return m_impl->run.ready();
}

std::optional<std::vector<float>> DinoV2Model::collect()
{
    const auto count = m_impl->run.take();
    if (!count) {
        return std::nullopt;
    }
    return m_impl->read_tokens();
}

bool DinoV2Model::submit_resident(uint64_t pixels, uint32_t width, uint32_t height)
{
    if (m_impl->run.busy()) {
        return false;
    }
    static_cast<void>(checked_tokens(width, height));
    m_impl->trunk.set(m_impl->network.image, { 1, 3, height, width }, pixels);
    m_impl->submit(m_impl->record(width, height));
    return true;
}

void DinoV2Model::hand_over_results(GpuDispatchRecorder& next)
{
    m_impl->run.refuse_outstanding();
    if (m_impl->resident == 0) {
        return;
    }
    m_impl->trunk.hand_over(m_impl->network.tokens, next);
    const auto hand_over = [&](const Attached& attached) {
        if (attached.context->slot(attached.result)) {
            attached.context->hand_over(attached.result, next);
        }
    };
    for (const auto& head : m_impl->heads) {
        if (head) {
            hand_over(head->runs);
        }
    }
    if (m_impl->depth_cells > 0) {
        hand_over(*m_impl->depth_head);
    }
    if (m_impl->departed > 0) {
        hand_over(m_impl->comparison->runs);
    }
}

bool DinoV2Model::submit_image(uint32_t width, uint32_t height)
{
    if (m_impl->run.busy()) {
        return false;
    }
    m_impl->submit(m_impl->record_input_buffer(width, height));
    return true;
}

std::optional<uint32_t> DinoV2Model::finish()
{
    const auto count = m_impl->run.take();
    if (!count) {
        return std::nullopt;
    }
    return static_cast<uint32_t>(*count);
}

SharedSlot DinoV2Model::input_buffer(uint32_t width, uint32_t height)
{
    static_cast<void>(checked_tokens(width, height));
    return m_impl->trunk.input_slot(m_impl->network.image, { 1, 3, height, width });
}

size_t DinoV2Model::record(uint32_t width, uint32_t height)
{
    return m_impl->record_input_buffer(width, height);
}

std::vector<float> DinoV2Model::depth()
{
    if (m_impl->depth_cells == 0) {
        error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: no image has been run with a depth head attached");
    }
    return m_impl->depth_head->context->read(m_impl->depth_head->result);
}

SharedSlot DinoV2Model::depth_buffer()
{
    if (!m_impl->depth_head) {
        return {};
    }
    auto& head = *m_impl->depth_head;
    return m_impl->slot_of(head, [&] { m_impl->feed_grid(head, m_impl->network.last_blocks.back(), 2, 1, 1); });
}

SharedSlot DinoV2Model::token_buffer()
{
    return m_impl->result_slot(m_impl->network.tokens);
}

std::vector<float> DinoV2Model::embedding()
{
    if (m_impl->resident == 0) {
        error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: no image has been run");
    }
    return m_impl->trunk.read(m_impl->network.embedding);
}

std::shared_ptr<Portal::Graphics::GpuBufferHandle> DinoV2Model::token_handle()
{
    return std::make_shared<Portal::Graphics::GpuBufferHandle>(token_buffer().handle());
}

std::vector<float> DinoV2Model::class_scores()
{
    if (!has_head(LabelVocabulary::ImageNet1k) || m_impl->resident == 0) {
        error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: the ImageNet1k head is not attached or no image has been run");
    }
    const auto& head = m_impl->heads[vocabulary_slot(LabelVocabulary::ImageNet1k)]->runs;
    return head.context->read(head.result);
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
    const auto& head = m_impl->heads[vocabulary_slot(vocabulary)]->runs;
    const auto rows = head.context->read(head.result);
    std::vector<float> out(classes * (tokens - 1));
    for (size_t k = 0; k < classes; ++k) {
        std::copy_n(rows.begin() + static_cast<std::ptrdiff_t>(k * tokens + 1), tokens - 1, out.begin() + static_cast<std::ptrdiff_t>(k * (tokens - 1)));
    }
    return out;
}

SharedSlot DinoV2Model::score_buffer(LabelVocabulary vocabulary)
{
    auto& head = m_impl->heads[vocabulary_slot(vocabulary)];
    if (!head) {
        return {};
    }
    return m_impl->slot_of(head->runs, [&] {
        if (vocabulary == LabelVocabulary::ImageNet1k) {
            head->runs.context->set(head->runs.inputs[0], { 1, 2ULL * width(), 1 }, m_impl->address(m_impl->network.embedding));
        } else {
            m_impl->feed(*head, 2);
        }
    });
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

InferenceGraph::Value DinoV2Model::add_embedding(InferenceGraph& graph, InferenceGraph::Value image, InferenceGraph::Value positions) const
{
    const auto& network = m_impl->network;
    const auto weight = graph.weight(m_impl->trunk.weight(network.patch[0]));
    const auto bias = graph.weight(m_impl->trunk.weight(network.patch[1]));
    return embed(graph, image, positions, { weight, bias }, graph.weight(m_impl->trunk.weight(network.class_token)), m_impl->layout.width);
}

InferenceGraph::Value DinoV2Model::add_blocks(InferenceGraph& graph, InferenceGraph::Value tokens, uint32_t first, uint32_t count) const
{
    const auto& layout = m_impl->layout;
    if (first > layout.blocks || count > layout.blocks - first) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "DinoV2Model: blocks {} to {} of {} cannot be run", first, first + count, layout.blocks);
    }
    const auto borrowed = [&](const TransformerBlock::Layer& layer) -> TransformerBlock::Layer {
        const auto weight = graph.weight(m_impl->trunk.weight(layer[0]));
        return { weight, graph.weight(m_impl->trunk.weight(layer[1])) };
    };
    for (uint32_t i = first; i < first + count; ++i) {
        const auto& own = m_impl->network.blocks[i];
        const TransformerBlock block { .norm_attention = borrowed(own.norm_attention), .query = borrowed(own.query), .key = borrowed(own.key),
            .value = borrowed(own.value), .output = borrowed(own.output), .norm_feed = borrowed(own.norm_feed), .expand = borrowed(own.expand),
            .reduce = borrowed(own.reduce) };
        tokens = add_transformer_block(graph, tokens, block, 0, layout.width, layout.heads, layout.width * k_expansion, k_norm_epsilon);
    }
    return tokens;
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
