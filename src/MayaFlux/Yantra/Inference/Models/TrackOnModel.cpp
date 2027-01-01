#include "TrackOnModel.hpp"

#include "DinoV2Model.hpp"
#include "ModelRun.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/InferenceExecutionContext.hpp"
#include "MayaFlux/Yantra/Executors/SharedSeries.hpp"
#include "MayaFlux/Yantra/Executors/TensorKernels/Stages.hpp"

namespace MayaFlux::Yantra {

namespace {

    using TensorKernels::Activation;
    using TensorKernels::NormAffine;
    using TensorKernels::TensorRequirement;

    constexpr uint32_t k_dim = 256;
    constexpr uint32_t k_heads = 4;
    constexpr uint32_t k_head_dim = k_dim / k_heads;
    constexpr uint32_t k_trunk_width = 384;
    constexpr uint32_t k_trunk_heads = 6;
    constexpr uint32_t k_trunk_blocks = 12;
    constexpr uint32_t k_interactions = 4;
    constexpr uint32_t k_blocks_each = k_trunk_blocks / k_interactions;
    constexpr uint32_t k_extractors = k_interactions + 2;
    constexpr uint32_t k_layers = 3;
    constexpr uint32_t k_points = 4;
    constexpr uint32_t k_rerank = 16;
    constexpr uint32_t k_train_memory = 24;
    constexpr uint32_t k_capacity = TrackOnModel::max_points + TrackOnModel::max_support_side * TrackOnModel::max_support_side;
    constexpr uint32_t k_slots = TrackOnModel::memory_frames + 1;
    constexpr uint32_t k_groups = 32;
    constexpr uint32_t k_ffn_width = 96;
    constexpr uint32_t k_stem = 64;
    constexpr float k_trunk_epsilon = 1.0e-6F;
    constexpr float k_epsilon = 1.0e-5F;
    constexpr float k_hidden_key = -1.0e30F;
    constexpr float k_offset_stride = 4.0F;

    constexpr uint32_t k_width = TrackOnModel::image_width;
    constexpr uint32_t k_height = TrackOnModel::image_height;
    constexpr uint32_t k_vit_width = (k_width / DinoV2Model::patch_size) * DinoV2Model::patch_size;
    constexpr uint32_t k_vit_height = (k_height / DinoV2Model::patch_size) * DinoV2Model::patch_size;
    constexpr uint32_t k_patch_columns = k_vit_width / DinoV2Model::patch_size;
    constexpr uint32_t k_patch_rows = k_vit_height / DinoV2Model::patch_size;
    constexpr uint32_t k_patches = k_patch_columns * k_patch_rows;
    constexpr uint32_t k_tokens = k_patches + 1;

    struct Plane {
        uint32_t w;
        uint32_t h;
        [[nodiscard]] constexpr uint32_t cells() const noexcept { return w * h; }
    };

    constexpr std::array<Plane, 4> k_planes { {
        { k_width / 4, k_height / 4 },
        { k_width / 8, k_height / 8 },
        { k_width / 16, k_height / 16 },
        { k_width / 32, k_height / 32 },
    } };
    constexpr uint32_t k_fine = k_planes[0].cells();
    constexpr uint32_t k_spatial = k_planes[1].cells() + k_planes[2].cells() + k_planes[3].cells();
    constexpr uint32_t k_scaled = k_fine + k_spatial;

    constexpr size_t plane_offset(uint32_t plane)
    {
        size_t offset = 0;
        for (uint32_t p = 0; p < plane && p < k_planes.size(); ++p) {
            offset += static_cast<size_t>(k_dim) * k_planes[p].cells();
        }
        return plane == k_planes.size() ? static_cast<size_t>(k_dim) * k_scaled : offset;
    }

    constexpr size_t k_feature_floats = static_cast<size_t>(k_dim) * (k_scaled + k_fine);

    struct DenseW {
        size_t weight {};
        size_t bias {};
        uint32_t in {};
        uint32_t out {};
    };

    struct NormW {
        size_t weight {};
        size_t bias {};
        uint32_t width {};
    };

    struct BatchW {
        size_t weight {};
        size_t bias {};
        size_t mean {};
        size_t variance {};
        uint32_t width {};
    };

    struct ConvW {
        size_t weight {};
        size_t bias {};
        uint32_t in {};
        uint32_t out {};
    };

    struct DeformW {
        DenseW offsets;
        DenseW logits;
        DenseW value;
        DenseW output;
        uint32_t heads {};
        uint32_t levels {};
    };

    struct AttentionW {
        size_t in_weight {};
        size_t in_bias {};
        DenseW out;
    };

    struct EncoderW {
        AttentionW attention;
        DenseW expand;
        DenseW reduce;
        NormW first;
        NormW second;
    };

    struct DeformLayerW {
        DeformW attention;
        DenseW expand;
        DenseW reduce;
        NormW first;
        NormW second;
    };

    struct InjectorW {
        size_t gamma {};
        NormW query;
        NormW feature;
        DeformW attention;
    };

    struct ExtractorW {
        NormW query;
        NormW feature;
        DeformW attention;
        DenseW first;
        ConvW depthwise;
        DenseW second;
        NormW norm;
    };

    /**
     * Every tensor of the checkpoint the graph reads, each as the position of its requirement.
     */
    struct Checkpoint {
        std::vector<TensorRequirement> need;

        size_t level_embed {};
        std::array<ConvW, 6> spm_conv;
        std::array<BatchW, 6> spm_norm;
        std::array<ConvW, 4> spm_out;
        std::array<InjectorW, k_interactions> injectors;
        std::array<ExtractorW, k_extractors> extractors;
        size_t up_weight {};
        size_t up_bias {};
        std::array<BatchW, 4> out_norm;
        std::array<DenseW, 4> projection;
        size_t position {};
        std::array<ConvW, 3> lateral;
        std::array<NormW, 3> lateral_norm;
        std::array<ConvW, 2> merge;
        NormW merge_norm;
        std::array<EncoderW, k_layers> feature;
        std::array<EncoderW, k_layers> self;
        std::array<EncoderW, k_layers> memory;
        DenseW projection1;
        DenseW projection2;
        DenseW correlation;
        std::array<DeformLayerW, k_layers> rerank;
        EncoderW fusion;
        DenseW fusion_layer;
        DenseW final_projection;
        std::array<DeformLayerW, k_layers> offset;
        NormW offset_norm;
        DenseW offset_out;
        DenseW visible_first;
        DenseW visible_second;
        size_t time {};

        size_t add(std::string name, std::vector<uint64_t> shape)
        {
            need.push_back({ std::move(name), std::move(shape) });
            return need.size() - 1;
        }

        DenseW dense(const std::string& name, uint32_t out, uint32_t in)
        {
            return { add(name + ".weight", { out, in }), add(name + ".bias", { out }), in, out };
        }

        NormW norm(const std::string& name, uint32_t width)
        {
            return { add(name + ".weight", { width }), add(name + ".bias", { width }), width };
        }

        BatchW batch(const std::string& name, uint32_t width)
        {
            return { add(name + ".weight", { width }), add(name + ".bias", { width }),
                add(name + ".running_mean", { width }), add(name + ".running_var", { width }), width };
        }

        ConvW conv(const std::string& name, uint32_t out, uint32_t in, uint32_t kernel, bool biased)
        {
            ConvW layer { .in = in, .out = out };
            layer.weight = add(name + ".weight", { out, in, kernel, kernel });
            if (biased) {
                layer.bias = add(name + ".bias", { out });
            }
            return layer;
        }

        DeformW deform(const std::string& name, uint32_t dim, uint32_t heads, uint32_t levels)
        {
            const uint32_t places = heads * levels * k_points;
            return { .offsets = dense(name + ".sampling_offsets", places * 2, dim),
                .logits = dense(name + ".attention_weights", places, dim),
                .value = dense(name + ".value_proj", dim, dim),
                .output = dense(name + ".output_proj", dim, dim),
                .heads = heads,
                .levels = levels };
        }

        EncoderW encoder(const std::string& name)
        {
            EncoderW layer;
            layer.attention.in_weight = add(name + ".mha.in_proj_weight", { 3ULL * k_dim, k_dim });
            layer.attention.in_bias = add(name + ".mha.in_proj_bias", { 3ULL * k_dim });
            layer.attention.out = dense(name + ".mha.out_proj", k_dim, k_dim);
            layer.expand = dense(name + ".linear1", 4 * k_dim, k_dim);
            layer.reduce = dense(name + ".linear2", k_dim, 4 * k_dim);
            layer.first = norm(name + ".norm1", k_dim);
            layer.second = norm(name + ".norm2", k_dim);
            return layer;
        }

        DeformLayerW deform_layer(const std::string& name)
        {
            DeformLayerW layer;
            layer.attention = deform(name + ".mha", k_dim, k_heads, 4);
            layer.expand = dense(name + ".linear1", 4 * k_dim, k_dim);
            layer.reduce = dense(name + ".linear2", k_dim, 4 * k_dim);
            layer.first = norm(name + ".norm1", k_dim);
            layer.second = norm(name + ".norm2", k_dim);
            return layer;
        }

        Checkpoint()
        {
            const std::string vit = "backbone.vit_encoder.";
            level_embed = add(vit + "level_embed", { 3, k_trunk_width });

            const std::array<std::string, 6> convs { "spm.stem.0", "spm.stem.3", "spm.stem.6", "spm.conv2.0", "spm.conv3.0", "spm.conv4.0" };
            const std::array<std::string, 6> norms { "spm.stem.1", "spm.stem.4", "spm.stem.7", "spm.conv2.1", "spm.conv3.1", "spm.conv4.1" };
            const std::array<std::pair<uint32_t, uint32_t>, 6> channels { {
                { k_stem, 3 },
                { k_stem, k_stem },
                { k_stem, k_stem },
                { 2 * k_stem, k_stem },
                { 4 * k_stem, 2 * k_stem },
                { 4 * k_stem, 4 * k_stem },
            } };
            for (size_t i = 0; i < convs.size(); ++i) {
                spm_conv[i] = conv(vit + convs[i], channels[i].first, channels[i].second, 3, false);
                spm_norm[i] = batch(vit + norms[i], channels[i].first);
            }
            const std::array<uint32_t, 4> widths { k_stem, 2 * k_stem, 4 * k_stem, 4 * k_stem };
            for (uint32_t i = 0; i < 4; ++i) {
                spm_out[i] = conv(std::format("{}spm.fc{}", vit, i + 1), k_trunk_width, widths[i], 1, true);
            }

            const auto extractor = [&](const std::string& name) {
                ExtractorW layer;
                layer.query = norm(name + ".query_norm", k_trunk_width);
                layer.feature = norm(name + ".feat_norm", k_trunk_width);
                layer.attention = deform(name + ".attn", k_trunk_width, k_trunk_heads, 1);
                layer.first = dense(name + ".ffn.fc1", k_ffn_width, k_trunk_width);
                layer.depthwise = conv(name + ".ffn.dwconv.dwconv", k_ffn_width, 1, 3, true);
                layer.second = dense(name + ".ffn.fc2", k_trunk_width, k_ffn_width);
                layer.norm = norm(name + ".ffn_norm", k_trunk_width);
                return layer;
            };
            for (uint32_t i = 0; i < k_interactions; ++i) {
                const std::string block = std::format("{}interactions.{}.", vit, i);
                injectors[i].gamma = add(block + "injector.gamma", { k_trunk_width });
                injectors[i].query = norm(block + "injector.query_norm", k_trunk_width);
                injectors[i].feature = norm(block + "injector.feat_norm", k_trunk_width);
                injectors[i].attention = deform(block + "injector.attn", k_trunk_width, k_trunk_heads, 3);
                extractors[i] = extractor(block + "extractor");
            }
            for (uint32_t i = k_interactions; i < k_extractors; ++i) {
                extractors[i] = extractor(std::format("{}interactions.{}.extra_extractors.{}", vit, k_interactions - 1, i - k_interactions));
            }

            up_weight = add(vit + "up.weight", { k_trunk_width, k_trunk_width, 2, 2 });
            up_bias = add(vit + "up.bias", { k_trunk_width });
            for (uint32_t i = 0; i < 4; ++i) {
                out_norm[i] = batch(std::format("{}norm{}", vit, i + 1), k_trunk_width);
                projection[i] = dense(std::format("backbone.projections.{}.0", i), k_dim, k_trunk_width);
            }
            position = add("backbone.pos_embedding", { 1, k_dim, k_planes[0].h, k_planes[0].w });

            const std::array<std::string, 3> laterals { "fpn.lateral32", "fpn.lateral16", "fpn.lateral8" };
            for (size_t i = 0; i < laterals.size(); ++i) {
                lateral[i] = conv(laterals[i] + ".0", k_dim, k_dim, 1, true);
                lateral_norm[i] = norm(laterals[i] + ".1", k_dim);
            }
            merge[0] = conv("fpn.output.0", k_dim, k_dim, 3, true);
            merge_norm = norm("fpn.output.1", k_dim);
            merge[1] = conv("fpn.output.3", k_dim, k_dim, 3, true);

            for (uint32_t i = 0; i < k_layers; ++i) {
                feature[i] = encoder(std::format("feature_attention.{}", i));
                self[i] = encoder(std::format("query_attention.{}", i));
                memory[i] = encoder(std::format("memory_attention.{}", i));
                rerank[i] = deform_layer(std::format("reranking_head.local_decoder.{}", i));
                offset[i] = deform_layer(std::format("prediction_head.offset_transformer.{}", i));
            }
            projection1 = dense("projection1", k_dim, k_dim);
            projection2 = dense("projection2", k_dim, k_dim);
            correlation.in = 4;
            correlation.out = 1;
            correlation.weight = add("ms_corr_proj.weight", { 1, 4, 1, 1 });
            correlation.bias = add("ms_corr_proj.bias", { 1 });
            fusion = encoder("reranking_head.fusion");
            fusion_layer = dense("reranking_head.fusion_layer", k_dim, 2 * k_dim);
            final_projection = dense("reranking_head.final_projection_layer", k_dim, 2 * k_dim);
            offset_norm = norm("prediction_head.offset_layer.0", k_dim);
            offset_out = dense("prediction_head.offset_layer.1", 2, k_dim);
            visible_first = dense("prediction_head.vis_layer.0", k_dim, k_dim);
            visible_second = dense("prediction_head.vis_layer.2", 1, k_dim);
            time = add("t_embedding", { 1, k_train_memory + 1, k_dim });
        }
    };

    /** The centre of every cell of some planes, x then y, normalised. */
    std::vector<float> centres(std::span<const Plane> planes)
    {
        std::vector<float> out;
        for (const Plane plane : planes) {
            for (uint32_t y = 0; y < plane.h; ++y) {
                for (uint32_t x = 0; x < plane.w; ++x) {
                    out.push_back((static_cast<float>(x) + 0.5F) / static_cast<float>(plane.w));
                    out.push_back((static_cast<float>(y) + 0.5F) / static_cast<float>(plane.h));
                }
            }
        }
        return out;
    }

    /**
     * One axis of the bilinear shrinking of the stride 4 positions by a whole factor: without aligned
     * corners the source of output i is factor * i + (factor - 1) / 2, halfway between two cells.
     */
    std::vector<float> shrunk(std::span<const float> fine, uint32_t factor)
    {
        const uint32_t w = k_planes[0].w / factor;
        const uint32_t h = k_planes[0].h / factor;
        std::vector<float> out(static_cast<size_t>(k_dim) * w * h);
        const uint32_t low = (factor - 1) / 2;
        for (uint32_t c = 0; c < k_dim; ++c) {
            const float* plane = fine.data() + static_cast<size_t>(c) * k_fine;
            for (uint32_t y = 0; y < h; ++y) {
                for (uint32_t x = 0; x < w; ++x) {
                    const uint32_t sx = x * factor + low;
                    const uint32_t sy = y * factor + low;
                    const float* row = plane + static_cast<size_t>(sy) * k_planes[0].w + sx;
                    out[(static_cast<size_t>(c) * h + y) * w + x] = 0.25F * (row[0] + row[1] + row[k_planes[0].w] + row[k_planes[0].w + 1]);
                }
            }
        }
        return out;
    }


    /** The checkpoint's weights on the host as the graphs take them: normalisations and embeddings folded into the layers beside them. */
    struct HostWeights {
        Checkpoint need;
        std::vector<float> values;
        std::vector<size_t> offsets;
        /** The transposed convolution as the dense layer that a pixel shuffle follows: its weights and its bias. */
        std::vector<size_t> folded;
        std::vector<float> time_table;
        std::vector<float> positions;

        explicit HostWeights(const Kakshya::TensorSet& weights)
        {
            constexpr uint32_t memory_frames = TrackOnModel::memory_frames;
            auto packed = TensorKernels::pack_weights(weights, need.need);
            if (!packed) {
                error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                    std::source_location::current(), "TrackOnModel: {}", packed.error());
            }
            values = std::move(packed->values);
            offsets = std::move(packed->offsets);
            const auto at = [&](size_t requirement) { return values.data() + offsets[requirement]; };
            const auto append = [&](size_t count) {
                offsets.push_back(values.size());
                values.resize(values.size() + count, 0.0F);
                return offsets.size() - 1;
            };

            for (size_t i = 0; i < need.spm_conv.size(); ++i) {
                auto& layer = need.spm_conv[i];
                const auto& norm = need.spm_norm[i];
                layer.bias = append(layer.out);
                const size_t count = static_cast<size_t>(layer.out) * layer.in * 9;
                TensorKernels::fold_batch_norm({ at(layer.weight), count }, { at(layer.bias), layer.out },
                    { at(norm.weight), norm.width }, { at(norm.bias), norm.width },
                    { at(norm.mean), norm.width }, { at(norm.variance), norm.width });
            }

            for (size_t level = 0; level < 3; ++level) {
                float* bias = at(need.spm_out[level + 1].bias);
                const float* embed = at(need.level_embed) + level * k_trunk_width;
                for (uint32_t c = 0; c < k_trunk_width; ++c) {
                    bias[c] += embed[c];
                }
            }

            for (uint32_t i = 0; i < 4; ++i) {
                const auto& norm = need.out_norm[i];
                const auto& layer = need.projection[i];
                std::vector<double> scale(k_trunk_width);
                std::vector<double> shift(k_trunk_width);
                for (uint32_t c = 0; c < k_trunk_width; ++c) {
                    scale[c] = at(norm.weight)[c] / std::sqrt(static_cast<double>(at(norm.variance)[c]) + k_epsilon);
                    shift[c] = at(norm.bias)[c] - at(norm.mean)[c] * scale[c];
                }
                for (uint32_t o = 0; o < k_dim; ++o) {
                    double bias = at(layer.bias)[o];
                    float* row = at(layer.weight) + static_cast<size_t>(o) * k_trunk_width;
                    for (uint32_t c = 0; c < k_trunk_width; ++c) {
                        bias += static_cast<double>(row[c]) * shift[c];
                        row[c] = static_cast<float>(row[c] * scale[c]);
                    }
                    at(layer.bias)[o] = static_cast<float>(bias);
                }
            }

            const size_t up_out = 4ULL * k_trunk_width;
            folded.push_back(append(up_out * k_trunk_width));
            folded.push_back(append(up_out));
            for (uint32_t in = 0; in < k_trunk_width; ++in) {
                for (uint32_t out = 0; out < k_trunk_width; ++out) {
                    for (uint32_t k = 0; k < 4; ++k) {
                        at(folded[0])[(static_cast<size_t>(out) * 4 + k) * k_trunk_width + in]
                            = at(need.up_weight)[(static_cast<size_t>(in) * k_trunk_width + out) * 4 + k];
                    }
                }
            }
            for (uint32_t out = 0; out < k_trunk_width; ++out) {
                for (uint32_t k = 0; k < 4; ++k) {
                    at(folded[1])[static_cast<size_t>(out) * 4 + k] = at(need.up_bias)[out];
                }
            }

            const float* embedding = at(need.time);
            time_table.assign(static_cast<size_t>(k_slots) * k_dim, 0.0F);
            for (uint32_t i = 0; i < memory_frames; ++i) {
                const double source = static_cast<double>(i) * (k_train_memory - 1) / (memory_frames - 1);
                const auto low = static_cast<uint32_t>(source);
                const uint32_t high = std::min(low + 1, k_train_memory - 1);
                const double t = source - low;
                for (uint32_t c = 0; c < k_dim; ++c) {
                    time_table[static_cast<size_t>(i) * k_dim + c] = static_cast<float>(
                        (1.0 - t) * embedding[static_cast<size_t>(low) * k_dim + c] + t * embedding[static_cast<size_t>(high) * k_dim + c]);
                }
            }
            std::copy_n(embedding + static_cast<size_t>(k_train_memory) * k_dim, k_dim,
                time_table.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(memory_frames) * k_dim));

            positions.assign(at(need.position), at(need.position) + static_cast<size_t>(k_dim) * k_fine);
        }
    };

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

    /** The layers the three graphs are made of. A value of tokens, cells or points is [channels, count]. */
    class Layers {
    public:
        using Value = InferenceGraph::Value;
        using Weight = InferenceGraph::Weight;

        Layers(InferenceGraph& to, const HostWeights& from)
            : graph(to)
            , host(from)
        {
        }

        InferenceGraph& graph;
        const HostWeights& host;

        Weight weight(size_t requirement, std::vector<uint64_t> shape)
        {
            return constant({ host.values.data() + host.offsets[requirement], TensorKernels::detail::element_count(shape) }, shape);
        }

        Weight constant(std::span<const float> values, std::vector<uint64_t> shape)
        {
            return graph.weight(*Kakshya::TensorData::from_values<float>(values, std::move(shape)));
        }

        std::vector<Weight> pair(size_t first, std::vector<uint64_t> shape, size_t second)
        {
            const Weight made = weight(first, shape);
            return { made, weight(second, { shape.front() }) };
        }

        Value reshape(Value from, std::vector<uint64_t> shape) { return graph.add(TensorKernels::Reshape { std::move(shape) }, { from }); }

        Value linear(const DenseW& layer, Value from, Activation activation = Activation::None)
        {
            return graph.add(TensorKernels::Linear { .in = layer.in, .out = layer.out, .activation = activation }, { from },
                pair(layer.weight, { layer.out, layer.in }, layer.bias));
        }

        Value linear(const ConvW& layer, Value from) { return linear(DenseW { layer.weight, layer.bias, layer.in, layer.out }, from); }

        Value add(Value a, Value b) { return graph.add(TensorKernels::Add {}, { a, b }); }

        Value join(uint32_t axis, std::vector<Value> values) { return graph.add(TensorKernels::Concat { .axis = axis }, std::move(values)); }

        Value columns(Value from, uint32_t first, uint32_t count)
        {
            return graph.add(TensorKernels::Slice { .axis = 1, .first = first, .count = count }, { from });
        }

        Value norm(const NormW& layer, Value from, float epsilon)
        {
            return graph.add(TensorKernels::Normalize { .axis = 0, .epsilon = epsilon }, { from }, pair(layer.weight, { layer.width }, layer.bias));
        }

        /** One factor for each of the channels of [channels, count], and a shift where there is one. */
        Value scale_channels(Value from, uint32_t channels, std::vector<Weight> weights, Activation activation = Activation::None)
        {
            return graph.add(TensorKernels::GroupedConv1d { .c_in = channels, .c_out = channels, .kernel = 1, .groups = channels, .activation = activation },
                { reshape(from, { 1, channels, 0 }) }, std::move(weights));
        }

        /** Group normalisation of 256 channels over cells, the affine and a ReLU. */
        Value group_norm(const NormW& layer, Value from)
        {
            const Value centred = graph.add(TensorKernels::Normalize { .axis = 1, .epsilon = k_epsilon, .affine = NormAffine::None }, { reshape(from, { k_groups, 0 }) });
            const Weight factors = weight(layer.weight, { k_dim, 1, 1 });
            return reshape(scale_channels(centred, k_dim, { factors, weight(layer.bias, { k_dim }) }, Activation::Relu), { k_dim, 0 });
        }

        /** The deformable attention of any number of queries over value planes, through its four projections. */
        Value deform(const DeformW& layer, Value query, Value value, Value reference, std::span<const Plane> planes)
        {
            TensorKernels::DeformAttention shape { .heads = layer.heads, .dim = layer.value.out / layer.heads, .points = k_points, .levels = static_cast<uint32_t>(planes.size()) };
            for (size_t level = 0; level < planes.size(); ++level) {
                shape.widths[level] = planes[level].w;
                shape.heights[level] = planes[level].h;
            }
            const Value projected = linear(layer.value, value);
            const Value offsets = linear(layer.offsets, query);
            const Value logits = linear(layer.logits, query);
            const Value sampled = graph.add(InferenceGraph::Custom {
                                                .shape = [shape](Specs inputs) -> Shaped { return floats_of({ static_cast<uint64_t>(shape.heads) * shape.dim, inputs[1].shape[1] }); },
                                                .stages = [shape](const InferenceGraph::CustomCall& call) {
                                                    auto sized = shape;
                                                    sized.queries = extent_of(call.inputs[1], 1);
                                                    const auto& at = call.input_addresses;
                                                    return std::vector { TensorKernels::deform_attention_stage(sized, at[0], at[1], at[2], at[3], call.result_address) };
                                                },
                                            },
                { projected, offsets, logits, reference });
            return linear(layer.output, sampled);
        }

        /** Each group of queries sees its own run of keys, and mask is added to the scores of each key. */
        struct Runs {
            uint32_t keys {};
            uint32_t group {};
            std::optional<Value> mask;
        };

        /**
         * Multi-head attention of queries over keys followed by a feed-forward layer, both added to target and
         * normalised after. Every query sees every key unless runs says otherwise.
         */
        Value encoder(const EncoderW& layer, Value target, Value query, Value key, Value value, const std::optional<Runs>& runs = std::nullopt)
        {
            const Weight all = weight(layer.attention.in_weight, { 3ULL * k_dim, k_dim });
            const Weight all_bias = weight(layer.attention.in_bias, { 3ULL * k_dim });
            const auto part = [&](uint32_t which, Value from) {
                const Weight of = graph.part(all, static_cast<size_t>(which) * k_dim * k_dim, { k_dim, k_dim });
                return graph.add(TensorKernels::Linear { .in = k_dim, .out = k_dim }, { from }, { of, graph.part(all_bias, static_cast<size_t>(which) * k_dim, { k_dim }) });
            };
            const Value q = part(0, query);
            const Value k = part(1, key);
            const Value v = part(2, value);
            const Value scores = runs ? grouped_scores(*runs, q, k) : graph.add(TensorKernels::AttentionScores { .heads = k_heads }, { q, k });
            const Value weights = graph.add(TensorKernels::Softmax { .axis = 2 }, { scores });
            const Value mixed = runs ? grouped_mix(*runs, weights, v) : graph.add(TensorKernels::AttentionMix {}, { weights, v });
            return feed(layer.expand, layer.reduce, layer.second,
                norm(layer.first, add(target, linear(layer.attention.out, mixed)), k_epsilon));
        }

        Value feed(const DenseW& expand, const DenseW& reduce, const NormW& last, Value from)
        {
            return norm(last, add(from, linear(reduce, linear(expand, from, Activation::Relu))), k_epsilon);
        }

        Value deform_layer(const DeformLayerW& layer, Value target, Value value, Value reference)
        {
            const Value read = add(deform(layer.attention, target, value, reference, k_planes), target);
            return feed(layer.expand, layer.reduce, layer.second, norm(layer.first, add(target, read), k_epsilon));
        }

        /** Every column of [256, count] as often in a row as there are candidates. */
        Value spread(Value from)
        {
            return graph.add(InferenceGraph::Custom {
                                 .shape = [](Specs inputs) -> Shaped { return floats_of({ k_dim, inputs[0].shape[1] * k_rerank }); },
                                 .stages = [](const InferenceGraph::CustomCall& call) {
                                     const uint32_t count = extent_of(call.inputs[0], 1);
                                     return std::vector { TensorKernels::columns_stage(
                                         { .rows = k_dim, .count = count * k_rerank, .src_columns = count, .dst_columns = count * k_rerank, .repeat = k_rerank },
                                         call.input_addresses[0], call.result_address) };
                                 },
                             },
                { from });
        }

        /** The places of the largest cells of each map of [maps, cells of stride 4], [maps * keep, 2]. */
        Value top_points(Value maps, uint32_t keep)
        {
            return graph.add(InferenceGraph::Custom {
                                 .shape = [keep](Specs inputs) -> Shaped { return floats_of({ inputs[0].shape[0] * keep, 2 }); },
                                 .stages = [keep](const InferenceGraph::CustomCall& call) {
                                     return std::vector { TensorKernels::top_points_stage(extent_of(call.inputs[0], 0), k_planes[0].h, k_planes[0].w, keep,
                                         call.input_addresses[0], call.result_address) };
                                 },
                             },
                { maps });
        }

    private:
        Value grouped_scores(const Runs& runs, Value q, Value k)
        {
            std::vector<Value> from { q, k };
            if (runs.mask) {
                from.push_back(*runs.mask);
            }
            return graph.add(InferenceGraph::Custom {
                                 .shape = [keys = runs.keys](Specs inputs) -> Shaped { return floats_of({ k_heads, inputs[0].shape[1], keys }); },
                                 .stages = [keys = runs.keys, group = runs.group](const InferenceGraph::CustomCall& call) {
                                     const auto& at = call.input_addresses;
                                     return std::vector { TensorKernels::attention_scores_stage(at[0], at[1], call.result_address, k_heads, k_head_dim,
                                         extent_of(call.inputs[0], 1), 1.0F / std::sqrt(static_cast<float>(k_head_dim)), keys, group, at.size() > 2 ? at[2] : 0) };
                                 },
                             },
                std::move(from));
        }

        Value grouped_mix(const Runs& runs, Value weights, Value v)
        {
            return graph.add(InferenceGraph::Custom {
                                 .shape = [](Specs inputs) -> Shaped { return floats_of({ k_dim, inputs[0].shape[1] }); },
                                 .stages = [keys = runs.keys, group = runs.group](const InferenceGraph::CustomCall& call) {
                                     return std::vector { TensorKernels::attention_mix_stage(call.input_addresses[0], call.input_addresses[1], call.result_address,
                                         k_heads, k_head_dim, extent_of(call.inputs[0], 1), keys, group) };
                                 },
                             },
                { weights, v });
        }
    };

    /** The backbone with its adapter and the feature pyramid: a frame to its five feature planes, one after another. */
    class FeatureGraph {
    public:
        using Value = InferenceGraph::Value;

        InferenceGraph graph;
        Value image;
        Value planes;

        FeatureGraph(const DinoV2Model& trunk, const HostWeights& host)
            : m_need(host.need)
        {
            Layers on(graph, host);
            image = graph.input(floats_of({ 1, 3, k_height, k_width }));
            const auto described = describe(on, trunk);
            std::vector<Value> flat;
            for (const Value plane : described) {
                flat.push_back(on.reshape(plane, { 0 }));
            }
            flat.push_back(on.reshape(merge(on, described), { 0 }));
            planes = on.join(0, flat);
            graph.keep(planes);
        }

    private:
        const Checkpoint& m_need;

        /** One convolution of the spatial prior, with its batch normalisation folded in, and a ReLU. */
        Value prior(Layers& on, size_t index, Value from, uint32_t stride)
        {
            const auto& layer = m_need.spm_conv[index];
            return graph.add(TensorKernels::Conv2d { .c_in = layer.in, .c_out = layer.out, .kernel_h = 3, .kernel_w = 3, .stride = stride, .pad = 1, .activation = Activation::Relu },
                { from }, on.pair(layer.weight, { layer.out, layer.in, 3, 3 }, layer.bias));
        }

        /** One extractor: the spatial features read the backbone's patches, then a feed-forward with a depthwise convolution. */
        Value extract(Layers& on, const ExtractorW& layer, Value spatial, Value patches, Value reference)
        {
            const std::array<Plane, 1> grid { { { k_patch_columns, k_patch_rows } } };
            const Value query = on.norm(layer.query, spatial, k_trunk_epsilon);
            const Value value = on.norm(layer.feature, patches, k_trunk_epsilon);
            const Value read = on.add(on.deform(layer.attention, query, value, reference, grid), query);
            const Value seen = on.add(spatial, read);

            const Value narrow = on.linear(layer.first, on.norm(layer.norm, seen, k_trunk_epsilon));
            std::vector<Value> convolved;
            uint32_t start = 0;
            for (size_t p = 1; p < k_planes.size(); ++p) {
                const Plane plane = k_planes[p];
                const Value part = on.reshape(on.columns(narrow, start, plane.cells()), { 1, k_ffn_width, plane.h, plane.w });
                const Value done = graph.add(
                    TensorKernels::Conv2d { .c_in = k_ffn_width, .c_out = k_ffn_width, .kernel_h = 3, .kernel_w = 3, .groups = k_ffn_width, .pad = 1, .activation = Activation::Gelu },
                    { part }, on.pair(layer.depthwise.weight, { k_ffn_width, 1, 3, 3 }, layer.depthwise.bias));
                convolved.push_back(on.reshape(done, { k_ffn_width, 0 }));
                start += plane.cells();
            }
            return on.add(seen, on.linear(layer.second, on.join(1, convolved)));
        }

        std::array<Value, 4> describe(Layers& on, const DinoV2Model& trunk)
        {
            Value prior_map = prior(on, 2, prior(on, 1, prior(on, 0, image, 2), 1), 1);
            prior_map = graph.add(TensorKernels::MaxPool { .kernel = 3, .stride = 2, .pad = 1 }, { prior_map });
            const Value eighth = prior(on, 3, prior_map, 2);
            const Value sixteenth = prior(on, 4, eighth, 2);
            const std::array<Value, 4> maps { prior_map, eighth, sixteenth, prior(on, 5, sixteenth, 2) };
            const auto flattened = [&](size_t level) { return on.linear(m_need.spm_out[level], on.reshape(maps[level], { m_need.spm_out[level].in, 0 })); };
            const Value fine = flattened(0);
            Value spatial = on.join(1, { flattened(1), flattened(2), flattened(3) });

            const Value small = graph.add(TensorKernels::Resize { .height = k_vit_height, .width = k_vit_width }, { image });
            const Value places = graph.add(TensorKernels::Constant {}, {}, { on.constant(trunk.positions(k_vit_width, k_vit_height, 0.0), { k_trunk_width, k_tokens }) });
            Value hidden = trunk.add_embedding(graph, small, places);

            const std::array<Plane, 3> coarse { { k_planes[1], k_planes[2], k_planes[3] } };
            const std::array<Plane, 1> grid { { { k_patch_columns, k_patch_rows } } };
            const Value patch_centres = graph.add(TensorKernels::Constant {}, {}, { on.constant(centres(grid), { k_patches, 2 }) });
            const Value spatial_centres = graph.add(TensorKernels::Constant {}, {}, { on.constant(centres(coarse), { k_spatial, 2 }) });
            const auto patches_of = [&](Value tokens) { return on.columns(tokens, 1, k_patches); };
            for (uint32_t i = 0; i < k_interactions; ++i) {
                const auto& layer = m_need.injectors[i];
                const Value patches = patches_of(hidden);
                const Value query = on.norm(layer.query, patches, k_trunk_epsilon);
                const Value value = on.norm(layer.feature, spatial, k_trunk_epsilon);
                const Value attended = on.add(on.deform(layer.attention, query, value, patch_centres, coarse), query);
                const Value gated = on.scale_channels(attended, k_trunk_width, { on.weight(layer.gamma, { k_trunk_width, 1, 1 }) });
                const Value fed = on.add(patches, on.reshape(gated, { k_trunk_width, 0 }));
                hidden = trunk.add_blocks(graph, on.join(1, { on.columns(hidden, 0, 1), fed }), i * k_blocks_each, k_blocks_each);
                spatial = extract(on, m_need.extractors[i], spatial, patches_of(hidden), spatial_centres);
            }
            for (uint32_t i = k_interactions; i < k_extractors; ++i) {
                spatial = extract(on, m_need.extractors[i], spatial, patches_of(hidden), spatial_centres);
            }

            std::array<Value, 4> found {};
            uint32_t start = 0;
            for (size_t p = 1; p < k_planes.size(); ++p) {
                found[p] = on.columns(spatial, start, k_planes[p].cells());
                start += k_planes[p].cells();
            }
            const std::array<std::span<const float>, 2> up {
                std::span(host_at(on, 0), static_cast<size_t>(4 * k_trunk_width) * k_trunk_width), std::span(host_at(on, 1), 4ULL * k_trunk_width)
            };
            const auto up_weight = on.constant(up[0], { 4 * k_trunk_width, k_trunk_width });
            const Value wide = graph.add(TensorKernels::Linear { .in = k_trunk_width, .out = 4 * k_trunk_width }, { found[1] }, { up_weight, on.constant(up[1], { 4 * k_trunk_width }) });
            const Value shuffled = graph.add(TensorKernels::PixelShuffle { .factor = 2 }, { on.reshape(wide, { 4 * k_trunk_width, k_planes[1].h, k_planes[1].w }) });
            found[0] = on.add(on.reshape(shuffled, { k_trunk_width, 0 }), fine);

            for (uint32_t p = 0; p < found.size(); ++p) {
                const auto position = p == 0 ? on.host.positions : shrunk(on.host.positions, 1U << p);
                found[p] = on.add(on.linear(m_need.projection[p], found[p]),
                    graph.add(TensorKernels::Constant {}, {}, { on.constant(position, { k_dim, k_planes[p].cells() }) }));
            }
            return found;
        }

        static const float* host_at(const Layers& on, size_t folded) { return on.host.values.data() + on.host.offsets[on.host.folded[folded]]; }

        /** The feature pyramid: the coarser planes added into the finest from the top down, then two convolutions. */
        Value merge(Layers& on, const std::array<Value, 4>& found)
        {
            const auto enlarged = [&](Value from, Plane to) {
                const Plane own { to.w / 2, to.h / 2 };
                return on.reshape(graph.add(TensorKernels::Resize { .height = to.h, .width = to.w, .nearest = true }, { on.reshape(from, { k_dim, own.h, own.w }) }), { k_dim, 0 });
            };
            Value above {};
            for (size_t i = 0; i < m_need.lateral.size(); ++i) {
                const size_t plane = 3 - i;
                const Value own = on.group_norm(m_need.lateral_norm[i], on.linear(m_need.lateral[i], found[plane]));
                above = i == 0 ? own : on.add(enlarged(above, k_planes[plane]), own);
            }
            const auto convolve = [&](const ConvW& layer, Value from) {
                const Value out = graph.add(TensorKernels::Conv2d { .c_in = k_dim, .c_out = k_dim, .kernel_h = 3, .kernel_w = 3, .pad = 1 },
                    { on.reshape(from, { 1, k_dim, k_planes[0].h, k_planes[0].w }) }, on.pair(layer.weight, { k_dim, k_dim, 3, 3 }, layer.bias));
                return on.reshape(out, { k_dim, 0 });
            };
            const Value top = on.add(enlarged(above, k_planes[0]), found[0]);
            return convolve(m_need.merge[1], on.group_norm(m_need.merge_norm, convolve(m_need.merge[0], top)));
        }
    };

    /** What points looked like in the frame they joined, one column for each there is room for. */
    struct JoinGraph {
        InferenceGraph graph;
        InferenceGraph::Value plane;
        InferenceGraph::Value points;
        InferenceGraph::Value starts;
        /** The column of the first point that joins. */
        std::shared_ptr<uint32_t> first = std::make_shared<uint32_t>(0);

        JoinGraph()
        {
            plane = graph.input(floats_of({ k_dim, k_planes[0].h, k_planes[0].w }));
            points = graph.input(floats_of({ 0, 2 }));
            const auto sampled = graph.add(InferenceGraph::Custom {
                                               .shape = [](Specs inputs) -> Shaped { return floats_of({ k_dim, inputs[1].shape[0] }); },
                                               .stages = [](const InferenceGraph::CustomCall& call) {
                                                   return std::vector { TensorKernels::sample_points_stage(k_dim, k_planes[0].h, k_planes[0].w, extent_of(call.inputs[1], 0),
                                                       call.input_addresses[0], call.input_addresses[1], call.result_address) };
                                               },
                                           },
                { plane, points });
            starts = graph.add(InferenceGraph::Custom {
                                   .shape = [](Specs) -> Shaped { return floats_of({ k_dim, k_capacity }); },
                                   .stages = [first = first](const InferenceGraph::CustomCall& call) {
                                       const uint32_t count = extent_of(call.inputs[0], 1);
                                       constexpr uint32_t all = k_dim * k_capacity;
                                       return std::vector {
                                           TensorKernels::columns_stage({ .rows = k_dim, .count = count, .src_columns = count, .dst_columns = k_capacity, .dst_offset = *first },
                                               call.input_addresses[0], call.state_addresses[0]),
                                           TensorKernels::map_stage(call.state_addresses[0], call.result_address, 1, all, all, all),
                                       };
                                   },
                               },
                { sampled }, {}, { graph.state({ k_dim, k_capacity }) });
            graph.keep(starts);
        }
    };

    /** The decoder, re-ranking and prediction for any number of points, and the memory of what each looked like. */
    class FollowGraph {
    public:
        using Value = InferenceGraph::Value;

        InferenceGraph graph;
        /** The five feature planes, [256, cells]. */
        std::array<Value, TrackOnModel::feature_planes> planes {};
        Value starts;
        /** [points, slots], what is added to the score of each slot. */
        Value mask;
        /** [256, 1, slots]. */
        Value times;
        Value places;
        Value offsets;
        Value visible;
        /** The slot this frame is written to. */
        std::shared_ptr<uint32_t> slot = std::make_shared<uint32_t>(0);

        explicit FollowGraph(const HostWeights& host)
        {
            const auto& need = host.need;
            Layers on(graph, host);
            for (uint32_t p = 0; p < planes.size(); ++p) {
                planes[p] = graph.input(floats_of({ k_dim, k_planes[p < k_planes.size() ? p : 0].cells() }));
            }
            starts = graph.input(floats_of({ k_dim, k_capacity }));
            mask = graph.input(floats_of({ 0, k_slots }));
            times = graph.input(floats_of({ k_dim, 1, k_slots }));
            const auto memory = graph.state({ k_dim, static_cast<uint64_t>(k_capacity) * k_slots });

            Value query = graph.add(TensorKernels::Slice { .axis = 1, .like = 0 }, { starts, mask });
            Value held = recall(memory);
            for (uint32_t i = 0; i < k_layers; ++i) {
                query = on.encoder(need.feature[i], query, query, planes[4], planes[4]);
                query = on.encoder(need.self[i], query, query, query, query);
                held = with_latest(held, query);
                const Value timed = graph.add(TensorKernels::Combine { .op = TensorKernels::Arithmetic::Add }, { on.reshape(held, { k_dim, 0, k_slots }), times });
                const Value keyed = on.reshape(timed, { k_dim, 0 });
                held = on.encoder(need.memory[i], held, keyed, keyed, held, Layers::Runs { .keys = k_slots, .group = k_slots, .mask = mask });
                query = on.reshape(graph.add(TensorKernels::Slice { .axis = 2, .first = TrackOnModel::memory_frames, .count = 1 }, { on.reshape(held, { k_dim, 0, k_slots }) }), { k_dim, 0 });
            }

            const Value decoded = on.linear(need.projection1, query);
            const Value scales = on.join(1, { planes[0], planes[1], planes[2], planes[3] });
            const Value candidates = on.top_points(correlate(on, need, decoded), k_rerank);
            const Value repeated = on.spread(decoded);
            Value local = repeated;
            for (const auto& layer : need.rerank) {
                local = on.deform_layer(layer, local, scales, candidates);
            }
            const Value fused = on.linear(need.fusion_layer, on.join(0, { local, repeated }));
            const Value chosen = on.encoder(need.fusion, decoded, decoded, fused, fused, Layers::Runs { .keys = k_rerank, .group = 1, .mask = std::nullopt });
            const Value answer = on.linear(need.projection2, on.linear(need.final_projection, on.join(0, { chosen, decoded })));

            places = on.top_points(correlate(on, need, answer), 1);
            Value shifting = answer;
            for (const auto& layer : need.offset) {
                shifting = on.deform_layer(layer, shifting, scales, places);
            }
            offsets = on.linear(need.offset_out, on.norm(need.offset_norm, shifting, k_epsilon));
            visible = on.linear(need.visible_second, on.linear(need.visible_first, answer, Activation::Relu));
            remember(answer, memory);
            graph.output(places);
            graph.output(offsets);
            graph.output(visible);
        }

    private:
        /** The memory of the points tracked, [256, points * slots], each point's slots together. */
        Value recall(InferenceGraph::State memory)
        {
            return graph.add(InferenceGraph::Custom {
                                 .shape = [](Specs inputs) -> Shaped { return floats_of({ k_dim, inputs[0].shape[0] * k_slots }); },
                                 .stages = [](const InferenceGraph::CustomCall& call) {
                                     const uint32_t count = extent_of(call.inputs[0], 0) * k_slots;
                                     return std::vector { TensorKernels::map_stage(call.state_addresses[0], call.result_address, k_dim, count, k_capacity * k_slots, count) };
                                 },
                             },
                { mask }, {}, { memory });
        }

        /** The memory with each point's query in its last slot. */
        Value with_latest(Value held, Value query)
        {
            return graph.add(InferenceGraph::Custom {
                                 .shape = [](Specs inputs) -> Shaped { return inputs[0]; },
                                 .stages = [](const InferenceGraph::CustomCall& call) {
                                     const uint32_t count = extent_of(call.inputs[1], 1);
                                     const uint32_t all = count * k_slots;
                                     return std::vector {
                                         TensorKernels::map_stage(call.input_addresses[0], call.result_address, k_dim, all, all, all),
                                         TensorKernels::columns_stage({ .rows = k_dim, .count = count, .src_columns = count, .dst_columns = all,
                                                                          .dst_offset = TrackOnModel::memory_frames, .dst_step = k_slots },
                                             call.input_addresses[1], call.result_address),
                                     };
                                 },
                             },
                { held, query });
        }

        /** Writes what each point looked like into this frame's slot. Its value holds nothing. */
        void remember(Value answer, InferenceGraph::State memory)
        {
            graph.add(InferenceGraph::Custom {
                          .shape = [](Specs) -> Shaped { return floats_of({ 1 }); },
                          .stages = [slot = slot](const InferenceGraph::CustomCall& call) {
                              const uint32_t count = extent_of(call.inputs[0], 1);
                              return std::vector { TensorKernels::columns_stage({ .rows = k_dim, .count = count, .src_columns = count,
                                                                                    .dst_columns = k_capacity * k_slots, .dst_offset = *slot, .dst_step = k_slots },
                                  call.input_addresses[0], call.state_addresses[0]) };
                          },
                      },
                { answer }, {}, { memory });
        }

        /** Cosine similarity of every query with every cell of every plane, mixed into one stride 4 map each. */
        Value correlate(Layers& on, const Checkpoint& need, Value query)
        {
            std::vector<Value> stack;
            for (uint32_t p = 0; p < k_planes.size(); ++p) {
                const Value scores = graph.add(TensorKernels::AttentionScores { .heads = 1, .scale = 1.0F, .cosine = true }, { query, planes[p] });
                const Value enlarged = graph.add(TensorKernels::Resize { .height = k_planes[0].h, .width = k_planes[0].w }, { on.reshape(scores, { 0, k_planes[p].h, k_planes[p].w }) });
                stack.push_back(on.reshape(enlarged, { 1, 0 }));
            }
            return on.reshape(on.linear(need.correlation, on.join(0, stack)), { 0, k_fine });
        }
    };
}

struct TrackOnModel::Impl {
    struct Point {
        glm::vec2 start {};
        glm::vec2 last {};
        uint32_t frames { 0 };
        uint32_t seen { 0 };
        bool support { false };
        bool visible { false };
    };

    ModelRun run;
    FeatureGraph describing;
    JoinGraph joining;
    FollowGraph following;
    InferenceExecutionContext features;
    InferenceExecutionContext starts;
    InferenceExecutionContext tracks;
    std::vector<float> time_table;
    std::vector<Point> points;
    uint32_t joined { 0 };
    uint32_t head { 0 };
    uint32_t named { 0 };
    uint32_t support_side { 0 };
    bool has_run { false };

    Impl(const DinoV2Model& trunk, HostWeights weights)
        : run("TrackOnModel", trunk.recording())
        , describing(trunk, weights)
        , following(weights)
        , features(std::move(describing.graph), {}, run.recording())
        , starts(std::move(joining.graph), {}, run.recording())
        , tracks(std::move(following.graph), {}, run.recording())
        , time_table(std::move(weights.time_table))
    {
    }

    [[nodiscard]] SharedSlot feature_slot()
    {
        if (!features.slot(describing.planes)) {
            static_cast<void>(features.input_slot(describing.image, { 1, 3, image_height, image_width }));
            features.prepare();
        }
        return features.slot(describing.planes);
    }

    /** @param pixels A span of values or a device address. */
    template <typename Pixels>
    [[nodiscard]] bool launch(Pixels pixels)
    {
        if (run.busy()) {
            return false;
        }
        if (!points.empty()) {
            features.set(describing.image, { 1, 3, image_height, image_width }, pixels);
            record();
        }
        run.submit(points.size());
        return true;
    }

    /** The support grid, placed as the published evaluation places it on a frame of the network's size. */
    void add_support()
    {
        const float margin_x = 1.0F / 64.0F;
        const float margin_y = static_cast<float>(k_width) / (64.0F * static_cast<float>(k_height));
        const auto along = [this](uint32_t i, float margin) {
            return support_side == 1 ? 0.5F : margin + (1.0F - 2.0F * margin) * static_cast<float>(i) / static_cast<float>(support_side - 1);
        };
        for (uint32_t y = 0; y < support_side; ++y) {
            for (uint32_t x = 0; x < support_side; ++x) {
                const glm::vec2 at { along(x, margin_x), along(y, margin_y) };
                points.push_back({ .start = at, .last = at, .support = true });
            }
        }
    }

    /** Describes the points that are new by the frame just recorded. */
    void take_up(uint32_t fresh, uint64_t planes)
    {
        std::vector<float> places;
        places.reserve(2ULL * fresh);
        for (size_t n = joined; n < points.size(); ++n) {
            places.insert(places.end(), { points[n].start.x, points[n].start.y });
        }
        *joining.first = joined;
        starts.set(joining.plane, { k_dim, k_planes[0].h, k_planes[0].w }, planes + plane_offset(k_planes.size()) * sizeof(float));
        starts.set(joining.points, { fresh, 2 }, places);
        starts.record();
    }

    void record()
    {
        if (joined == 0) {
            add_support();
        }
        const auto count = static_cast<uint32_t>(points.size());

        features.record();
        const uint64_t planes = features.slot(describing.planes).address();
        if (count > joined) {
            take_up(count - joined, planes);
        }

        std::vector<float> mask(static_cast<size_t>(count) * k_slots, 0.0F);
        for (uint32_t n = 0; n < count; ++n) {
            for (uint32_t slot = 0; slot < memory_frames; ++slot) {
                const uint32_t recency = (head + memory_frames - 1 - slot) % memory_frames;
                if (recency >= points[n].frames) {
                    mask[static_cast<size_t>(n) * k_slots + slot] = k_hidden_key;
                }
            }
        }
        std::vector<float> time(static_cast<size_t>(k_dim) * k_slots);
        for (uint32_t slot = 0; slot < k_slots; ++slot) {
            const uint32_t recency = (head + memory_frames - 1 - slot) % memory_frames;
            const uint32_t row = slot == memory_frames ? memory_frames : memory_frames - 1 - recency;
            for (uint32_t c = 0; c < k_dim; ++c) {
                time[static_cast<size_t>(c) * k_slots + slot] = time_table[static_cast<size_t>(row) * k_dim + c];
            }
        }

        *following.slot = head;
        for (uint32_t p = 0; p < feature_planes; ++p) {
            tracks.set(following.planes[p], { k_dim, k_planes[p < k_planes.size() ? p : 0].cells() }, planes + plane_offset(p) * sizeof(float));
        }
        tracks.set(following.starts, { k_dim, k_capacity }, starts.slot(joining.starts).address());
        tracks.set(following.mask, { count, k_slots }, mask);
        tracks.set(following.times, { k_dim, 1, k_slots }, time);
        tracks.record();

        joined = count;
        head = (head + 1) % memory_frames;
        for (auto& point : points) {
            point.frames = std::min(point.frames + 1, memory_frames);
        }
        has_run = true;
    }
};

std::string TrackOnModel::diagnose(const Kakshya::TensorSet& weights)
{
    const Checkpoint checkpoint;
    return TensorKernels::check_tensors(weights, checkpoint.need);
}

TrackOnModel::TrackOnModel(const DinoV2Model& trunk, const Kakshya::TensorSet& weights)
{
    if (const std::string reason = diagnose(weights); !reason.empty()) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "TrackOnModel: {}", reason);
    }
    if (trunk.width() != k_trunk_width || trunk.blocks() != k_trunk_blocks) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "TrackOnModel: the backbone must be {} wide with {} blocks, as DINOv2 small is",
            k_trunk_width, k_trunk_blocks);
    }
    m_impl = std::make_unique<Impl>(trunk, HostWeights(weights));
}

TrackOnModel::~TrackOnModel()
{
    m_impl->run.discard();
}

void TrackOnModel::add_points(std::span<const glm::vec2> points)
{
    if (points.size() > max_points - m_impl->named) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "TrackOnModel: {} points are tracked and {} more would exceed {}",
            m_impl->named, points.size(), max_points);
    }
    for (const auto& point : points) {
        m_impl->points.push_back({ .start = point, .last = point });
    }
    m_impl->named += static_cast<uint32_t>(points.size());
}

void TrackOnModel::set_support_grid(uint32_t side)
{
    if (side > max_support_side) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "TrackOnModel: a support grid of side {} exceeds {}", side, max_support_side);
    }
    if (m_impl->named > 0) {
        error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "TrackOnModel: the support grid is chosen before any point is tracked");
    }
    m_impl->support_side = side;
}

uint32_t TrackOnModel::point_count() const noexcept
{
    return m_impl->named;
}

void TrackOnModel::reset()
{
    m_impl->run.discard();
    m_impl->points.clear();
    m_impl->named = 0;
    m_impl->joined = 0;
    m_impl->head = 0;
    m_impl->tracks.reset_state();
}

bool TrackOnModel::submit(std::span<const float> pixels)
{
    if (m_impl->run.busy()) {
        return false;
    }
    if (pixels.size() != 3ULL * image_width * image_height) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "TrackOnModel: {} values were given for a frame that needs {}",
            pixels.size(), 3ULL * image_width * image_height);
    }
    return m_impl->launch(pixels);
}

bool TrackOnModel::submit_resident(uint64_t frame)
{
    return m_impl->launch(frame);
}

bool TrackOnModel::ready() const
{
    return m_impl->run.ready();
}

std::optional<std::vector<Kinesis::Vision::TrackResult>> TrackOnModel::collect(float visibility)
{
    const auto count = m_impl->run.take();
    if (!count) {
        return std::nullopt;
    }
    std::vector<Kinesis::Vision::TrackResult> tracks;
    if (*count == 0) {
        return tracks;
    }
    const auto& graph = m_impl->following;
    const auto places = m_impl->tracks.read(graph.places);
    const auto offsets = m_impl->tracks.read(graph.offsets);
    const auto visible = m_impl->tracks.read(graph.visible);
    tracks.reserve(m_impl->named);
    for (size_t n = 0; n < *count; ++n) {
        auto& point = m_impl->points[n];
        if (point.support) {
            continue;
        }
        auto& track = tracks.emplace_back();
        track.position = {
            places[2 * n] + std::tanh(offsets[n]) * k_offset_stride / static_cast<float>(image_width),
            places[2 * n + 1] + std::tanh(offsets[*count + n]) * k_offset_stride / static_cast<float>(image_height),
        };
        const float probability = 1.0F / (1.0F + std::exp(-visible[n]));
        track.tracked = probability >= visibility;
        track.error = 1.0F - probability;
        track.previous = track.tracked && point.visible ? point.last : track.position;
        track.id = static_cast<uint32_t>(tracks.size());
        track.age = point.seen;
        point.last = track.position;
        point.visible = track.tracked;
        point.seen += track.tracked ? 1 : 0;
    }
    return tracks;
}

SharedSlot TrackOnModel::feature_buffer()
{
    return m_impl->feature_slot();
}

std::shared_ptr<Kakshya::TensorContainer> TrackOnModel::feature_plane(uint32_t plane)
{
    if (plane >= feature_planes) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "TrackOnModel: there are {} feature planes", feature_planes);
    }
    if (!m_impl->has_run) {
        return nullptr;
    }
    const auto& shape = k_planes[plane < k_planes.size() ? plane : 0];
    return shared_tensor(feature_buffer(), { k_dim, shape.h, shape.w }, "features_" + std::to_string(plane), plane_offset(plane));
}

std::vector<float> TrackOnModel::features(uint32_t plane)
{
    if (plane >= feature_planes) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "TrackOnModel: there are {} feature planes", feature_planes);
    }
    if (!m_impl->has_run) {
        error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "TrackOnModel: no frame has been run");
    }
    const uint32_t cells = k_planes[plane < 4 ? plane : 0].cells();
    const auto all = m_impl->features.read(m_impl->describing.planes);
    const auto first = all.begin() + static_cast<std::ptrdiff_t>(plane_offset(plane));
    return { first, first + static_cast<std::ptrdiff_t>(static_cast<size_t>(k_dim) * cells) };
}

} // namespace MayaFlux::Yantra
