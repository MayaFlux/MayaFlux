#pragma once

#include "MayaFlux/Journal/Archivist.hpp"

/**
 * @file Layers.hpp
 * @brief Descriptions of the layers the tensor kernels run, and their output sizes.
 */

namespace MayaFlux::Yantra::TensorKernels {

/**
 * @enum Activation
 * @brief A pointwise function. Convolutions and normalisations apply it to their output and take
 * None to Gelu; map_stage applies any of them.
 */
enum class Activation : uint8_t {
    None,
    Relu,
    Sigmoid,
    Gelu,
    Log,
    Exp
};

/**
 * @struct Conv1d
 * @brief One convolution layer over [batch, c_in, t_in], with weights [c_out, c_in, kernel].
 *
 * The input is zero padded by pad on both sides, tap k reads dilation * k
 * samples past the window start, and windows advance by stride. relu_input
 * applies ReLU to the input before the weights.
 */
struct Conv1d {
    uint32_t c_in {};
    uint32_t c_out {};
    uint32_t kernel {};
    uint32_t stride { 1 };
    uint32_t pad { 0 };
    uint32_t dilation { 1 };
    bool relu_input { false };
    Activation activation { Activation::None };
};

/**
 * @struct GroupedConv1d
 * @brief One grouped convolution layer over [batch, c_in, t_in], with weights [c_out, c_in / groups, kernel].
 *
 * The channels are split into groups equal runs and each output channel reads
 * only the input channels of its own run. The input is zero padded by pad on
 * both sides and windows advance by stride. trim drops that many outputs from
 * the end.
 */
struct GroupedConv1d {
    uint32_t c_in {};
    uint32_t c_out {};
    uint32_t kernel {};
    uint32_t groups { 1 };
    uint32_t stride { 1 };
    uint32_t pad { 0 };
    uint32_t trim { 0 };
    Activation activation { Activation::None };
};

/**
 * @struct Conv2d
 * @brief One two dimensional convolution layer over [batch, c_in, h_in, w_in], with weights [c_out, c_in / groups, kernel_h, kernel_w].
 *
 * The input is zero padded by pad on every side, tap (ky, kx) reads dilation * ky
 * rows and dilation * kx columns past the window start, and windows advance by
 * stride along both axes. Each output channel reads only the input channels of its
 * own group, so groups equal to both channel counts is a depthwise convolution.
 * A patch embedding is the layer whose kernel and stride are the patch size.
 */
struct Conv2d {
    uint32_t c_in {};
    uint32_t c_out {};
    uint32_t kernel_h {};
    uint32_t kernel_w {};
    uint32_t groups { 1 };
    uint32_t stride { 1 };
    uint32_t pad { 0 };
    uint32_t dilation { 1 };
    Activation activation { Activation::None };
};

/**
 * @struct TransformerBuffers
 * @brief Device addresses a pre-norm transformer block works in.
 *
 * hidden holds the tokens, width rows of one value per token, and is read and
 * written. The others are scratch: normed, query, key and value of the same
 * size, stats of 2 values per token, scores of heads * tokens * tokens and
 * expanded of the feed forward width times the tokens.
 */
struct TransformerBuffers {
    uint64_t hidden {};
    uint64_t normed {};
    uint64_t stats {};
    uint64_t query {};
    uint64_t key {};
    uint64_t value {};
    uint64_t scores {};
    uint64_t expanded {};
};

/**
 * @enum NormAffine
 * @brief Which index selects the weight and bias applied after a normalisation.
 */
enum class NormAffine : uint8_t {
    None, ///< No weight or bias
    Along, ///< The position along the normalised axis, as layer normalisation does
    Outer ///< The outer index, as a per channel normalisation over time does
};

namespace detail {

    [[noreturn]] inline void refuse(std::string_view message)
    {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "{}", message);
    }

}

/**
 * @brief Output length of a convolution, 0 when the window does not fit the padded input.
 * @param layer The layer. Kernel, stride and dilation must be at least 1.
 * @param t_in Input length.
 * @throws std::invalid_argument When kernel, stride or dilation is 0.
 */
[[nodiscard]] inline uint32_t conv1d_length(const Conv1d& layer, uint32_t t_in)
{
    if (layer.kernel == 0 || layer.stride == 0 || layer.dilation == 0) {
        detail::refuse("Conv1d needs a kernel, stride and dilation of at least 1");
    }
    const uint64_t span = static_cast<uint64_t>(layer.dilation) * (layer.kernel - 1U) + 1U;
    const uint64_t padded = static_cast<uint64_t>(t_in) + 2ULL * layer.pad;
    return padded < span ? 0U : static_cast<uint32_t>((padded - span) / layer.stride + 1U);
}

/**
 * @brief Output length of a grouped convolution after its trim, 0 when nothing is left.
 * @param layer The layer. Kernel, stride and groups must be at least 1.
 * @param t_in Input length.
 * @throws std::invalid_argument When kernel, stride or groups is 0.
 */
[[nodiscard]] inline uint32_t grouped_conv1d_length(const GroupedConv1d& layer, uint32_t t_in)
{
    if (layer.kernel == 0 || layer.stride == 0 || layer.groups == 0) {
        detail::refuse("Grouped Conv1d needs a kernel, stride and groups of at least 1");
    }
    const uint64_t padded = static_cast<uint64_t>(t_in) + 2ULL * layer.pad;
    if (padded < layer.kernel) {
        return 0U;
    }
    const uint64_t full = (padded - layer.kernel) / layer.stride + 1U;
    return full > layer.trim ? static_cast<uint32_t>(full - layer.trim) : 0U;
}

/**
 * @brief Output extent of a two dimensional convolution along one axis, 0 when the window does not fit the padded input.
 * @param layer The layer. Kernel, stride, dilation and groups must be at least 1.
 * @param kernel The layer's kernel extent along this axis.
 * @param extent Input extent along this axis.
 * @throws std::invalid_argument When kernel, stride, dilation or groups is 0.
 */
[[nodiscard]] inline uint32_t conv2d_length(const Conv2d& layer, uint32_t kernel, uint32_t extent)
{
    if (kernel == 0 || layer.stride == 0 || layer.dilation == 0 || layer.groups == 0) {
        detail::refuse("Conv2d needs a kernel, stride, dilation and groups of at least 1");
    }
    const uint64_t span = static_cast<uint64_t>(layer.dilation) * (kernel - 1U) + 1U;
    const uint64_t padded = static_cast<uint64_t>(extent) + 2ULL * layer.pad;
    return padded < span ? 0U : static_cast<uint32_t>((padded - span) / layer.stride + 1U);
}

/**
 * @brief Length of one frame nn_frame_audio writes.
 */
[[nodiscard]] constexpr uint32_t frame_audio_length(uint32_t chunk_size, uint32_t context, uint32_t pad)
{
    return context + chunk_size + pad;
}

/** Most levels deform_attention_stage reads. */
inline constexpr uint32_t deform_levels = 4;

/**
 * @struct Columns
 * @brief Which columns nn_columns copies: for j below count, destination column
 *        dst_offset + j * dst_step takes source column src_offset + (j / repeat) * src_step.
 */
struct Columns {
    uint32_t rows {};
    uint32_t count {};
    uint32_t src_columns {};
    uint32_t dst_columns {};
    uint32_t src_offset { 0 };
    uint32_t src_step { 1 };
    uint32_t dst_offset { 0 };
    uint32_t dst_step { 1 };
    uint32_t repeat { 1 };
    uint32_t period { 0 };
};

/**
 * @struct DeformAttention
 * @brief The shapes of one multi-scale deformable attention: heads of dim channels, and for
 *        every query points places in each of levels planes of widths[l] by heights[l] cells.
 */
struct DeformAttention {
    uint32_t heads {};
    uint32_t dim {};
    uint32_t queries {};
    uint32_t points {};
    uint32_t levels {};
    std::array<uint32_t, deform_levels> widths {};
    std::array<uint32_t, deform_levels> heights {};

    /** @brief Cells of every level together. */
    [[nodiscard]] constexpr uint32_t cells() const noexcept
    {
        uint32_t total = 0;
        for (uint32_t level = 0; level < levels && level < deform_levels; ++level) {
            total += widths[level] * heights[level];
        }
        return total;
    }
};

/** Widest hidden state an Lstm has. */
inline constexpr uint32_t lstm_max_hidden = 256;

} // namespace MayaFlux::Yantra::TensorKernels
