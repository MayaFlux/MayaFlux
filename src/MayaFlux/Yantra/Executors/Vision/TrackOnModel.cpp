#include "TrackOnModel.hpp"

#include "DinoV2Model.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/InferenceRuntime.hpp"
#include "MayaFlux/Yantra/Executors/SharedSeries.hpp"
#include "MayaFlux/Yantra/Executors/TensorKernels/Stages.hpp"
#include "MayaFlux/Yantra/Executors/TensorKernels/Weights.hpp"

namespace MayaFlux::Yantra {

namespace {

    using TensorKernels::Activation;
    using TensorKernels::Columns;
    using TensorKernels::DeformAttention;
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

    constexpr size_t aligned(size_t floats)
    {
        return (floats + 15) & ~size_t { 15 };
    }

    enum Buffer : uint32_t {
        Input,
        Weights,
        Tables,
        Memory,
        QueryInit,
        NewPoints,
        Mask,
        TimePositions,
        Features,
        Arena,
        Result
    };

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
    struct Graph {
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

        Graph()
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

    /** Offsets of the constant tables in their buffer. */
    struct TableLayout {
        size_t trunk_positions {};
        size_t patch_reference {};
        size_t spatial_reference {};
        std::array<size_t, 4> position {};
        size_t floats {};

        TableLayout()
        {
            const auto take = [this](size_t count) {
                const size_t at = floats;
                floats += aligned(count);
                return at;
            };
            trunk_positions = take(static_cast<size_t>(k_trunk_width) * k_tokens);
            patch_reference = take(2ULL * k_patches);
            spatial_reference = take(2ULL * k_spatial);
            for (size_t p = 0; p < position.size(); ++p) {
                position[p] = take(static_cast<size_t>(k_dim) * k_planes[p].cells());
            }
        }
    };

    void append_centres(std::vector<float>& out, size_t& at, uint32_t w, uint32_t h)
    {
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                out[at++] = (static_cast<float>(x) + 0.5F) / static_cast<float>(w);
                out[at++] = (static_cast<float>(y) + 0.5F) / static_cast<float>(h);
            }
        }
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

}

struct TrackOnModel::Impl {
    /** The stages of one frame and the scratch they work in. */
    struct Frame {
        std::vector<DependencyStage> stages;
        uint64_t arena {};
        size_t used { 0 };
        size_t peak { 0 };

        uint64_t take(size_t floats)
        {
            const uint64_t at = arena + used * sizeof(float);
            used += aligned(floats);
            peak = std::max(peak, used);
            return at;
        }
    };

    struct Point {
        glm::vec2 start {};
        glm::vec2 last {};
        uint32_t frames { 0 };
        uint32_t seen { 0 };
        bool support { false };
        bool visible { false };
    };

    const DinoV2Model* trunk;
    InferenceRuntime runtime;
    ShaderExecutionContext<>* context;
    Graph graph;
    TableLayout tables;
    std::vector<size_t> offsets;
    std::vector<size_t> folded;
    std::vector<float> time_table;
    std::vector<float> position_values;
    std::vector<Point> points;
    uint32_t joined { 0 };
    uint32_t head { 0 };
    uint32_t named { 0 };
    uint32_t support_side { 0 };
    bool run { false };
    uint64_t frame { 0 };
    size_t result_offsets { 0 };
    size_t result_visible { 0 };

    Impl(const DinoV2Model& backbone, const Kakshya::TensorSet& weights)
        : trunk(&backbone)
        , runtime("TrackOnModel",
              GpuComputeConfig { .shader_path = TensorKernels::columns_shader, .workgroup_size = { TensorKernels::element_workgroup, 1, 1 }, .push_constant_size = sizeof(TensorKernels::ColumnsPC) },
              backbone.recording())
        , context(&runtime.context())
    {
        upload_weights(weights);
        upload_tables();

        using Portal::Graphics::BufferUsageHint;
        constexpr auto type = GpuBufferBinding::ElementType::FLOAT32;
        context->ensure_shared_buffer(0, Memory, static_cast<size_t>(k_dim) * k_capacity * k_slots, type, BufferUsageHint::COMPUTE);
        context->ensure_shared_buffer(0, QueryInit, static_cast<size_t>(k_dim) * k_capacity, type, BufferUsageHint::COMPUTE);
        context->ensure_shared_buffer(0, NewPoints, 2ULL * k_capacity, type, BufferUsageHint::COMPUTE);
        context->ensure_shared_buffer(0, Mask, static_cast<size_t>(k_capacity) * k_slots, type, BufferUsageHint::COMPUTE);
        context->ensure_shared_buffer(0, TimePositions, static_cast<size_t>(k_dim) * k_slots, type, BufferUsageHint::COMPUTE);
        context->ensure_shared_buffer(0, Input, 3ULL * k_width * k_height, type, BufferUsageHint::COMPUTE);
        context->ensure_shared_buffer(0, Features, k_feature_floats, type, BufferUsageHint::COMPUTE);
        context->fill_shared(0, Memory, 0U);
    }

    [[nodiscard]] uint64_t address(uint32_t buffer) const { return runtime.address(buffer); }

    [[nodiscard]] uint64_t weight(size_t requirement) const
    {
        return address(Weights) + offsets[requirement] * sizeof(float);
    }

    [[nodiscard]] uint64_t table(size_t offset) const { return address(Tables) + offset * sizeof(float); }

    [[nodiscard]] uint64_t feature(uint32_t plane) const { return address(Features) + plane_offset(plane) * sizeof(float); }

    void upload_weights(const Kakshya::TensorSet& weights)
    {
        auto result = TensorKernels::pack_weights(weights, graph.need);
        if (!result) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "TrackOnModel: {}", result.error());
        }
        TensorKernels::PackedWeights packed;
        auto& values = packed.values;
        for (size_t i = 0; i < graph.need.size(); ++i) {
            const size_t begin = result->offsets[i];
            const size_t end = i + 1 < graph.need.size() ? result->offsets[i + 1] : result->values.size();
            offsets.push_back(values.size());
            values.insert(values.end(), result->values.begin() + static_cast<std::ptrdiff_t>(begin),
                result->values.begin() + static_cast<std::ptrdiff_t>(end));
            values.resize(aligned(values.size()), 0.0F);
        }
        result->values = std::vector<float> {};
        const auto at = [&](size_t requirement) { return values.data() + offsets[requirement]; };
        const auto append = [&](size_t count) {
            const size_t offset = values.size();
            values.resize(offset + aligned(count), 0.0F);
            offsets.push_back(offset);
            return offsets.size() - 1;
        };

        for (size_t i = 0; i < graph.spm_conv.size(); ++i) {
            auto& layer = graph.spm_conv[i];
            const auto& norm = graph.spm_norm[i];
            layer.bias = append(layer.out);
            const size_t count = static_cast<size_t>(layer.out) * layer.in * 9;
            TensorKernels::fold_batch_norm({ at(layer.weight), count }, { at(layer.bias), layer.out },
                { at(norm.weight), norm.width }, { at(norm.bias), norm.width },
                { at(norm.mean), norm.width }, { at(norm.variance), norm.width });
        }

        for (size_t level = 0; level < 3; ++level) {
            float* bias = at(graph.spm_out[level + 1].bias);
            const float* embed = at(graph.level_embed) + level * k_trunk_width;
            for (uint32_t c = 0; c < k_trunk_width; ++c) {
                bias[c] += embed[c];
            }
        }

        for (uint32_t i = 0; i < 4; ++i) {
            const auto& norm = graph.out_norm[i];
            const auto& layer = graph.projection[i];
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
                        = at(graph.up_weight)[(static_cast<size_t>(in) * k_trunk_width + out) * 4 + k];
                }
            }
        }
        for (uint32_t out = 0; out < k_trunk_width; ++out) {
            for (uint32_t k = 0; k < 4; ++k) {
                at(folded[1])[static_cast<size_t>(out) * 4 + k] = at(graph.up_bias)[out];
            }
        }

        const float* embedding = at(graph.time);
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

        TensorKernels::upload_packed_weights(*context, 0, Weights, packed);
        position_values.assign(at(graph.position), at(graph.position) + static_cast<size_t>(k_dim) * k_fine);
    }

    void upload_tables()
    {
        std::vector<float> data(tables.floats, 0.0F);
        const auto place = [&](size_t offset, std::span<const float> from) {
            std::ranges::copy(from, data.begin() + static_cast<std::ptrdiff_t>(offset));
        };
        place(tables.trunk_positions, trunk->positions(k_vit_width, k_vit_height, 0.0));
        size_t at = tables.patch_reference;
        append_centres(data, at, k_patch_columns, k_patch_rows);
        at = tables.spatial_reference;
        for (size_t p = 1; p < k_planes.size(); ++p) {
            append_centres(data, at, k_planes[p].w, k_planes[p].h);
        }
        place(tables.position[0], position_values);
        for (size_t p = 1; p < k_planes.size(); ++p) {
            place(tables.position[p], shrunk(position_values, 1U << p));
        }
        position_values = {};

        context->ensure_shared_buffer(0, Tables, data.size(), GpuBufferBinding::ElementType::FLOAT32,
            Portal::Graphics::BufferUsageHint::COMPUTE);
        context->upload_shared_raw(0, Tables, reinterpret_cast<const uint8_t*>(data.data()), data.size() * sizeof(float));
    }

    uint64_t linear(Frame& f, const DenseW& layer, uint64_t src, uint32_t n, Activation activation = Activation::None) const
    {
        const uint64_t dst = f.take(static_cast<size_t>(layer.out) * n);
        linear_into(f, layer, src, dst, n, activation);
        return dst;
    }

    void linear_into(Frame& f, const DenseW& layer, uint64_t src, uint64_t dst, uint32_t n, Activation activation = Activation::None) const
    {
        f.stages.push_back(TensorKernels::linear_stage(layer.in, layer.out, src, weight(layer.weight), weight(layer.bias), dst, n, activation));
    }

    static void layer_norm(Frame& f, const NormW& norm_weights, uint64_t scale, uint64_t shift, uint64_t src, uint64_t dst, uint32_t n, float epsilon)
    {
        const uint64_t stats = f.take(2ULL * n);
        f.stages.push_back(TensorKernels::normalize_stats_stage(src, stats, 1, norm_weights.width, n, epsilon));
        f.stages.push_back(TensorKernels::normalize_apply_stage(src, stats, scale, shift, dst, 1, norm_weights.width, n, NormAffine::Along));
    }

    uint64_t normed(Frame& f, const NormW& layer, uint64_t src, uint32_t n, float epsilon) const
    {
        const uint64_t dst = f.take(static_cast<size_t>(layer.width) * n);
        layer_norm(f, layer, weight(layer.weight), weight(layer.bias), src, dst, n, epsilon);
        return dst;
    }

    void norm_in_place(Frame& f, const NormW& layer, uint64_t data, uint32_t n, float epsilon) const
    {
        layer_norm(f, layer, weight(layer.weight), weight(layer.bias), data, data, n, epsilon);
    }

    /** Group normalisation of 256 channels over cells, the affine and a ReLU, written to dst. */
    void group_norm(Frame& f, const NormW& layer, uint64_t src, uint64_t dst, uint32_t cells) const
    {
        const uint64_t stats = f.take(2ULL * k_groups);
        const uint64_t centred = f.take(static_cast<size_t>(k_dim) * cells);
        const uint32_t extent = (k_dim / k_groups) * cells;
        f.stages.push_back(TensorKernels::normalize_stats_stage(src, stats, k_groups, extent, 1, k_epsilon));
        f.stages.push_back(TensorKernels::normalize_apply_stage(src, stats, 0, 0, centred, k_groups, extent, 1, NormAffine::None));
        f.stages.push_back(TensorKernels::grouped_conv1d_stage(
            { .c_in = k_dim, .c_out = k_dim, .kernel = 1, .groups = k_dim, .activation = Activation::Relu },
            centred, weight(layer.weight), weight(layer.bias), dst, 1, cells));
    }

    static void add(Frame& f, uint64_t a, uint64_t b, uint64_t dst, size_t count)
    {
        f.stages.push_back(TensorKernels::add_stage(a, b, dst, static_cast<uint32_t>(count)));
    }

    static void columns(Frame& f, const Columns& layout, uint64_t src, uint64_t dst, uint64_t addend = 0)
    {
        f.stages.push_back(TensorKernels::columns_stage(layout, src, dst, addend));
    }

    static void slice(Frame& f, uint32_t rows, uint64_t src, uint32_t src_columns, uint32_t src_offset,
        uint64_t dst, uint32_t dst_columns, uint32_t dst_offset, uint32_t count)
    {
        columns(f, { .rows = rows, .count = count, .src_columns = src_columns, .dst_columns = dst_columns, .src_offset = src_offset, .dst_offset = dst_offset }, src, dst);
    }

    /** The deformable attention of queries over value planes, through its four projections. */
    uint64_t deform(Frame& f, const DeformW& layer, uint64_t query, uint32_t queries, uint64_t value,
        uint64_t reference, std::span<const Plane> planes) const
    {
        DeformAttention shape { .heads = layer.heads, .dim = layer.value.out / layer.heads, .queries = queries, .points = k_points, .levels = static_cast<uint32_t>(planes.size()) };
        for (size_t level = 0; level < planes.size(); ++level) {
            shape.widths[level] = planes[level].w;
            shape.heights[level] = planes[level].h;
        }
        const uint32_t cells = shape.cells();
        const uint64_t projected = linear(f, layer.value, value, cells);
        const uint64_t offsets_out = linear(f, layer.offsets, query, queries);
        const uint64_t logits = linear(f, layer.logits, query, queries);
        const uint64_t sampled = f.take(static_cast<size_t>(layer.value.out) * queries);
        f.stages.push_back(TensorKernels::deform_attention_stage(shape, projected, offsets_out, logits, reference, sampled));
        return linear(f, layer.output, sampled, queries);
    }

    /**
     * Multi-head attention of queries over keys followed by a feed-forward layer, both residual and
     * normalised after, added to target in place. Each group of queries sees its own run of keys.
     */
    void encoder(Frame& f, const EncoderW& layer, uint64_t target, uint64_t query, uint64_t key, uint64_t value,
        uint32_t queries, uint32_t columns_of_keys, uint32_t keys, uint32_t group, uint64_t mask = 0) const
    {
        const size_t mark = f.used;
        const auto part = [&](uint32_t which, uint64_t src, uint32_t n) {
            const uint64_t dst = f.take(static_cast<size_t>(k_dim) * n);
            f.stages.push_back(TensorKernels::linear_stage(k_dim, k_dim, src,
                weight(layer.attention.in_weight) + static_cast<uint64_t>(which) * k_dim * k_dim * sizeof(float),
                weight(layer.attention.in_bias) + static_cast<uint64_t>(which) * k_dim * sizeof(float), dst, n));
            return dst;
        };
        const uint64_t q = part(0, query, queries);
        const uint64_t k = part(1, key, columns_of_keys);
        const uint64_t v = part(2, value, columns_of_keys);
        const uint64_t scores = f.take(static_cast<size_t>(k_heads) * queries * keys);
        const float scale = 1.0F / std::sqrt(static_cast<float>(k_head_dim));
        f.stages.push_back(TensorKernels::attention_scores_stage(q, k, scores, k_heads, k_head_dim, queries, scale, keys, group, mask));
        f.stages.push_back(TensorKernels::softmax_rows_stage(scores, k_heads * queries, keys));
        const uint64_t mixed = f.take(static_cast<size_t>(k_dim) * queries);
        f.stages.push_back(TensorKernels::attention_mix_stage(scores, v, mixed, k_heads, k_head_dim, queries, keys, group));
        const uint64_t out = linear(f, layer.attention.out, mixed, queries);
        add(f, target, out, target, static_cast<size_t>(k_dim) * queries);
        norm_in_place(f, layer.first, target, queries, k_epsilon);
        feed(f, layer.expand, layer.reduce, layer.second, target, queries);
        f.used = mark;
    }

    void feed(Frame& f, const DenseW& expand, const DenseW& reduce, const NormW& norm_weights, uint64_t target, uint32_t n) const
    {
        const uint64_t wide = linear(f, expand, target, n, Activation::Relu);
        const uint64_t narrow = linear(f, reduce, wide, n);
        add(f, target, narrow, target, static_cast<size_t>(k_dim) * n);
        norm_in_place(f, norm_weights, target, n, k_epsilon);
    }

    void deform_layer(Frame& f, const DeformLayerW& layer, uint64_t target, uint32_t queries, uint64_t value, uint64_t reference) const
    {
        const size_t mark = f.used;
        const uint64_t out = deform(f, layer.attention, target, queries, value, reference, k_planes);
        const size_t count = static_cast<size_t>(k_dim) * queries;
        add(f, out, target, out, count);
        add(f, target, out, target, count);
        norm_in_place(f, layer.first, target, queries, k_epsilon);
        feed(f, layer.expand, layer.reduce, layer.second, target, queries);
        f.used = mark;
    }

    /** One convolution of the spatial prior, with its batch normalisation folded in, and a ReLU. */
    uint64_t prior(Frame& f, size_t index, uint64_t src, uint32_t h, uint32_t w, uint32_t stride) const
    {
        const auto& layer = graph.spm_conv[index];
        const uint64_t dst = f.take(static_cast<size_t>(layer.out) * (h / stride) * (w / stride));
        f.stages.push_back(TensorKernels::conv2d_stage(
            { .c_in = layer.in, .c_out = layer.out, .kernel_h = 3, .kernel_w = 3, .stride = stride, .pad = 1, .activation = Activation::Relu },
            src, weight(layer.weight), weight(layer.bias), dst, 1, h, w));
        return dst;
    }

    /** One extractor: the spatial features read the backbone's patches, then a feed-forward with a depthwise convolution. */
    void extract(Frame& f, const ExtractorW& layer, uint64_t spatial, uint64_t patches) const
    {
        const size_t mark = f.used;
        const size_t count = static_cast<size_t>(k_trunk_width) * k_spatial;
        const std::array<Plane, 1> grid { { { k_patch_columns, k_patch_rows } } };
        const uint64_t query = normed(f, layer.query, spatial, k_spatial, k_trunk_epsilon);
        const uint64_t value = normed(f, layer.feature, patches, k_patches, k_trunk_epsilon);
        const uint64_t out = deform(f, layer.attention, query, k_spatial, value, table(tables.spatial_reference), grid);
        add(f, out, query, out, count);
        add(f, spatial, out, spatial, count);

        const uint64_t prepared = normed(f, layer.norm, spatial, k_spatial, k_trunk_epsilon);
        const uint64_t narrow = linear(f, layer.first, prepared, k_spatial);
        const uint64_t convolved = f.take(static_cast<size_t>(k_ffn_width) * k_spatial);
        uint32_t start = 0;
        for (size_t p = 1; p < k_planes.size(); ++p) {
            const uint32_t cells = k_planes[p].cells();
            const uint64_t part = f.take(static_cast<size_t>(k_ffn_width) * cells);
            const uint64_t done = f.take(static_cast<size_t>(k_ffn_width) * cells);
            slice(f, k_ffn_width, narrow, k_spatial, start, part, cells, 0, cells);
            f.stages.push_back(TensorKernels::conv2d_stage(
                { .c_in = k_ffn_width, .c_out = k_ffn_width, .kernel_h = 3, .kernel_w = 3, .groups = k_ffn_width, .pad = 1, .activation = Activation::Gelu },
                part, weight(layer.depthwise.weight), weight(layer.depthwise.bias), done, 1, k_planes[p].h, k_planes[p].w));
            slice(f, k_ffn_width, done, cells, 0, convolved, k_spatial, start, cells);
            start += cells;
        }
        const uint64_t wide = linear(f, layer.second, convolved, k_spatial);
        add(f, spatial, wide, spatial, count);
        f.used = mark;
    }

    /** The backbone with its adapter, leaving the five feature planes in the Features buffer. */
    void describe_frame(Frame& f) const
    {
        const size_t start = f.used;
        const uint64_t image = frame;
        const uint64_t small = f.take(3ULL * k_vit_width * k_vit_height);
        f.stages.push_back(TensorKernels::resize_stage(3, k_height, k_width, k_vit_height, k_vit_width, image, small));

        uint64_t x = prior(f, 0, image, k_height, k_width, 2);
        x = prior(f, 1, x, k_height / 2, k_width / 2, 1);
        x = prior(f, 2, x, k_height / 2, k_width / 2, 1);
        const uint64_t pooled = f.take(static_cast<size_t>(k_stem) * k_fine);
        f.stages.push_back(TensorKernels::max_pool_stage(k_stem, k_height / 2, k_width / 2, 3, 2, 1, x, pooled));
        const uint64_t eighth = prior(f, 3, pooled, k_planes[0].h, k_planes[0].w, 2);
        const uint64_t sixteenth = prior(f, 4, eighth, k_planes[1].h, k_planes[1].w, 2);
        const uint64_t last = prior(f, 5, sixteenth, k_planes[2].h, k_planes[2].w, 2);

        const auto out = [&](size_t level, uint64_t src, uint32_t cells) {
            const auto& layer = graph.spm_out[level];
            return linear(f, { layer.weight, layer.bias, layer.in, layer.out }, src, cells);
        };
        const uint64_t fine = out(0, pooled, k_fine);
        const uint64_t spatial = f.take(static_cast<size_t>(k_trunk_width) * k_spatial);
        const std::array<uint64_t, 3> sources { eighth, sixteenth, last };
        uint32_t at = 0;
        for (size_t p = 1; p < k_planes.size(); ++p) {
            const uint32_t cells = k_planes[p].cells();
            const uint64_t part = out(p, sources[p - 1], cells);
            slice(f, k_trunk_width, part, cells, 0, spatial, k_spatial, at, cells);
            at += cells;
        }

        const size_t trunk_size = static_cast<size_t>(k_trunk_width) * k_tokens;
        const uint64_t patch_scratch = f.take(static_cast<size_t>(k_trunk_width) * k_patches);
        const DinoV2Model::TrunkBuffers buffers {
            .hidden = f.take(trunk_size),
            .normed = f.take(trunk_size),
            .stats = f.take(2ULL * k_tokens),
            .query = f.take(trunk_size),
            .key = f.take(trunk_size),
            .value = f.take(trunk_size),
            .scores = f.take(static_cast<size_t>(k_trunk_heads) * k_tokens * k_tokens),
            .expanded = f.take(4 * trunk_size),
        };
        const uint64_t patches = f.take(static_cast<size_t>(k_trunk_width) * k_patches);
        trunk->append_embedding(f.stages, k_vit_width, k_vit_height, small, table(tables.trunk_positions), patch_scratch, buffers.hidden);

        const std::array<Plane, 3> coarse { { k_planes[1], k_planes[2], k_planes[3] } };
        const auto read_patches = [&] { slice(f, k_trunk_width, buffers.hidden, k_tokens, 1, patches, k_patches, 0, k_patches); };
        for (uint32_t i = 0; i < k_interactions; ++i) {
            const size_t mark = f.used;
            const auto& layer = graph.injectors[i];
            const size_t count = static_cast<size_t>(k_trunk_width) * k_patches;
            read_patches();
            const uint64_t query = normed(f, layer.query, patches, k_patches, k_trunk_epsilon);
            const uint64_t value = normed(f, layer.feature, spatial, k_spatial, k_trunk_epsilon);
            const uint64_t attended = deform(f, layer.attention, query, k_patches, value, table(tables.patch_reference), coarse);
            add(f, attended, query, attended, count);
            const uint64_t gated = f.take(count);
            f.stages.push_back(TensorKernels::grouped_conv1d_stage(
                { .c_in = k_trunk_width, .c_out = k_trunk_width, .kernel = 1, .groups = k_trunk_width },
                attended, weight(layer.gamma), 0, gated, 1, k_patches));
            add(f, patches, gated, patches, count);
            slice(f, k_trunk_width, patches, k_patches, 0, buffers.hidden, k_tokens, 1, k_patches);
            f.used = mark;

            trunk->append_blocks(f.stages, i * k_blocks_each, k_blocks_each, buffers, k_tokens);
            read_patches();
            extract(f, graph.extractors[i], spatial, patches);
        }
        for (uint32_t i = k_interactions; i < k_extractors; ++i) {
            extract(f, graph.extractors[i], spatial, patches);
        }

        std::array<uint64_t, 4> planes {};
        at = 0;
        for (size_t p = 1; p < k_planes.size(); ++p) {
            const uint32_t cells = k_planes[p].cells();
            planes[p] = f.take(static_cast<size_t>(k_trunk_width) * cells);
            slice(f, k_trunk_width, spatial, k_spatial, at, planes[p], cells, 0, cells);
            at += cells;
        }
        const uint64_t upsampled = f.take(4ULL * k_trunk_width * k_planes[1].cells());
        f.stages.push_back(TensorKernels::linear_stage(k_trunk_width, 4 * k_trunk_width, planes[1],
            weight(folded[0]), weight(folded[1]), upsampled, k_planes[1].cells()));
        planes[0] = f.take(static_cast<size_t>(k_trunk_width) * k_fine);
        f.stages.push_back(TensorKernels::pixel_shuffle_stage(k_trunk_width, k_planes[1].h, k_planes[1].w, 2, upsampled, planes[0], fine));

        for (uint32_t p = 0; p < 4; ++p) {
            const uint32_t cells = k_planes[p].cells();
            linear_into(f, graph.projection[p], planes[p], feature(p), cells);
            add(f, feature(p), table(tables.position[p]), feature(p), static_cast<size_t>(k_dim) * cells);
        }
        f.used = start;
    }

    /** The feature pyramid: the coarser planes added into the finest from the top down, then two convolutions. */
    void merge_planes(Frame& f) const
    {
        const size_t start = f.used;
        std::array<uint64_t, 3> lateral {};
        for (size_t i = 0; i < lateral.size(); ++i) {
            const size_t plane = 3 - i;
            const uint32_t cells = k_planes[plane].cells();
            const auto& layer = graph.lateral[i];
            const uint64_t projected = linear(f, { layer.weight, layer.bias, layer.in, layer.out }, feature(static_cast<uint32_t>(plane)), cells);
            lateral[i] = f.take(static_cast<size_t>(k_dim) * cells);
            group_norm(f, graph.lateral_norm[i], projected, lateral[i], cells);
            if (i > 0) {
                const uint64_t summed = f.take(static_cast<size_t>(k_dim) * cells);
                f.stages.push_back(TensorKernels::resize_stage(k_dim, k_planes[plane + 1].h, k_planes[plane + 1].w,
                    k_planes[plane].h, k_planes[plane].w, lateral[i - 1], summed, true, lateral[i]));
                lateral[i] = summed;
            }
        }
        const uint64_t top = f.take(static_cast<size_t>(k_dim) * k_fine);
        f.stages.push_back(TensorKernels::resize_stage(k_dim, k_planes[1].h, k_planes[1].w,
            k_planes[0].h, k_planes[0].w, lateral[2], top, true, feature(0)));

        const auto convolve = [&](const ConvW& layer, uint64_t src, uint64_t dst) {
            f.stages.push_back(TensorKernels::conv2d_stage(
                { .c_in = k_dim, .c_out = k_dim, .kernel_h = 3, .kernel_w = 3, .pad = 1 },
                src, weight(layer.weight), weight(layer.bias), dst, 1, k_planes[0].h, k_planes[0].w));
        };
        const uint64_t first = f.take(static_cast<size_t>(k_dim) * k_fine);
        const uint64_t ready = f.take(static_cast<size_t>(k_dim) * k_fine);
        convolve(graph.merge[0], top, first);
        group_norm(f, graph.merge_norm, first, ready, k_fine);
        convolve(graph.merge[1], ready, feature(4));
        f.used = start;
    }

    /** Cosine similarity of every query with every cell of every plane, mixed into one stride 4 map each. */
    void correlate(Frame& f, uint64_t query, uint32_t count, uint64_t map) const
    {
        const size_t start = f.used;
        const uint64_t stack = f.take(4ULL * count * k_fine);
        for (uint32_t p = 0; p < 4; ++p) {
            const uint32_t cells = k_planes[p].cells();
            const uint64_t scores = f.take(static_cast<size_t>(count) * cells);
            f.stages.push_back(TensorKernels::attention_scores_stage(query, feature(p), scores, 1, k_dim, count, 1.0F, cells, count, 0, true));
            f.stages.push_back(TensorKernels::resize_stage(count, k_planes[p].h, k_planes[p].w, k_planes[0].h, k_planes[0].w,
                scores, stack + static_cast<uint64_t>(p) * count * k_fine * sizeof(float)));
        }
        linear_into(f, graph.correlation, stack, map, count * k_fine);
        f.used = start;
    }

    /** The decoder, re-ranking and prediction for count points, and the writing of their memory. */
    void follow(Frame& f, uint32_t count, uint32_t fresh) const
    {
        const size_t start = f.used;
        const uint32_t first_fresh = count - fresh;
        const size_t width = static_cast<size_t>(k_dim) * count;
        if (fresh > 0) {
            const uint64_t sampled = f.take(static_cast<size_t>(k_dim) * fresh);
            f.stages.push_back(TensorKernels::sample_points_stage(k_dim, k_planes[0].h, k_planes[0].w, fresh,
                feature(4), address(NewPoints), sampled));
            slice(f, k_dim, sampled, fresh, 0, address(QueryInit), k_capacity, first_fresh, fresh);
        }

        const uint64_t query = f.take(width);
        slice(f, k_dim, address(QueryInit), k_capacity, 0, query, count, 0, count);

        const uint32_t held = count * k_slots;
        const uint64_t memory = f.take(static_cast<size_t>(k_dim) * held);
        slice(f, k_dim, address(Memory), k_capacity * k_slots, 0, memory, held, 0, held);
        const auto place_query = [&] {
            columns(f, { .rows = k_dim, .count = count, .src_columns = count, .dst_columns = held, .dst_offset = memory_frames, .dst_step = k_slots }, query, memory);
        };

        for (uint32_t i = 0; i < k_layers; ++i) {
            encoder(f, graph.feature[i], query, query, feature(4), feature(4), count, k_fine, k_fine, count);
            encoder(f, graph.self[i], query, query, query, query, count, count, count, count);

            const size_t mark = f.used;
            place_query();
            const uint64_t keyed = f.take(static_cast<size_t>(k_dim) * held);
            columns(f, { .rows = k_dim, .count = held, .src_columns = held, .dst_columns = held, .period = k_slots },
                memory, keyed, address(TimePositions));
            encoder(f, graph.memory[i], memory, keyed, keyed, memory, held, held, k_slots, k_slots, address(Mask));
            columns(f, { .rows = k_dim, .count = count, .src_columns = held, .dst_columns = count, .src_offset = memory_frames, .src_step = k_slots }, memory, query);
            f.used = mark;
        }

        const uint64_t decoded = linear(f, graph.projection1, query, count);
        const uint64_t map = f.take(static_cast<size_t>(count) * k_fine);
        correlate(f, decoded, count, map);

        const uint64_t scales = f.take(static_cast<size_t>(k_dim) * k_scaled);
        uint32_t at = 0;
        for (uint32_t p = 0; p < 4; ++p) {
            const uint32_t cells = k_planes[p].cells();
            slice(f, k_dim, feature(p), cells, 0, scales, k_scaled, at, cells);
            at += cells;
        }

        const uint32_t candidates = count * k_rerank;
        const uint64_t places = f.take(2ULL * candidates);
        f.stages.push_back(TensorKernels::top_points_stage(count, k_planes[0].h, k_planes[0].w, k_rerank, map, places));
        const uint64_t local = f.take(static_cast<size_t>(k_dim) * candidates);
        const Columns spread { .rows = k_dim, .count = candidates, .src_columns = count, .dst_columns = candidates, .repeat = k_rerank };
        columns(f, spread, decoded, local);
        for (const auto& layer : graph.rerank) {
            deform_layer(f, layer, local, candidates, scales, places);
        }

        const uint64_t joined_rows = f.take(2ULL * k_dim * candidates);
        slice(f, k_dim, local, candidates, 0, joined_rows, candidates, 0, candidates);
        columns(f, spread, decoded, joined_rows + static_cast<uint64_t>(k_dim) * candidates * sizeof(float));
        const uint64_t fused = linear(f, graph.fusion_layer, joined_rows, candidates);

        const uint64_t chosen = f.take(width);
        slice(f, k_dim, decoded, count, 0, chosen, count, 0, count);
        encoder(f, graph.fusion, chosen, chosen, fused, fused, count, candidates, k_rerank, 1);

        const uint64_t pair = f.take(2 * width);
        slice(f, k_dim, chosen, count, 0, pair, count, 0, count);
        slice(f, k_dim, decoded, count, 0, pair + width * sizeof(float), count, 0, count);
        const uint64_t refined = linear(f, graph.final_projection, pair, count);
        const uint64_t answer = linear(f, graph.projection2, refined, count);

        const uint64_t second_map = f.take(static_cast<size_t>(count) * k_fine);
        correlate(f, answer, count, second_map);
        const uint64_t coarse = address(Result);
        f.stages.push_back(TensorKernels::top_points_stage(count, k_planes[0].h, k_planes[0].w, 1, second_map, coarse));

        const uint64_t shifting = f.take(width);
        slice(f, k_dim, answer, count, 0, shifting, count, 0, count);
        for (const auto& layer : graph.offset) {
            deform_layer(f, layer, shifting, count, scales, coarse);
        }
        const uint64_t settled = normed(f, graph.offset_norm, shifting, count, k_epsilon);
        linear_into(f, graph.offset_out, settled, address(Result) + result_offsets * sizeof(float), count);
        const uint64_t seen = linear(f, graph.visible_first, answer, count, Activation::Relu);
        linear_into(f, graph.visible_second, seen, address(Result) + result_visible * sizeof(float), count);

        columns(f, { .rows = k_dim, .count = count, .src_columns = count, .dst_columns = k_capacity * k_slots, .dst_offset = head, .dst_step = k_slots },
            answer, address(Memory));
        f.used = start;
    }

    void build(Frame& f, uint32_t count, uint32_t fresh) const
    {
        describe_frame(f);
        merge_planes(f);
        follow(f, count, fresh);
    }

    [[nodiscard]] bool launch(uint64_t source)
    {
        if (runtime.busy()) {
            return false;
        }
        if (!points.empty()) {
            frame = source;
            record();
        }
        runtime.submit(points.size());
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

    void record()
    {
        if (joined == 0) {
            add_support();
        }
        const auto count = static_cast<uint32_t>(points.size());
        const uint32_t fresh = count - joined;
        constexpr auto type = GpuBufferBinding::ElementType::FLOAT32;
        using Portal::Graphics::BufferUsageHint;

        result_offsets = aligned(2ULL * count);
        result_visible = result_offsets + aligned(2ULL * count);
        context->ensure_shared_buffer(0, Result, result_visible + aligned(count), type);

        std::vector<float> mask(static_cast<size_t>(count) * k_slots, 0.0F);
        for (uint32_t n = 0; n < count; ++n) {
            for (uint32_t slot = 0; slot < memory_frames; ++slot) {
                const uint32_t recency = (head + memory_frames - 1 - slot) % memory_frames;
                if (recency >= points[n].frames) {
                    mask[static_cast<size_t>(n) * k_slots + slot] = k_hidden_key;
                }
            }
        }
        context->upload_shared_raw(0, Mask, reinterpret_cast<const uint8_t*>(mask.data()), mask.size() * sizeof(float));

        std::vector<float> time(static_cast<size_t>(k_dim) * k_slots);
        for (uint32_t slot = 0; slot < k_slots; ++slot) {
            const uint32_t recency = (head + memory_frames - 1 - slot) % memory_frames;
            const uint32_t row = slot == memory_frames ? memory_frames : memory_frames - 1 - recency;
            for (uint32_t c = 0; c < k_dim; ++c) {
                time[static_cast<size_t>(c) * k_slots + slot] = time_table[static_cast<size_t>(row) * k_dim + c];
            }
        }
        context->upload_shared_raw(0, TimePositions, reinterpret_cast<const uint8_t*>(time.data()), time.size() * sizeof(float));

        if (fresh > 0) {
            std::vector<glm::vec2> starts;
            starts.reserve(fresh);
            for (uint32_t n = joined; n < count; ++n) {
                starts.push_back(points[n].start);
            }
            context->upload_shared_raw(0, NewPoints, reinterpret_cast<const uint8_t*>(starts.data()), starts.size() * sizeof(glm::vec2));
        }

        Frame measure;
        measure.arena = uint64_t { 1 } << 32;
        build(measure, count, fresh);
        context->ensure_shared_buffer(0, Arena, measure.peak, type, BufferUsageHint::COMPUTE);

        Frame frame;
        frame.arena = address(Arena);
        build(frame, count, fresh);
        context->record_stages(frame.stages);

        joined = count;
        head = (head + 1) % memory_frames;
        for (auto& point : points) {
            point.frames = std::min(point.frames + 1, memory_frames);
        }
        run = true;
    }
};

std::string TrackOnModel::diagnose(const Kakshya::TensorSet& weights)
{
    const Graph graph;
    return TensorKernels::check_tensors(weights, graph.need);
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
    m_impl = std::make_unique<Impl>(trunk, weights);
}

TrackOnModel::~TrackOnModel()
{
    m_impl->runtime.discard();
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
    m_impl->runtime.discard();
    m_impl->points.clear();
    m_impl->named = 0;
    m_impl->joined = 0;
    m_impl->head = 0;
    m_impl->context->fill_shared(0, Memory, 0U);
}

bool TrackOnModel::submit(std::span<const float> pixels)
{
    if (m_impl->runtime.busy()) {
        return false;
    }
    if (pixels.size() != 3ULL * image_width * image_height) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "TrackOnModel: {} values were given for a frame that needs {}",
            pixels.size(), 3ULL * image_width * image_height);
    }
    if (!m_impl->points.empty()) {
        m_impl->context->upload_shared_raw(0, Input, reinterpret_cast<const uint8_t*>(pixels.data()), pixels.size() * sizeof(float));
    }
    return m_impl->launch(m_impl->address(Input));
}

bool TrackOnModel::submit_resident(uint64_t frame)
{
    return m_impl->launch(frame);
}

bool TrackOnModel::ready() const
{
    return m_impl->runtime.ready();
}

std::optional<std::vector<Kinesis::Vision::TrackResult>> TrackOnModel::collect(float visibility)
{
    const auto count = m_impl->runtime.take();
    if (!count) {
        return std::nullopt;
    }
    std::vector<Kinesis::Vision::TrackResult> tracks;
    if (*count == 0) {
        return tracks;
    }
    std::vector<float> raw(m_impl->result_visible + aligned(*count));
    m_impl->context->download_shared(0, Result, raw.data(), raw.size() * sizeof(float));

    const float* offset_x = raw.data() + m_impl->result_offsets;
    const float* offset_y = offset_x + *count;
    tracks.reserve(m_impl->named);
    for (size_t n = 0; n < *count; ++n) {
        auto& point = m_impl->points[n];
        if (point.support) {
            continue;
        }
        auto& track = tracks.emplace_back();
        track.position = {
            raw[2 * n] + std::tanh(offset_x[n]) * k_offset_stride / static_cast<float>(image_width),
            raw[2 * n + 1] + std::tanh(offset_y[n]) * k_offset_stride / static_cast<float>(image_height),
        };
        const float probability = 1.0F / (1.0F + std::exp(-raw[m_impl->result_visible + n]));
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
    return m_impl->context->shared_slot(0, Features);
}

std::shared_ptr<Kakshya::TensorContainer> TrackOnModel::feature_plane(uint32_t plane)
{
    if (plane >= feature_planes) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "TrackOnModel: there are {} feature planes", feature_planes);
    }
    if (!m_impl->run) {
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
    if (!m_impl->run) {
        error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "TrackOnModel: no frame has been run");
    }
    const uint32_t cells = k_planes[plane < 4 ? plane : 0].cells();
    std::vector<float> out(static_cast<size_t>(k_dim) * cells);
    std::vector<float> all(k_feature_floats);
    m_impl->context->download_shared(0, Features, all.data(), all.size() * sizeof(float));
    std::copy_n(all.begin() + static_cast<std::ptrdiff_t>(plane_offset(plane)), out.size(), out.begin());
    return out;
}

} // namespace MayaFlux::Yantra
