#pragma once

#include "MayaFlux/Yantra/Executors/GpuDispatchCore.hpp"
#include "MayaFlux/Yantra/Inference/Layers.hpp"

#include "Layouts.hpp"
#include "Specs.hpp"

/**
 * @file Stages.hpp
 * @brief The stages that run the tensor kernels.
 *
 * Each function returns a DependencyStage for record_stages, so a network is a
 * list of stages recorded into one submission. Addresses are device addresses
 * of float32 buffers, from a context's shared buffers (shared_buffer_address).
 */

namespace MayaFlux::Yantra::TensorKernels {

namespace detail {

    [[nodiscard]] inline uint32_t groups_for(size_t invocations, uint32_t local)
    {
        return static_cast<uint32_t>((invocations + local - 1) / local);
    }

    /**
     * Workgroup counts covering the invocations, along x up to max_groups_per_axis and then along y. The kernels
     * that number their invocations along both axes take any such grid.
     */
    [[nodiscard]] inline std::array<uint32_t, 3> group_grid(size_t invocations, uint32_t local)
    {
        const size_t groups = std::max<size_t>((invocations + local - 1) / local, 1);
        const size_t columns = std::min<size_t>(groups, max_groups_per_axis);
        return { static_cast<uint32_t>(columns), static_cast<uint32_t>((groups + columns - 1) / columns), 1U };
    }

    template <typename PC>
    [[nodiscard]] DependencyStage make_grid_stage(const char* shader, const PC& pc, size_t invocations)
    {
        return DependencyStage {
            .config = GpuComputeConfig { .shader_path = shader, .workgroup_size = { element_workgroup, 1, 1 }, .push_constant_size = sizeof(PC) },
            .stage_fn = [pc](GpuDispatchCore& core) { core.set_push_constants(pc); },
            .explicit_groups = group_grid(invocations, element_workgroup),
        };
    }

    /** As above, for a kernel made from a spec. */
    template <typename PC>
    [[nodiscard]] DependencyStage make_grid_stage(GpuComputeConfig config, const PC& pc, size_t invocations)
    {
        return DependencyStage {
            .config = std::move(config),
            .stage_fn = [pc](GpuDispatchCore& core) { core.set_push_constants(pc); },
            .explicit_groups = group_grid(invocations, element_workgroup),
        };
    }

    /** A stage of a kernel that makes 64 by 64 tiles with a workgroup of 16 by 16. */
    template <typename PC>
    [[nodiscard]] DependencyStage make_tile_stage(const char* shader, const PC& pc, uint32_t columns, uint32_t rows)
    {
        return DependencyStage {
            .config = GpuComputeConfig { .shader_path = shader, .workgroup_size = { 16, 16, 1 }, .push_constant_size = sizeof(PC) },
            .stage_fn = [pc](GpuDispatchCore& core) { core.set_push_constants(pc); },
            .explicit_groups = std::array<uint32_t, 3> { columns, rows, 1U },
        };
    }

    template <typename PC>
    [[nodiscard]] DependencyStage make_stage(const char* shader, uint32_t local, const PC& pc, uint32_t groups)
    {
        return DependencyStage {
            .config = GpuComputeConfig { .shader_path = shader, .workgroup_size = { local, 1, 1 }, .push_constant_size = sizeof(PC) },
            .stage_fn = [pc](GpuDispatchCore& core) { core.set_push_constants(pc); },
            .explicit_groups = std::array<uint32_t, 3> { groups, 1U, 1U },
        };
    }

}

/**
 * @brief One nn_conv1d dispatch: [batch, c_in, t_in] to [batch, c_out, conv1d_length].
 * @param layer The layer.
 * @param src Device address of the input.
 * @param weights Device address of the weights, [c_out, c_in, kernel].
 * @param bias Device address of the bias, [c_out], or 0 for none.
 * @param dst Device address of the output.
 * @param batch Independent repeats of the input.
 * @param t_in Input length.
 * @throws std::invalid_argument When the layer is empty or the output would be empty.
 */
[[nodiscard]] inline DependencyStage conv1d_stage(const Conv1d& layer, uint64_t src, uint64_t weights,
    uint64_t bias, uint64_t dst, uint32_t batch, uint32_t t_in)
{
    const uint32_t t_out = conv1d_length(layer, t_in);
    if (layer.c_in == 0 || layer.c_out == 0 || batch == 0 || t_out == 0) {
        detail::refuse("Conv1d has no input channels, output channels, batch or output length");
    }
    if (layer.activation > Activation::Gelu) {
        detail::refuse("Conv1d applies no activation, ReLU, sigmoid or GELU");
    }
    const uint32_t flags = (bias != 0 ? conv1d_flag_bias : 0U)
        | (layer.relu_input ? conv1d_flag_relu_input : 0U)
        | (static_cast<uint32_t>(layer.activation) << conv1d_activation_shift);
    const Conv1dPC pc {
        .src = src,
        .weights = weights,
        .bias = bias,
        .dst = dst,
        .batch = batch,
        .c_in = layer.c_in,
        .t_in = t_in,
        .c_out = layer.c_out,
        .t_out = t_out,
        .kernel_size = layer.kernel,
        .stride = layer.stride,
        .pad = layer.pad,
        .flags = flags,
        .dilation = layer.dilation,
    };
    return detail::make_grid_stage(conv1d_shader, pc, static_cast<size_t>(batch) * layer.c_out * t_out);
}

/**
 * @brief One nn_conv1d_grouped dispatch: [batch, c_in, t_in] to [batch, c_out, grouped_conv1d_length].
 * @param layer The layer. Both channel counts must be multiples of groups.
 * @param src Device address of the input.
 * @param weights Device address of the weights, [c_out, c_in / groups, kernel].
 * @param bias Device address of the bias, [c_out], or 0 for none.
 * @param dst Device address of the output.
 * @param batch Independent repeats of the input.
 * @param t_in Input length.
 * @throws std::invalid_argument When the layer is empty, the groups do not divide the channels or the output would be empty.
 */
[[nodiscard]] inline DependencyStage grouped_conv1d_stage(const GroupedConv1d& layer, uint64_t src, uint64_t weights,
    uint64_t bias, uint64_t dst, uint32_t batch, uint32_t t_in)
{
    const uint32_t t_out = grouped_conv1d_length(layer, t_in);
    if (layer.c_in == 0 || layer.c_out == 0 || batch == 0 || t_out == 0) {
        detail::refuse("Grouped Conv1d has no input channels, output channels, batch or output length");
    }
    if (layer.c_in % layer.groups != 0 || layer.c_out % layer.groups != 0) {
        detail::refuse("Grouped Conv1d needs channel counts that are multiples of its groups");
    }
    if (layer.activation > Activation::Gelu) {
        detail::refuse("Grouped Conv1d applies no activation, ReLU, sigmoid or GELU");
    }
    const uint32_t flags = (bias != 0 ? conv1d_flag_bias : 0U)
        | (static_cast<uint32_t>(layer.activation) << conv1d_activation_shift);
    const GroupedConv1dPC pc {
        .src = src,
        .weights = weights,
        .bias = bias,
        .dst = dst,
        .batch = batch,
        .c_in = layer.c_in,
        .t_in = t_in,
        .c_out = layer.c_out,
        .t_out = t_out,
        .kernel_size = layer.kernel,
        .stride = layer.stride,
        .pad = layer.pad,
        .flags = flags,
        .groups = layer.groups,
    };
    return detail::make_grid_stage(grouped_conv1d_shader, pc, static_cast<size_t>(batch) * layer.c_out * t_out);
}

/**
 * @brief One nn_conv2d dispatch: [batch, c_in, h_in, w_in] to [batch, c_out, h_out, w_out].
 * @param layer The layer. Both channel counts must be multiples of groups.
 * @param src Device address of the input, rows of w_in values.
 * @param weights Device address of the weights, [c_out, c_in / groups, kernel_h, kernel_w].
 * @param bias Device address of the bias, [c_out], or 0 for none.
 * @param dst Device address of the output, rows of conv2d_length(layer.along(), kernel_w, w_in) values.
 * @param batch Independent repeats of the input.
 * @param h_in Input height.
 * @param w_in Input width.
 * @throws std::invalid_argument When the layer is empty, the groups do not divide the channels or the output would be empty.
 */
[[nodiscard]] inline DependencyStage conv2d_stage(const Conv2d& layer, uint64_t src, uint64_t weights,
    uint64_t bias, uint64_t dst, uint32_t batch, uint32_t h_in, uint32_t w_in)
{
    const Conv2d::Axis across = layer.along();
    const uint32_t h_out = conv2d_length(layer, layer.kernel_h, h_in);
    const uint32_t w_out = conv2d_length(across, layer.kernel_w, w_in);
    if (layer.c_in == 0 || layer.c_out == 0 || batch == 0 || h_out == 0 || w_out == 0) {
        detail::refuse("Conv2d has no input channels, output channels, batch or output extent");
    }
    if (layer.c_in % layer.groups != 0 || layer.c_out % layer.groups != 0) {
        detail::refuse("Conv2d needs channel counts that are multiples of its groups");
    }
    if (layer.activation > Activation::Gelu) {
        detail::refuse("Conv2d applies no activation, ReLU, sigmoid or GELU");
    }
    const uint32_t flags = (bias != 0 ? conv1d_flag_bias : 0U)
        | (static_cast<uint32_t>(layer.activation) << conv1d_activation_shift);
    const Conv2dPC pc {
        .src = src,
        .weights = weights,
        .bias = bias,
        .dst = dst,
        .batch = batch,
        .c_in = layer.c_in,
        .h_in = h_in,
        .w_in = w_in,
        .c_out = layer.c_out,
        .h_out = h_out,
        .w_out = w_out,
        .kernel_h = layer.kernel_h,
        .kernel_w = layer.kernel_w,
        .stride = layer.stride,
        .pad = layer.pad,
        .flags = flags,
        .dilation = layer.dilation,
        .groups = layer.groups,
        .stride_w = across.stride,
        .pad_w = across.pad,
        .dilation_w = across.dilation,
        .reserved = 0,
    };
    if (layer.groups == 1 && layer.c_out >= conv2d_tiled_channels) {
        return detail::make_tile_stage(conv2d_tiled_shader, pc,
            detail::groups_for(static_cast<size_t>(batch) * h_out * w_out, tile_extent), detail::groups_for(layer.c_out, tile_extent));
    }
    return detail::make_grid_stage(conv2d_shader, pc, static_cast<size_t>(batch) * layer.c_out * h_out * w_out);
}

/**
 * @brief One nn_conv_transpose dispatch: [batch, c_in, depth, height, width] to [batch, c_out, ...], a plane having a depth of 1 and a sequence a height of 1 too.
 *
 * @param layer Channels, groups and the numbers of each axis.
 * @param src Device address of the input.
 * @param weights Device address of [c_in, c_out / groups, depth, height, width].
 * @param bias Device address of one value per output channel, or 0 for none.
 * @param dst Device address of the result. It must not overlap src.
 * @throws std::invalid_argument When an extent is 0, nothing is left of the result, or the groups do not divide the channels.
 */
[[nodiscard]] inline DependencyStage conv_transpose_stage(const ConvTranspose& layer, uint64_t src, uint64_t weights,
    uint64_t bias, uint64_t dst, uint32_t batch, uint32_t height, uint32_t width, uint32_t depth = 1)
{
    const uint32_t d_out = conv_transpose_length(layer.depth, depth);
    const uint32_t h_out = conv_transpose_length(layer.height, height);
    const uint32_t w_out = conv_transpose_length(layer.width, width);
    if (layer.c_in == 0 || layer.c_out == 0 || batch == 0 || d_out == 0 || h_out == 0 || w_out == 0) {
        detail::refuse("ConvTranspose has no input channels, output channels, batch or output extent");
    }
    if (layer.groups == 0 || layer.c_in % layer.groups != 0 || layer.c_out % layer.groups != 0) {
        detail::refuse("ConvTranspose needs channel counts that are multiples of its groups");
    }
    const auto& d = layer.depth;
    const auto& h = layer.height;
    const auto& w = layer.width;
    const ConvTransposePC pc { .src = src, .weights = weights, .bias = bias, .dst = dst, .batch = batch, .c_in = layer.c_in,
        .c_out = layer.c_out, .groups = layer.groups, .in_extent = { depth, height, width }, .out_extent = { d_out, h_out, w_out },
        .kernel = { d.kernel, h.kernel, w.kernel }, .stride = { d.stride, h.stride, w.stride }, .pad = { d.pad, h.pad, w.pad }, .dilation = { d.dilation, h.dilation, w.dilation },
        .flags = bias != 0 ? 1U : 0U, .reserved = 0 };
    return detail::make_grid_stage(conv_transpose_shader, pc, static_cast<size_t>(batch) * layer.c_out * d_out * h_out * w_out);
}

/**
 * @brief One nn_linear dispatch: a dense layer over every column of [in, n] into [out, n], through shared memory.
 *
 * The same result as conv1d_stage with a kernel of one over n positions, in tiles of 64 by 64, so a layer
 * of a transformer's width over a few hundred tokens does not read its weights once for every output.
 * Up to linear_few_columns columns, such as the one token a model that generates is given, go to nn_linear_rows,
 * which has a workgroup for each output channel.
 *
 * @param in Input channels, the rows of src.
 * @param out Output channels, the rows of dst.
 * @param src Device address of the input, [in, n].
 * @param weights Device address of the weights, [out, in].
 * @param bias Device address of the bias, [out], or 0 for none.
 * @param dst Device address of the output, [out, n]. It must not overlap src.
 * @param n Columns, the positions or tokens.
 * @param activation None, ReLU, sigmoid or GELU, applied to the output.
 * @throws std::invalid_argument When a size is 0 or the activation is another.
 */
[[nodiscard]] inline DependencyStage linear_stage(uint32_t in, uint32_t out, uint64_t src, uint64_t weights,
    uint64_t bias, uint64_t dst, uint32_t n, Activation activation = Activation::None)
{
    if (in == 0 || out == 0 || n == 0) {
        detail::refuse("Linear has no input channels, output channels or columns");
    }
    if (activation > Activation::Gelu) {
        detail::refuse("Linear applies no activation, ReLU, sigmoid or GELU");
    }
    const LinearPC pc {
        .src = src,
        .weights = weights,
        .bias = bias,
        .dst = dst,
        .m = out,
        .n = n,
        .k = in,
        .flags = (bias != 0 ? conv1d_flag_bias : 0U) | (static_cast<uint32_t>(activation) << conv1d_activation_shift),
    };
    if (n <= linear_few_columns) {
        return DependencyStage {
            .config = GpuComputeConfig { .shader_path = linear_rows_shader, .workgroup_size = { linear_rows_workgroup, 1, 1 }, .push_constant_size = sizeof(LinearPC) },
            .stage_fn = [pc](GpuDispatchCore& core) { core.set_push_constants(pc); },
            .explicit_groups = detail::group_grid(static_cast<size_t>(out) * linear_rows_workgroup, linear_rows_workgroup),
        };
    }
    return DependencyStage {
        .config = GpuComputeConfig { .shader_path = linear_shader, .workgroup_size = { 16, 16, 1 }, .push_constant_size = sizeof(LinearPC) },
        .stage_fn = [pc](GpuDispatchCore& core) { core.set_push_constants(pc); },
        .explicit_groups = std::array<uint32_t, 3> { detail::groups_for(n, 64), detail::groups_for(out, 64), 1U },
    };
}

/**
 * @brief One nn_softmax_rows dispatch: the softmax of every row of [rows, extent], in place, one workgroup to a row.
 *
 * The same result as softmax_stage with an inner extent of one, with the invocations of a workgroup reading
 * their row together and reducing it through subgroups, so many long rows, such as the scores of attention, do
 * not each wait on a single invocation.
 *
 * @param data Device address of the matrix, rows of extent values.
 * @throws std::invalid_argument When rows or extent is 0.
 */
[[nodiscard]] inline DependencyStage softmax_rows_stage(uint64_t data, uint32_t rows, uint32_t extent)
{
    if (rows == 0 || extent == 0) {
        detail::refuse("Softmax rows needs at least one row of at least one value");
    }
    const SoftmaxRowsPC pc { .data = data, .rows = rows, .extent = extent };
    return DependencyStage {
        .config = GpuComputeConfig { .shader_path = softmax_rows_shader, .workgroup_size = { softmax_rows_workgroup, 1, 1 }, .push_constant_size = sizeof(SoftmaxRowsPC) },
        .stage_fn = [pc](GpuDispatchCore& core) { core.set_push_constants(pc); },
        .explicit_groups = detail::group_grid(static_cast<size_t>(rows) * softmax_rows_workgroup, softmax_rows_workgroup),
    };
}

/**
 * @brief The nn_normalize dispatch that measures every row of a tensor [outer, extent, inner] along extent.
 *
 * Writes the mean and 1 / sqrt(variance + epsilon) of each (outer, inner) row
 * to stats, two floats per row. The variance is the mean squared deviation.
 * Follow it with normalize_apply_stage.
 *
 * @param src Device address of the tensor.
 * @param stats Device address of the row measures, 2 * outer * inner floats.
 * @param centred False to take the mean for 0, so that a row is then divided by its root mean square.
 * @throws std::invalid_argument When an extent is 0.
 */
[[nodiscard]] inline DependencyStage normalize_stats_stage(uint64_t src, uint64_t stats,
    uint32_t outer, uint32_t extent, uint32_t inner, float epsilon, bool centred = true)
{
    if (outer == 0 || extent == 0 || inner == 0) {
        detail::refuse("Normalize needs an outer, a normalised and an inner extent of at least 1");
    }
    const NormalizePC pc { .src = src, .stats = stats, .weight = 0, .bias = 0, .dst = 0,
        .outer = outer, .extent = extent, .inner = inner, .epsilon = epsilon, .flags = centred ? 0U : normalize_flag_keeps_mean, .reserved = 0 };
    const bool few = static_cast<uint64_t>(outer) * inner <= normalize_few_rows && extent >= normalize_rows_workgroup;
    if (extent >= normalize_long_row || few) {
        return DependencyStage {
            .config = GpuComputeConfig { .shader_path = normalize_rows_shader, .workgroup_size = { normalize_rows_workgroup, 1, 1 }, .push_constant_size = sizeof(NormalizePC) },
            .stage_fn = [pc](GpuDispatchCore& core) { core.set_push_constants(pc); },
            .explicit_groups = detail::group_grid(static_cast<size_t>(outer) * inner * normalize_rows_workgroup, normalize_rows_workgroup),
        };
    }
    return detail::make_grid_stage(normalize_shader, pc, static_cast<size_t>(outer) * inner);
}

/**
 * @brief The nn_normalize dispatch that writes (x - mean) * scale from the measures of normalize_stats_stage.
 *
 * @param src Device address of the tensor.
 * @param stats Device address of the row measures.
 * @param weight Device address of the weight, ignored when affine is None.
 * @param bias Device address of the bias, ignored when affine is None.
 * @param dst Device address of the output, which may be src.
 * @param affine Which index selects the weight and bias.
 * @param activation Applied last. None and Gelu are supported.
 * @throws std::invalid_argument When an extent is 0 or the activation is not supported.
 */
[[nodiscard]] inline DependencyStage normalize_apply_stage(uint64_t src, uint64_t stats, uint64_t weight, uint64_t bias,
    uint64_t dst, uint32_t outer, uint32_t extent, uint32_t inner, NormAffine affine, Activation activation = Activation::None)
{
    if (outer == 0 || extent == 0 || inner == 0) {
        detail::refuse("Normalize needs an outer, a normalised and an inner extent of at least 1");
    }
    if (activation != Activation::None && activation != Activation::Gelu) {
        detail::refuse("Normalize applies no activation or GELU");
    }
    const uint32_t flags = normalize_flag_apply
        | (affine != NormAffine::None ? normalize_flag_affine : 0U)
        | (affine == NormAffine::Outer ? normalize_flag_affine_outer : 0U)
        | (static_cast<uint32_t>(activation) << normalize_activation_shift);
    const NormalizePC pc { .src = src, .stats = stats, .weight = weight, .bias = bias, .dst = dst,
        .outer = outer, .extent = extent, .inner = inner, .epsilon = 0.0F, .flags = flags, .reserved = 0 };
    return detail::make_grid_stage(normalize_shader, pc, static_cast<size_t>(outer) * extent * inner);
}

/**
 * @brief One dispatch of elements_spec: the element-wise sum of two sequences of count floats. dst may be a or b.
 * @throws std::invalid_argument When count is 0.
 */
[[nodiscard]] inline DependencyStage add_stage(uint64_t a, uint64_t b, uint64_t dst, uint32_t count)
{
    if (count == 0) {
        detail::refuse("Add needs at least one element");
    }
    const AddPC pc { .a = a, .b = b, .dst = dst, .count = count, .reserved = 0 };
    return detail::make_grid_stage(elements_config(Arithmetic::Add), pc, count);
}

/**
 * @brief One nn_attention_scores dispatch: scale times the dot product of every query with the keys it may see, per head.
 *
 * q is [heads * dim, time], head h owning channels h * dim onwards. scores is
 * [heads, time, keys], indexed head, query, key. Every run of group queries
 * shares a block of keys columns of k, one block after another. The defaults
 * give self attention: one block of time keys that every query sees.
 *
 * @param keys Keys each query sees, 0 for time.
 * @param group Queries that share a block of keys, 0 for all of them.
 * @param bias Device address of one value per column of k added to its scores, or 0 for none.
 * @param cosine Divide each product by the lengths of its query and key.
 * @param causal Hide from every query the keys after its own position. Every query then has to see the same block.
 * @throws std::invalid_argument When heads, dim or time is 0, or causal comes with more than one block.
 */
[[nodiscard]] inline DependencyStage attention_scores_stage(uint64_t q, uint64_t k, uint64_t scores,
    uint32_t heads, uint32_t dim, uint32_t time, float scale, uint32_t keys = 0, uint32_t group = 0,
    uint64_t bias = 0, bool cosine = false, bool causal = false)
{
    if (heads == 0 || dim == 0 || time == 0) {
        detail::refuse("Attention needs heads, a head width and positions");
    }
    if (causal && group != 0 && group < time) {
        detail::refuse("Causal attention needs every query to see the same keys");
    }
    const uint32_t seen = keys == 0 ? time : keys;
    const AttentionScoresPC pc { .q = q, .k = k, .scores = scores, .bias = bias, .heads = heads, .dim = dim,
        .queries = time, .keys = seen, .group = group == 0 ? time : group,
        .flags = (bias != 0 ? 1U : 0U) | (cosine ? 2U : 0U) | (causal ? 4U : 0U), .scale = scale, .reserved = 0 };
    if (pc.group >= time && bias == 0 && !cosine) {
        return detail::make_tile_stage(attention_scores_tiled_shader, pc,
            detail::groups_for(seen, tile_extent), heads * detail::groups_for(time, tile_extent));
    }
    return detail::make_grid_stage(attention_scores_shader, pc, static_cast<size_t>(heads) * time * seen);
}

/**
 * @brief One nn_softmax dispatch: softmax of a tensor [outer, extent, inner] along extent, in place.
 * @throws std::invalid_argument When an extent is 0.
 */
[[nodiscard]] inline DependencyStage softmax_stage(uint64_t data, uint32_t outer, uint32_t extent, uint32_t inner)
{
    if (outer == 0 || extent == 0 || inner == 0) {
        detail::refuse("Softmax needs an outer, a normalised and an inner extent of at least 1");
    }
    const SoftmaxPC pc { .data = data, .outer = outer, .extent = extent, .inner = inner, .reserved = 0 };
    return detail::make_grid_stage(softmax_shader, pc, static_cast<size_t>(outer) * inner);
}

/**
 * @brief One nn_attention_mix dispatch: the values each query may see mixed by its attention weights.
 *
 * weights is [heads, time, keys] as attention_scores_stage and a softmax over
 * keys leave it. v is [heads * dim, columns], laid out as that stage's keys,
 * and dst is [heads * dim, time].
 *
 * @param keys Values each query sees, 0 for time.
 * @param group Queries that share a block of values, 0 for all of them.
 * @throws std::invalid_argument When heads, dim or time is 0.
 */
[[nodiscard]] inline DependencyStage attention_mix_stage(uint64_t weights, uint64_t v, uint64_t dst,
    uint32_t heads, uint32_t dim, uint32_t time, uint32_t keys = 0, uint32_t group = 0)
{
    if (heads == 0 || dim == 0 || time == 0) {
        detail::refuse("Attention needs heads, a head width and positions");
    }
    const AttentionMixPC pc { .weights = weights, .v = v, .dst = dst, .heads = heads, .dim = dim,
        .queries = time, .keys = keys == 0 ? time : keys, .group = group == 0 ? time : group, .reserved = 0 };
    if (pc.group < time) {
        return detail::make_grid_stage(attention_mix_shader, pc, static_cast<size_t>(heads) * dim * time);
    }
    return detail::make_tile_stage(attention_mix_tiled_shader, pc, detail::groups_for(time, tile_extent), heads * detail::groups_for(dim, tile_extent));
}

/**
 * @brief One nn_frame_audio dispatch: cut a sample stream into overlapping frames, reflect padded on the right.
 *
 * samples holds context + chunks * chunk_size values. Frame n is the context +
 * chunk_size values starting at n * chunk_size, followed by pad values that
 * mirror the frame about its last value without repeating it. pad must be
 * smaller than context + chunk_size.
 *
 * @param samples Device address of the samples.
 * @param frames Device address of the frames, [chunks, frame_audio_length].
 * @throws std::invalid_argument When chunks or chunk_size is 0 or pad is a frame or more.
 */
[[nodiscard]] inline DependencyStage frame_audio_stage(uint64_t samples, uint64_t frames, uint32_t chunks,
    uint32_t chunk_size, uint32_t context, uint32_t pad)
{
    if (chunks == 0 || chunk_size == 0 || pad >= context + chunk_size) {
        detail::refuse("Frame audio needs chunks, a chunk size and a pad smaller than one frame");
    }
    const FrameAudioPC pc { .samples = samples, .frames = frames, .chunks = chunks, .chunk_size = chunk_size, .context = context, .pad = pad };
    return detail::make_stage(frame_audio_shader, element_workgroup, pc,
        detail::groups_for(static_cast<size_t>(chunks) * frame_audio_length(chunk_size, context, pad), element_workgroup));
}

/**
 * @brief One nn_magnitude dispatch: sqrt(re^2 + im^2) of a complex signal stored as two channel halves.
 *
 * src is [batch, 2 * channels, time] with the real parts in the first half of
 * the channels and the imaginary parts in the second. dst is [batch, channels, time].
 *
 * @throws std::invalid_argument When batch, channels or time is 0.
 */
[[nodiscard]] inline DependencyStage magnitude_stage(uint64_t src, uint64_t dst, uint32_t batch,
    uint32_t channels, uint32_t time)
{
    if (batch == 0 || channels == 0 || time == 0) {
        detail::refuse("Magnitude needs a batch, channels and time");
    }
    const MagnitudePC pc { .src = src, .dst = dst, .batch = batch, .channels = channels, .time = time, .reserved = 0 };
    return detail::make_grid_stage(magnitude_shader, pc, static_cast<size_t>(batch) * channels * time);
}

/**
 * @struct RecurrentBuffers
 * @brief Device addresses a recurrent layer works on, for sequences one after another.
 *
 * w_ih is [gates * hidden, width] and w_hh [gates * hidden, hidden], with 4 gates for an
 * Lstm and 3 for a Gru, in PyTorch's order. b_ih and b_hh are one value a row, or both 0
 * for a layer without biases.
 */
struct RecurrentBuffers {
    uint64_t x {}; ///< [sequences, steps, width]
    uint64_t w_ih {};
    uint64_t w_hh {};
    uint64_t b_ih {};
    uint64_t b_hh {};
    uint64_t state {}; ///< h and then c of each sequence for an Lstm, h for a Gru. Read at the start, written at the end
    uint64_t hs {}; ///< Every hidden vector, [sequences, steps, hidden], or as wide as it is projected to
    uint64_t w_hr {}; ///< [projected, hidden] of an Lstm with a projection
};

/**
 * @brief One nn_recurrent dispatch: an LSTM, a GRU or a plain recurrent layer over whole sequences, one workgroup to a sequence.
 * @tparam Cell Lstm, Gru or Rnn.
 * @param cell Its widths and direction.
 * @throws std::invalid_argument When there is no step or sequence, or the hidden width is not from 1 to recurrent_max_hidden.
 */
template <typename Cell>
    requires std::same_as<Cell, Lstm> || std::same_as<Cell, Gru> || std::same_as<Cell, Rnn>
[[nodiscard]] DependencyStage recurrent_stage(const Cell& cell, const RecurrentBuffers& at, uint32_t sequences, uint32_t steps)
{
    if (sequences == 0 || sequences > max_groups_per_axis || steps == 0 || cell.hidden == 0 || cell.hidden > recurrent_max_hidden) {
        detail::refuse("A recurrent layer needs a step, a sequence and a hidden width from 1 to 768");
    }
    uint32_t flags = (at.b_ih != 0 && at.b_hh != 0 ? 1U : 0U) | (cell.reverse ? 2U : 0U) | (std::same_as<Cell, Gru> ? 4U : 0U);
    if constexpr (std::same_as<Cell, Rnn>) {
        flags |= 8U | (cell.relu ? 16U : 0U);
    }
    uint32_t projected = cell.hidden;
    if constexpr (std::same_as<Cell, Lstm>) {
        if (cell.projected != 0) {
            if (cell.projected > cell.hidden || at.w_hr == 0) {
                detail::refuse("A projection is no wider than the hidden width and has a matrix");
            }
            projected = cell.projected;
            flags |= 32U;
        }
    }
    const RecurrentPC pc { .x = at.x, .w_ih = at.w_ih, .w_hh = at.w_hh, .b_ih = at.b_ih, .b_hh = at.b_hh, .state = at.state, .hs = at.hs, .w_hr = at.w_hr,
        .steps = steps, .hidden = cell.hidden, .width = cell.width == 0 ? cell.hidden : cell.width, .flags = flags, .projected = projected, .reserved = 0 };
    return detail::make_stage(recurrent_shader, recurrent_workgroup, pc, sequences);
}

/**
 * @brief One dispatch of map_spec: function(scale * x + shift) of rows runs of inner floats.
 *
 * Run r is read at src + r * src_stride and written at dst + r * dst_stride,
 * both in floats, so the same stage applies a function, copies, crops or places
 * channels. Addresses need only float alignment. dst may be src when the
 * strides are equal.
 *
 * @param first Number some functions read, as Activation says.
 * @param second Another.
 * @throws std::invalid_argument When rows or inner is 0, or a stride is shorter than inner while rows exceed 1.
 */
[[nodiscard]] inline DependencyStage map_stage(uint64_t src, uint64_t dst, uint32_t rows, uint32_t inner,
    uint32_t src_stride, uint32_t dst_stride, Activation function = Activation::None, float scale = 1.0F, float shift = 0.0F,
    float first = 1.0F, float second = 1.0F)
{
    if (rows == 0 || inner == 0) {
        detail::refuse("Map needs at least one run of at least one element");
    }
    if (rows > 1 && (src_stride < inner || dst_stride < inner)) {
        detail::refuse("Map strides must not be shorter than a run");
    }
    const StridedMapPC pc { .src = src, .dst = dst, .rows = rows, .inner = inner, .src_stride = src_stride, .dst_stride = dst_stride,
        .scale = scale, .shift = shift, .first = first, .second = second };
    return detail::make_grid_stage(map_config(function), pc, static_cast<size_t>(rows) * inner);
}

/**
 * @brief One nn_reduce dispatch: [outer, extent, inner] reduced along extent into [outer, inner], times scale.
 *
 * A mean is a Sum with a scale of one over extent.
 *
 * @param op Sum, Max or Min.
 * @throws std::invalid_argument When an extent is 0 or the op is another.
 */
[[nodiscard]] inline DependencyStage reduce_stage(uint64_t src, uint64_t dst, uint32_t outer, uint32_t extent,
    uint32_t inner, Portal::Graphics::KernelOp op, float scale = 1.0F)
{
    using Portal::Graphics::KernelOp;
    if (outer == 0 || extent == 0 || inner == 0) {
        detail::refuse("Reduce needs an outer, a reduced and an inner extent of at least 1");
    }
    if (op != KernelOp::Sum && op != KernelOp::Max && op != KernelOp::Min) {
        detail::refuse("Reduce combines by Sum, Max or Min");
    }
    const ReducePC pc { .src = src, .dst = dst, .outer = outer, .extent = extent, .inner = inner,
        .op = op == KernelOp::Sum ? 0U : (op == KernelOp::Max ? 1U : 2U), .scale = scale, .reserved = 0 };
    return detail::make_grid_stage(reduce_shader, pc, static_cast<size_t>(outer) * inner);
}

/**
 * @brief The dispatches of nn_scan over [outer, extent, inner]: one where a line fits a workgroup, three where it does not.
 * @param work Device address of scan_work floats, not read where that is 0.
 * @param op Sum, Multiply, Max or Min.
 * @param places Where the Max or Min lies, and not its value.
 * @throws std::invalid_argument When an extent is 0 or the op is another.
 */
[[nodiscard]] inline std::vector<DependencyStage> scan_stages(uint64_t src, uint64_t work, uint64_t dst, uint32_t outer, uint32_t extent,
    uint32_t inner, Portal::Graphics::KernelOp op, bool places = false)
{
    using Portal::Graphics::KernelOp;
    if (places && op != KernelOp::Max && op != KernelOp::Min) {
        detail::refuse("Scan gives the places of a Max or a Min alone");
    }
    if (outer == 0 || extent == 0 || inner == 0) {
        detail::refuse("Scan needs an outer, a scanned and an inner extent of at least 1");
    }
    constexpr std::array ops { KernelOp::Sum, KernelOp::Multiply, KernelOp::Max, KernelOp::Min };
    const auto at = std::ranges::find(ops, op);
    if (at == ops.end()) {
        detail::refuse("Scan combines by Sum, Multiply, Max or Min");
    }
    const size_t lines = static_cast<size_t>(outer) * inner;
    const size_t blocks = lines * ((extent + scan_block - 1) / scan_block);
    const auto phase = [&](uint32_t which, size_t groups) {
        const ScanPC pc { .src = src, .carry = work, .dst = dst, .outer = outer, .extent = extent, .inner = inner,
            .op = static_cast<uint32_t>(at - ops.begin()), .phase = which, .places = places ? 1U : 0U };
        auto stage = detail::make_stage(scan_shader, scan_block, pc, 1);
        stage.explicit_groups = detail::group_grid(groups, 1);
        return stage;
    };
    if (extent <= scan_block) {
        return { phase(2, blocks) };
    }
    return { phase(0, blocks), phase(1, detail::groups_for(lines, scan_block)), phase(2, blocks) };
}

/**
 * @brief The dispatches of nn_sort over [outer, extent, inner]: one up to sort_block values a line, and a few for each doubling past that.
 * @param work Device address of sort_work floats, not read where that is 0.
 * @param places Where each value was, and not the value.
 * @throws std::invalid_argument When an extent is 0 or a line holds more than sort_most.
 */
[[nodiscard]] inline std::vector<DependencyStage> sort_stages(uint64_t src, uint64_t work, uint64_t dst, uint32_t outer, uint32_t extent,
    uint32_t inner, bool descending, bool places)
{
    if (outer == 0 || extent == 0 || inner == 0 || extent > sort_most) {
        detail::refuse("Sort needs extents of at least 1, and no more than 16777216 values in a line");
    }
    enum Phase : uint32_t {
        Block,
        Fold,
        Spread,
        Finish
    };
    constexpr uint32_t lanes = 256;
    constexpr uint32_t last = 4;
    const uint32_t size = std::bit_ceil(extent);
    const size_t lines = static_cast<size_t>(outer) * inner;
    const size_t blocks = lines * std::max<uint32_t>(size / sort_block, 1);
    std::vector<DependencyStage> stages;
    const auto add = [&](Phase phase, uint32_t span, bool ends) {
        const SortPC pc { .src = src, .work = work, .dst = dst, .outer = outer, .extent = extent, .inner = inner, .size = size, .span = span,
            .phase = phase, .flags = (descending ? 1U : 0U) | (places ? 2U : 0U) | (ends ? last : 0U), .reserved = 0 };
        stages.push_back(detail::make_stage(sort_shader, lanes, pc, 1));
        stages.back().explicit_groups = phase == Fold || phase == Spread ? detail::group_grid(lines * (size / 2), lanes) : detail::group_grid(blocks, 1);
    };
    add(Block, 0, size <= sort_block);
    for (uint64_t span = 2ULL * sort_block; span <= size; span *= 2) {
        add(Fold, static_cast<uint32_t>(span), false);
        for (uint64_t down = span / 2; down > sort_block; down /= 2) {
            add(Spread, static_cast<uint32_t>(down), false);
        }
        add(Finish, 0, span == size);
    }
    return stages;
}

/**
 * @brief One nn_gather dispatch.
 * @param how What pick_shapes gives for the two shapes.
 * @param places Device address of the places.
 * @throws std::invalid_argument When the result holds nothing.
 */
[[nodiscard]] inline DependencyStage gather_stage(const Picking& how, uint64_t src, uint64_t places, uint64_t dst)
{
    const size_t count = size_t { how.extent[0] } * how.extent[1] * how.extent[2] * how.extent[3];
    if (count == 0 || how.limit == 0) {
        detail::refuse("Gather needs values and places");
    }
    const GatherPC pc { .src = src, .places = places, .dst = dst, .extent = how.extent, .src_stride = how.value_stride, .place_stride = how.place_stride,
        .step = how.step, .limit = how.limit, .count = static_cast<uint32_t>(count), .reserved = 0 };
    return detail::make_grid_stage(gather_shader, pc, count);
}

/**
 * @brief The dispatches of a Scatter of [outer, count, inner] into [outer, extent, inner].
 * @param places Device address of a place for each element, or for each index along the axis.
 * @param outer_places Whether the places differ between outer indices.
 * @param inner_places Whether they differ between inner ones.
 * @param work Device address of as many words as dst has, for the last of equal places. Not read with an op.
 * @throws std::invalid_argument When an extent is 0 or the op is not Sum, Multiply, Max or Min.
 */
[[nodiscard]] inline std::vector<DependencyStage> scatter_stages(std::optional<Portal::Graphics::KernelOp> op, uint64_t src, uint64_t places,
    uint64_t work, uint64_t dst, uint32_t outer, uint32_t extent, uint32_t inner, uint32_t count, bool outer_places, bool inner_places)
{
    using Portal::Graphics::KernelOp;
    if (outer == 0 || extent == 0 || inner == 0 || count == 0) {
        detail::refuse("Scatter needs values, places and something to write over");
    }
    const auto run = [&](uint32_t mode, size_t over) {
        const ScatterPC pc { .src = src, .places = places, .dst = dst, .owner = work, .outer = outer, .extent = extent, .inner = inner, .count = count,
            .mode = mode, .flags = (outer_places ? 1U : 0U) | (inner_places ? 2U : 0U) };
        return detail::make_grid_stage(scatter_shader, pc, over);
    };
    const size_t whole = size_t { outer } * extent * inner;
    const size_t written = size_t { outer } * count * inner;
    if (!op) {
        return { run(0, whole), run(1, written), run(2, whole) };
    }
    switch (*op) {
    case KernelOp::Sum:
        return { run(3, written) };
    case KernelOp::Multiply:
        return { run(4, written) };
    case KernelOp::Max:
        return { run(5, written) };
    case KernelOp::Min:
        return { run(6, written) };
    default:
        detail::refuse("Scatter joins by Sum, Multiply, Max or Min");
    }
}

/**
 * @brief The dispatches of a Fourier over [outer, extent, inner], or [outer, extent, inner, 2] for the way back.
 *
 * One of nn_fourier where a workgroup holds a line, and otherwise a pass of nn_fourier_pass for each power of two.
 *
 * @param extent What the source has along the axis.
 * @param points Samples of the transform.
 * @param complex Take and give complex values, [outer, extent, inner, 2] both ways.
 * @param work Device address of fourier_work floats, not read where that is 0.
 * @throws std::invalid_argument When an extent is 0, or there are more points than a Fourier takes.
 */
[[nodiscard]] inline std::vector<DependencyStage> fourier_stages(uint64_t src, uint64_t work, uint64_t dst, uint32_t outer, uint32_t extent,
    uint32_t inner, uint32_t points, bool inverse, bool complex = false)
{
    if (outer == 0 || extent == 0 || inner == 0 || points == 0) {
        detail::refuse("Fourier needs points and extents of at least 1");
    }
    if (points > (std::has_single_bit(points) ? fourier_most : fourier_any_most)) {
        detail::refuse("Fourier has more points than it takes");
    }
    const uint32_t size = fourier_size(points);
    const size_t lines = static_cast<size_t>(outer) * inner;
    const uint32_t flags = (inverse ? 1U : 0U) | (complex ? 2U : 0U);
    if (fourier_fits_group(points)) {
        const FourierPC pc { .src = src, .dst = dst, .outer = outer, .extent = extent, .inner = inner, .points = points, .size = size, .flags = flags };
        auto stage = detail::make_stage(fourier_shader, 128, pc, 1);
        stage.explicit_groups = detail::group_grid(lines, 1);
        return { std::move(stage) };
    }

    enum Phase : uint32_t {
        Load,
        Filter,
        Pass,
        Multiply,
        Store
    };
    const uint64_t each = 2 * sizeof(float) * lines * size;
    std::array<uint64_t, 2> values { work, work + each };
    std::array<uint64_t, 2> filter { work + 2 * each, work + 2 * each + 2 * sizeof(float) * size };
    const FourierPassPC whole { .src = src, .dst = values[0], .filter = 0, .outer = outer, .extent = extent, .inner = inner, .points = points,
        .size = size, .flags = flags, .span = 0, .phase = Load };

    std::vector<DependencyStage> stages;
    const auto add = [&](const FourierPassPC& pc, size_t invocations, bool concurrent = false) {
        stages.push_back(detail::make_grid_stage(fourier_pass_shader, pc, invocations));
        stages.back().concurrent = concurrent;
    };
    const auto pass = [&](std::array<uint64_t, 2>& between, size_t over, uint32_t span, bool backward, bool concurrent) {
        auto pc = whole;
        pc.src = between[0];
        pc.dst = between[1];
        pc.outer = static_cast<uint32_t>(over);
        pc.inner = 1;
        pc.flags = backward ? 1U : 0U;
        pc.span = span;
        pc.phase = Pass;
        add(pc, over * (size / 2), concurrent);
        std::swap(between[0], between[1]);
    };

    const bool direct = size == points;
    add(whole, lines * size);
    if (!direct) {
        auto pc = whole;
        pc.dst = filter[0];
        pc.phase = Filter;
        add(pc, size, true);
    }
    for (uint32_t span = 1; span < size; span *= 2) {
        pass(values, lines, span, direct && inverse, false);
        if (!direct) {
            pass(filter, 1, span, false, true);
        }
    }
    if (!direct) {
        auto pc = whole;
        pc.src = values[0];
        pc.dst = values[0];
        pc.filter = filter[0];
        pc.phase = Multiply;
        add(pc, lines * size);
        for (uint32_t span = 1; span < size; span *= 2) {
            pass(values, lines, span, true, false);
        }
    }
    auto pc = whole;
    pc.src = values[0];
    pc.dst = dst;
    pc.phase = Store;
    add(pc, lines * (inverse || complex ? points : points / 2 + 1));
    return stages;
}

/**
 * @brief One nn_columns dispatch: columns of one matrix copied to columns of another, row for row.
 * @param layout Which columns, see Columns.
 * @param src Device address of the source, [rows, src_columns].
 * @param dst Device address of the destination, [rows, dst_columns]. It must not overlap src.
 * @param addend Device address of [rows, period] added on the way, read when period is not 0.
 * @throws std::invalid_argument When rows, count or repeat is 0, or a period is given without an addend.
 */
[[nodiscard]] inline DependencyStage columns_stage(const Columns& layout, uint64_t src, uint64_t dst, uint64_t addend = 0)
{
    if (layout.rows == 0 || layout.count == 0 || layout.repeat == 0) {
        detail::refuse("Columns needs rows, a count and a repeat of at least 1");
    }
    if (layout.period != 0 && addend == 0) {
        detail::refuse("Columns has a period but nothing to add");
    }
    const ColumnsPC pc { .src = src, .addend = addend, .dst = dst, .rows = layout.rows, .count = layout.count,
        .src_columns = layout.src_columns, .dst_columns = layout.dst_columns, .src_offset = layout.src_offset,
        .src_step = layout.src_step, .dst_offset = layout.dst_offset, .dst_step = layout.dst_step,
        .repeat = layout.repeat, .period = layout.period };
    return detail::make_grid_stage(columns_shader, pc, static_cast<size_t>(layout.rows) * layout.count);
}

/**
 * @brief One nn_resize dispatch: [channels, height, width] resampled to [channels, out_height, out_width].
 * @param nearest Take the nearest source value below instead of the bilinear one.
 * @param addend Device address of values of the output's shape to add, or 0 for none.
 * @throws std::invalid_argument When an extent is 0.
 */
[[nodiscard]] inline DependencyStage resize_stage(uint32_t channels, uint32_t height, uint32_t width,
    uint32_t out_height, uint32_t out_width, uint64_t src, uint64_t dst, bool nearest = false, uint64_t addend = 0)
{
    if (channels == 0 || height == 0 || width == 0 || out_height == 0 || out_width == 0) {
        detail::refuse("Resize needs channels and two extents on each side");
    }
    const ResizePC pc { .src = src, .addend = addend, .dst = dst, .channels = channels, .height = height,
        .width = width, .out_height = out_height, .out_width = out_width,
        .flags = (nearest ? 1U : 0U) | (addend != 0 ? 2U : 0U) };
    return detail::make_grid_stage(resize_shader, pc, static_cast<size_t>(channels) * out_height * out_width);
}

/**
 * @brief One nn_bin_expectation dispatch: [bins, count] to the value each column expects.
 *
 * Row k stands for first + k * step_size and weighs its value, at least 0, plus floor_weight.
 *
 * @throws std::invalid_argument When there are no bins or no columns, or floor_weight is not above 0.
 */
[[nodiscard]] inline DependencyStage bin_expectation_stage(uint64_t src, uint64_t dst, uint32_t bins, uint32_t count,
    float first, float step_size, float floor_weight)
{
    if (bins == 0 || count == 0 || !(floor_weight > 0.0F)) {
        detail::refuse("Bin expectation needs bins, columns and a floor weight above 0");
    }
    const BinExpectationPC pc { .src = src, .dst = dst, .bins = bins, .count = count, .first = first,
        .step_size = step_size, .floor_weight = floor_weight, .reserved = 0 };
    return detail::make_grid_stage(bin_expectation_shader, pc, count);
}

/**
 * @brief One nn_feature_sum dispatch: the unit direction of each column of [channels, stride] added to [channels, count].
 *
 * first starts the sum over, writing the directions without adding.
 *
 * @throws std::invalid_argument When there are no channels or columns, or stride is below count.
 */
[[nodiscard]] inline DependencyStage feature_sum_stage(uint64_t src, uint64_t sum, uint32_t channels, uint32_t count,
    uint32_t stride, bool first)
{
    if (channels == 0 || count == 0 || stride < count) {
        detail::refuse("Feature sum needs channels, columns and a stride that holds them");
    }
    const FeatureSumPC pc { .src = src, .sum = sum, .channels = channels, .count = count, .stride = stride, .first = first ? 1U : 0U };
    return detail::make_grid_stage(feature_sum_shader, pc, count);
}

/**
 * @brief One nn_feature_departure dispatch: 1 minus the best cosine similarity of each cell to the summed cells within reach.
 *
 * @throws std::invalid_argument When there are no channels or cells, or stride is below the cell count.
 */
[[nodiscard]] inline DependencyStage feature_departure_stage(uint64_t src, uint64_t sum, uint64_t dst, uint32_t channels,
    uint32_t width, uint32_t height, uint32_t stride, uint32_t reach)
{
    if (channels == 0 || width == 0 || height == 0 || stride < static_cast<uint64_t>(width) * height) {
        detail::refuse("Feature departure needs channels, cells and a stride that holds them");
    }
    const FeatureDeparturePC pc { .src = src, .sum = sum, .dst = dst, .channels = channels, .width = width,
        .height = height, .stride = stride, .reach = reach, .reserved = 0 };
    return detail::make_grid_stage(feature_departure_shader, pc, static_cast<size_t>(width) * height);
}

/**
 * @brief One nn_max_pool dispatch over [channels, height, width].
 *
 * The output extents are (extent + 2 * pad - kernel) / stride + 1.
 *
 * @throws std::invalid_argument When an extent, the kernel or the stride is 0, or the window does not fit.
 */
[[nodiscard]] inline DependencyStage max_pool_stage(uint32_t channels, uint32_t height, uint32_t width,
    uint32_t kernel, uint32_t stride, uint32_t pad, uint64_t src, uint64_t dst)
{
    if (channels == 0 || height == 0 || width == 0 || kernel == 0 || stride == 0
        || height + 2 * pad < kernel || width + 2 * pad < kernel) {
        detail::refuse("Max pool needs channels, extents, a stride and a window that fits");
    }
    const uint32_t out_height = (height + 2 * pad - kernel) / stride + 1;
    const uint32_t out_width = (width + 2 * pad - kernel) / stride + 1;
    const MaxPoolPC pc { .src = src, .dst = dst, .channels = channels, .height = height, .width = width,
        .out_height = out_height, .out_width = out_width, .kernel = kernel, .stride = stride, .pad = pad };
    return detail::make_grid_stage(max_pool_shader, pc, static_cast<size_t>(channels) * out_height * out_width);
}

namespace detail {

    template <typename Axis>
    [[nodiscard]] WindowAxisPC window_axis(const Axis& axis, uint32_t extent, bool rounds_up = false)
    {
        const uint32_t made = window_length(axis, extent, rounds_up);
        if (made == 0) {
            refuse("A window over a volume does not fit it");
        }
        return { .extent = extent, .made = made, .kernel = axis.kernel, .stride = axis.stride, .pad = axis.pad, .dilation = axis.dilation };
    }

}

/**
 * @brief One nn_conv3d dispatch: [batch, c_in, depth, height, width] to [batch, c_out, ...], each axis as window_length says.
 * @param extents Depth, height and width of the input.
 * @throws std::invalid_argument When the layer or the batch is empty, a window does not fit, or the groups do not divide the channels.
 */
[[nodiscard]] inline DependencyStage conv3d_stage(const Conv3d& layer, uint64_t src, uint64_t weights, uint64_t bias, uint64_t dst,
    uint32_t batch, const std::array<uint32_t, 3>& extents)
{
    if (layer.c_in == 0 || layer.c_out == 0 || batch == 0 || layer.groups == 0 || layer.c_in % layer.groups != 0 || layer.c_out % layer.groups != 0) {
        detail::refuse("Conv3d needs a batch and channel counts that are multiples of its groups");
    }
    if (layer.activation > Activation::Gelu) {
        detail::refuse("Conv3d applies no activation, ReLU, sigmoid or GELU");
    }
    const Conv3dPC pc { .src = src, .weights = weights, .bias = bias, .dst = dst, .batch = batch, .c_in = layer.c_in, .c_out = layer.c_out, .groups = layer.groups,
        .flags = (bias != 0 ? conv1d_flag_bias : 0U) | (static_cast<uint32_t>(layer.activation) << conv1d_activation_shift),
        .depth = detail::window_axis(layer.depth, extents[0]), .height = detail::window_axis(layer.height, extents[1]),
        .width = detail::window_axis(layer.width, extents[2]), .reserved = 0 };
    return detail::make_grid_stage(conv3d_shader, pc, static_cast<size_t>(batch) * layer.c_out * pc.depth.made * pc.height.made * pc.width.made);
}

/**
 * @brief One nn_pool dispatch over [channels, depth, height, width].
 * @param extents Depth, height and width of the input.
 * @throws std::invalid_argument When there are no channels or a window does not fit.
 */
[[nodiscard]] inline DependencyStage pool_stage(const Pool& layer, uint64_t src, uint64_t dst, uint32_t channels, const std::array<uint32_t, 3>& extents)
{
    if (channels == 0) {
        detail::refuse("Pool needs channels");
    }
    const PoolPC pc { .src = src, .dst = dst, .channels = channels, .flags = (layer.average ? 1U : 0U) | (layer.counts_padding ? 2U : 0U),
        .depth = detail::window_axis(layer.depth, extents[0], layer.rounds_up), .height = detail::window_axis(layer.height, extents[1], layer.rounds_up),
        .width = detail::window_axis(layer.width, extents[2], layer.rounds_up) };
    return detail::make_grid_stage(pool_shader, pc, static_cast<size_t>(channels) * pc.depth.made * pc.height.made * pc.width.made);
}

/**
 * @brief One nn_pixel_shuffle dispatch: [channels * factor * factor, height, width] to
 *        [channels, height * factor, width * factor].
 * @param addend Device address of values of the output's shape to add, or 0 for none.
 * @throws std::invalid_argument When an extent or the factor is 0.
 */
[[nodiscard]] inline DependencyStage pixel_shuffle_stage(uint32_t channels, uint32_t height, uint32_t width,
    uint32_t factor, uint64_t src, uint64_t dst, uint64_t addend = 0)
{
    if (channels == 0 || height == 0 || width == 0 || factor == 0) {
        detail::refuse("Pixel shuffle needs channels, extents and a factor");
    }
    const PixelShufflePC pc { .src = src, .addend = addend, .dst = dst, .channels = channels, .height = height,
        .width = width, .factor = factor, .flags = addend != 0 ? 1U : 0U, .reserved = 0 };
    return detail::make_grid_stage(pixel_shuffle_shader, pc,
        static_cast<size_t>(channels) * height * factor * width * factor);
}

/**
 * @brief One nn_rotate dispatch: pairs of [outer, extent, inner], one from each half of extent, each turned by an angle.
 * @param cosines Device address of [extent, inner], the same for every outer index.
 * @param sines Device address of the same.
 * @param dst Device address of the output, which may not be src.
 * @throws std::invalid_argument When an extent is 0 or the one that is halved is odd.
 */
[[nodiscard]] inline DependencyStage rotate_stage(uint64_t src, uint64_t cosines, uint64_t sines, uint64_t dst, uint32_t outer, uint32_t extent, uint32_t inner)
{
    if (outer == 0 || extent == 0 || inner == 0 || extent % 2 != 0) {
        detail::refuse("Rotate needs extents of at least 1, and an even one to halve");
    }
    const RotatePC pc { .src = src, .cosines = cosines, .sines = sines, .dst = dst, .outer = outer, .extent = extent, .inner = inner, .reserved = 0 };
    return detail::make_grid_stage(rotate_shader, pc, static_cast<size_t>(outer) * extent * inner);
}

/**
 * @brief One nn_sample_points dispatch: every channel of [channels, height, width] read bilinearly at count points.
 * @param points Device address of x then y for each point, normalised to the plane.
 * @param dst Device address of [channels, count].
 * @throws std::invalid_argument When an extent or the count is 0.
 */
[[nodiscard]] inline DependencyStage sample_points_stage(uint32_t channels, uint32_t height, uint32_t width,
    uint32_t count, uint64_t src, uint64_t points, uint64_t dst)
{
    if (channels == 0 || height == 0 || width == 0 || count == 0) {
        detail::refuse("Sample points needs channels, extents and points");
    }
    const SamplePointsPC pc { .src = src, .points = points, .dst = dst, .channels = channels,
        .height = height, .width = width, .count = count };
    return detail::make_grid_stage(sample_points_shader, pc, static_cast<size_t>(channels) * count);
}

/**
 * @brief One nn_grid_sample dispatch: [batch, channels, ...extents] read at the places of [batch, ...out, 2], or 3 for a volume.
 * @param places Device address of x then y, and then z for a volume, for each result, from -1 to 1.
 * @param dst Device address of [batch, channels, ...out]. It must not overlap the others.
 * @param extents Depth, height and width. The depth of a plane is 0.
 * @param out Depth, height and width of the result. The depth of a plane is 0.
 * @throws std::invalid_argument When an extent of a plane is 0, the edge wraps around, or a volume is read by a cubic.
 */
[[nodiscard]] inline DependencyStage grid_sample_stage(const GridSample& layer, uint64_t src, uint64_t places, uint64_t dst,
    uint32_t batch, uint32_t channels, const std::array<uint32_t, 3>& extents, const std::array<uint32_t, 3>& out)
{
    const auto [depth, height, width] = extents;
    const auto [out_depth, out_height, out_width] = out;
    const bool volume = depth != 0;
    if (batch == 0 || channels == 0 || height == 0 || width == 0 || out_height == 0 || out_width == 0 || volume != (out_depth != 0)
        || layer.edge == PadEdge::Wrap || (layer.cubic && (layer.nearest || volume))) {
        detail::refuse("Grid sample needs channels, extents, places, and an edge that does not wrap");
    }
    const uint32_t edge = layer.edge == PadEdge::Value ? 0U : (layer.edge == PadEdge::Hold ? 1U : 2U);
    const GridSamplePC pc { .src = src, .places = places, .dst = dst, .batch = batch, .channels = channels, .height = height, .width = width,
        .out_height = out_height, .out_width = out_width, .flags = (layer.nearest ? 1U : 0U) | (layer.aligned ? 2U : 0U) | (edge << 2U) | (layer.cubic ? 16U : 0U) | (volume ? 32U : 0U),
        .depth = std::max(depth, 1U), .out_depth = std::max(out_depth, 1U), .reserved = 0 };
    return detail::make_grid_stage(grid_sample_shader, pc, static_cast<size_t>(batch) * channels * pc.out_depth * out_height * out_width);
}

/**
 * @brief One nn_largest dispatch: the largest values of each row of [rows, extent], or where they lie, as [rows, keep].
 * @throws std::invalid_argument When rows or keep is 0, or keep exceeds largest_most or extent.
 */
[[nodiscard]] inline DependencyStage largest_stage(const Largest& layer, uint64_t src, uint64_t dst, uint32_t rows, uint32_t extent)
{
    if (rows == 0 || layer.keep == 0 || layer.keep > largest_most || layer.keep > extent) {
        detail::refuse("Largest needs rows, and to keep from 1 to 32 values and no more than there are");
    }
    const LargestPC pc { .src = src, .dst = dst, .rows = rows, .extent = extent, .keep = layer.keep, .places = layer.places ? 1U : 0U };
    return detail::make_grid_stage(largest_shader, pc, static_cast<size_t>(rows) * element_workgroup);
}

/**
 * @brief One nn_refine_peaks dispatch: the peak of each row of [rows, height, width] refined below its cell.
 *
 * @param scores Device address of the maps.
 * @param points Device address of x then y for each row, the centre of its largest cell, as add_top_points gives.
 * @param refined Device address of x, y in cells and the peak value for each row.
 * @throws std::invalid_argument When rows or an extent is 0.
 */
[[nodiscard]] inline DependencyStage refine_peaks_stage(uint32_t rows, uint32_t height, uint32_t width,
    uint64_t scores, uint64_t points, uint64_t refined)
{
    if (rows == 0 || height == 0 || width == 0) {
        detail::refuse("Peak refinement needs rows and extents");
    }
    const RefinePeaksPC pc { .scores = scores, .points = points, .dst = refined, .rows = rows, .height = height, .width = width, .reserved = 0 };
    return detail::make_stage(refine_peaks_shader, 1, pc, rows);
}

/**
 * @brief One nn_deform_attention dispatch: each query reads a few places of every level around its reference.
 * @param layout The shapes, see DeformAttention.
 * @param value Device address of the projected values, [heads * dim, cells of every level].
 * @param offsets Device address of [heads * levels * points * 2, queries].
 * @param logits Device address of [heads * levels * points, queries].
 * @param reference Device address of x then y for each query, normalised.
 * @param dst Device address of [heads * dim, queries].
 * @throws std::invalid_argument When a size is 0 or there are more levels than deform_levels.
 */
[[nodiscard]] inline DependencyStage deform_attention_stage(const DeformAttention& layout, uint64_t value,
    uint64_t offsets, uint64_t logits, uint64_t reference, uint64_t dst)
{
    if (layout.heads == 0 || layout.dim == 0 || layout.queries == 0 || layout.points == 0
        || layout.levels == 0 || layout.levels > deform_levels || layout.cells() == 0) {
        detail::refuse("Deformable attention needs heads, queries, points and from 1 to 4 levels with cells");
    }
    DeformAttentionPC pc { .value = value, .offsets = offsets, .logits = logits, .reference = reference, .dst = dst,
        .heads = layout.heads, .dim = layout.dim, .queries = layout.queries, .values = layout.cells(),
        .levels = layout.levels, .points = layout.points, .extent = {} };
    for (uint32_t level = 0; level < layout.levels; ++level) {
        pc.extent[2UL * level] = layout.widths[level];
        pc.extent[2UL * level + 1] = layout.heights[level];
    }
    return detail::make_grid_stage(deform_attention_shader, pc,
        static_cast<size_t>(layout.heads) * layout.dim * layout.queries);
}

/**
 * @brief One nn_permute dispatch: a tensor written with its axes in another order.
 * @param layout The order: axis i of the result is axis order[i] of the source.
 * @param shape Sizes of the source, up to permute_max_axes of them.
 * @param src Device address of the source.
 * @param dst Device address of the result. It must not overlap src.
 * @throws std::invalid_argument When an extent is 0 or the order does not name each axis once.
 */
[[nodiscard]] inline DependencyStage permute_stage(const Permute& layout, std::span<const uint64_t> shape, uint64_t src, uint64_t dst)
{
    const size_t rank = shape.size();
    std::array<uint32_t, permute_max_axes> strides {};
    size_t count = 1;
    if (rank == 0 || rank > permute_max_axes || layout.order.size() != rank) {
        detail::refuse("Permute needs an order for each of 1 to 4 axes");
    }
    for (size_t axis = rank; axis-- > 0;) {
        strides[axis] = static_cast<uint32_t>(count);
        count *= shape[axis];
    }
    PermutePC pc { .src = src, .dst = dst, .extent = { 1, 1, 1, 1 }, .stride = {}, .count = static_cast<uint32_t>(count), .reserved = 0 };
    uint32_t named = 0;
    for (size_t axis = 0; axis < rank; ++axis) {
        const uint32_t from = layout.order[axis];
        if (from >= rank || (named & (1U << from)) != 0U || shape[from] == 0) {
            detail::refuse("Permute names each axis once, and every axis has at least one element");
        }
        named |= 1U << from;
        pc.extent[permute_max_axes - rank + axis] = static_cast<uint32_t>(shape[from]);
        pc.stride[permute_max_axes - rank + axis] = strides[from];
    }
    return detail::make_grid_stage(permute_shader, pc, count);
}

/**
 * @brief One dispatch of combine_spec: two tensors combined element by element, an extent of 1 repeated to fit the other.
 * @param op What becomes of two elements.
 * @param a Device address of the first.
 * @param a_shape Sizes of the first.
 * @param b Device address of the second.
 * @param b_shape Sizes of the second, lined up with the first at the last axis.
 * @param dst Device address of the result. It may be a or b where that one has as many elements as the result.
 * @param value What Fill puts where b is not 0.
 * @throws std::invalid_argument When pair_shapes finds no pairing or an extent is 0.
 */
[[nodiscard]] inline DependencyStage combine_stage(Arithmetic op, uint64_t a, std::span<const uint64_t> a_shape,
    uint64_t b, std::span<const uint64_t> b_shape, uint64_t dst, float value = 0.0F)
{
    const auto pairing = pair_shapes(a_shape, b_shape);
    if (!pairing) {
        detail::refuse("Combine needs extents that agree or are 1, over at most 4 runs of axes that repeat alike");
    }
    const uint64_t count = std::accumulate(pairing->shape.begin(), pairing->shape.end(), uint64_t { 1 }, std::multiplies<> {});
    if (count == 0) {
        detail::refuse("Combine needs at least one element");
    }
    const StridedPairPC pc { .a = a, .b = b, .dst = dst, .extent = pairing->extent, .a_stride = pairing->a_stride,
        .b_stride = pairing->b_stride, .count = static_cast<uint32_t>(count), .value = value };
    return detail::make_grid_stage(combine_config(op), pc, count);
}

/**
 * @brief One nn_lookup dispatch: rows of a table [rows, width] picked by number, as the columns of [width, count].
 * @param layer Rows and width of the table.
 * @param table Device address of the table.
 * @param picks Device address of count whole numbers as floats. One that names no row gives a column that is not a number.
 * @param dst Device address of the result. It must not overlap picks.
 * @throws std::invalid_argument When rows, width or count is 0.
 */
[[nodiscard]] inline DependencyStage lookup_stage(const Lookup& layer, uint64_t table, uint64_t picks, uint64_t dst, uint32_t count)
{
    if (layer.rows == 0 || layer.width == 0 || count == 0) {
        detail::refuse("Lookup needs rows, a width and at least one number");
    }
    const LookupPC pc { .table = table, .picks = picks, .dst = dst, .rows = layer.rows, .width = layer.width, .count = count, .reserved = 0 };
    return detail::make_grid_stage(lookup_shader, pc, static_cast<size_t>(layer.width) * count);
}

/**
 * @brief The same stage over weights in half precision, two to a 32-bit word with the earlier in its low bits.
 *
 * Only how the weights are stored changes. The kernel widens each as it reads it and computes in float32, and
 * the bias, the input and the result stay float32.
 *
 * @param stage What linear_stage, conv1d_stage, conv2d_stage or lookup_stage gave.
 * @throws std::invalid_argument For a stage of any other kernel.
 */
[[nodiscard]] inline DependencyStage with_half_weights(DependencyStage stage)
{
    static constexpr std::array kernels { linear_shader, linear_rows_shader, conv1d_shader, conv2d_shader, conv2d_tiled_shader, lookup_shader };
    auto& path = stage.config.shader_path;
    if (!std::ranges::contains(kernels, std::string_view(path), [](const char* kernel) { return std::string_view(kernel); })) {
        detail::refuse("Weights in half precision are read by Linear, Conv1d, Conv2d and Lookup");
    }
    path.insert(path.find('.'), "_half");
    return stage;
}

/**
 * @brief One nn_groups dispatch: the workgroups of a later stage, whose indirect_groups they are, from a count on the device.
 * @param pc Device addresses of the count, a float, and of three uint32, and how a row is made of invocations.
 */
[[nodiscard]] inline DependencyStage groups_stage(const GroupsPC& pc)
{
    return detail::make_stage(groups_shader, 1, pc, 1);
}

/**
 * @brief One dispatch of a kernel written as a ShaderSpec, for a step or a stage of a program's own.
 *
 * @code
 * const SpecKernel doubled(ShaderSpec::Assemble {}
 *         .addressed()
 *         .ssbo("from", BindingDirection::Input, GpuDataFormat::FLOAT32)
 *         .ssbo("to", BindingDirection::Output, GpuDataFormat::FLOAT32)
 *         .pc("count", GpuDataFormat::UINT32)
 *         .pc("gain")
 *         .kernel(MF_KERNEL([](float* from, float* to, uint count, float gain, uint i) {
 *             if (i < count)
 *                 to[i] = from[i] * gain;
 *         }))
 *         .build());
 * stages.push_back(kernel_stage(doubled, { source, result }, count, count, 2.0F));
 * @endcode
 *
 * @param kernel The kernel, made once and kept.
 * @param addresses A device address for each buffer, in the order the spec declares them.
 * @param invocations How far i counts. The last workgroup runs past it, so the kernel compares i with a count of its own.
 * @param fields The push constants, in the order and of the types the spec declares.
 * @throws std::invalid_argument When the addresses or fields are not those of the spec, or its workgroup is not along x.
 */
template <typename... Fields>
    requires((std::same_as<Fields, float> || std::same_as<Fields, uint32_t> || std::same_as<Fields, int32_t>) && ...)
[[nodiscard]] DependencyStage kernel_stage(const SpecKernel& kernel, std::span<const uint64_t> addresses, size_t invocations, Fields... fields)
{
    using Kakshya::GpuDataFormat;
    const std::array<GpuDataFormat, sizeof...(Fields)> formats { (std::same_as<Fields, float> ? GpuDataFormat::FLOAT32 : std::same_as<Fields, uint32_t> ? GpuDataFormat::UINT32 : GpuDataFormat::INT32)... };
    kernel.check(addresses.size(), formats);
    const std::array<uint32_t, sizeof...(Fields)> words { std::bit_cast<uint32_t>(fields)... };
    const uint32_t local = kernel.spec().workgroup_size[0];
    return DependencyStage {
        .config = kernel.config(),
        .stage_fn = [push = addressed_push(addresses, words)](GpuDispatchCore& core) { core.set_push_constants(push.data(), push.size()); },
        .explicit_groups = detail::group_grid(invocations, local),
    };
}

/** @brief As above, with the addresses written in place. */
template <typename... Fields>
[[nodiscard]] DependencyStage kernel_stage(const SpecKernel& kernel, std::initializer_list<uint64_t> addresses, size_t invocations, Fields... fields)
{
    return kernel_stage(kernel, std::span<const uint64_t>(addresses.begin(), addresses.size()), invocations, fields...);
}

/**
 * @brief One nn_positions dispatch: 0, 1, 2 and on.
 * @throws std::invalid_argument When count is 0.
 */
[[nodiscard]] inline DependencyStage positions_stage(uint64_t dst, uint32_t count)
{
    if (count == 0) {
        detail::refuse("Positions needs at least one element");
    }
    return detail::make_grid_stage(positions_shader, PositionsPC { .dst = dst, .count = count, .reserved = 0 }, count);
}

/**
 * @brief One nn_pad dispatch: [outer, extent, inner] to [outer, before + extent + after, inner].
 * @param layer What lies past the ends. Its axis is not read.
 * @param dst Device address of the result. It must not overlap src.
 * @throws std::invalid_argument When an extent is 0, or the edge reaches past what the tensor has to give.
 */
[[nodiscard]] inline DependencyStage pad_stage(const Pad& layer, uint64_t src, uint64_t dst, uint32_t outer, uint32_t extent, uint32_t inner)
{
    if (outer == 0 || extent == 0 || inner == 0) {
        detail::refuse("Pad needs an outer, a padded and an inner extent of at least 1");
    }
    const uint32_t reach = std::max(layer.before, layer.after);
    if ((layer.edge == PadEdge::Mirror && reach >= extent) || (layer.edge == PadEdge::Wrap && reach > extent)) {
        detail::refuse("Pad reaches further than the tensor has elements to give");
    }
    const uint32_t padded = layer.before + extent + layer.after;
    const PadPC pc { .src = src, .dst = dst, .outer = outer, .extent = extent, .inner = inner, .before = layer.before,
        .padded = padded, .edge = static_cast<uint32_t>(layer.edge), .value = layer.value, .reserved = 0 };
    return detail::make_grid_stage(pad_shader, pc, static_cast<size_t>(outer) * padded * inner);
}

} // namespace MayaFlux::Yantra::TensorKernels
