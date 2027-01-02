#pragma once

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Portal/Graphics/ShaderSpec.hpp"

/**
 * @file Layers.hpp
 * @brief Descriptions of the layers the tensor kernels run, and their output sizes.
 */

namespace MayaFlux::Yantra::TensorKernels {

/**
 * @enum Activation
 * @brief A pointwise function. Convolutions and normalisations apply it to their output and take
 * None to Gelu; Map applies any of them, and some read its first and second number.
 */
enum class Activation : uint8_t {
    None,
    Relu,
    Sigmoid,
    Gelu,
    Log,
    Exp,
    Tanh,
    Silu,
    Hardswish,
    Elu, ///< first is alpha
    LeakyRelu, ///< first is the slope below zero
    Softplus, ///< first is beta
    GeluTanh, ///< GELU by its approximation with tanh
    Abs,
    Sqrt,
    Power, ///< first is the exponent
    Clamp, ///< first is the least and second the most
    Sin, ///< To 1e-7 as far as 10000, to 1e-6 as far as 100000, and of less use past that, as floats lie further apart
    Cos, ///< As Sin
    Erf, ///< The error function
    Floor, ///< The whole number at or below
    Ceil, ///< The whole number at or above
    Round, ///< The nearest whole number, a half going to the even one
    Truncate, ///< The whole number toward zero
    Sign, ///< -1, 0 or 1
    Tan, ///< Sin over Cos
    Asin, ///< Not a number outside -1 to 1
    Acos, ///< As Asin
    Atan,
    Sinh,
    Cosh,
    Expm1, ///< exp(x) - 1, without losing the digits of a small x
    IsNan, ///< 1 where x is not a number, else 0
    IsInfinite ///< 1 where x is endless either way, else 0
};

/**
 * @enum Arithmetic
 * @brief What becomes of two elements.
 */
enum class Arithmetic : uint8_t {
    Add,
    Subtract,
    Multiply,
    Divide,
    Larger,
    Smaller,
    Equal, ///< 1 where they are, 0 where not
    Greater, ///< 1 where the first is
    AtLeast, ///< 1 where the first is
    Fill, ///< The first, or a number where the second is not 0
    Angle, ///< The angle of a point, the first up and the second along
    FloorDivide, ///< How often the second goes into the first, rounded down
    Remainder ///< What is then left, with the sign of the second
};

/**
 * @enum PadEdge
 * @brief What lies past the ends of a padded axis.
 */
enum class PadEdge : uint8_t {
    Value, ///< One number
    Mirror, ///< The elements in reverse, the outermost not repeated
    Hold, ///< The outermost element
    Wrap ///< The elements of the other end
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
 *
 * across holds the stride, padding and dilation along the width where they are
 * others than those along the height.
 */
struct Conv2d {
    /** @brief How windows lie along one axis. */
    struct Axis {
        uint32_t stride { 1 };
        uint32_t pad { 0 };
        uint32_t dilation { 1 };
    };

    uint32_t c_in {};
    uint32_t c_out {};
    uint32_t kernel_h {};
    uint32_t kernel_w {};
    uint32_t groups { 1 };
    uint32_t stride { 1 };
    uint32_t pad { 0 };
    uint32_t dilation { 1 };
    Activation activation { Activation::None };
    std::optional<Axis> across;

    /** @brief How windows lie along the height. */
    [[nodiscard]] constexpr Axis down() const noexcept { return { .stride = stride, .pad = pad, .dilation = dilation }; }

    /** @brief How windows lie along the width. */
    [[nodiscard]] constexpr Axis along() const noexcept { return across.value_or(down()); }
};

/**
 * @struct ConvTranspose
 * @brief A transposed convolution over [batch, c_in, time], [batch, c_in, height, width] or [batch, c_in, depth, height, width], the way back up from a strided one.
 *
 * Weights are those of PyTorch, [c_in, c_out / groups] and then the kernel of each axis.
 * An axis of n becomes (n - 1) * stride - 2 * pad + dilation * (kernel - 1) + extra + 1.
 */
struct ConvTranspose {
    /** @brief The numbers of one axis. extra lengthens the result at its end, PyTorch's output_padding. */
    struct Axis {
        uint32_t kernel { 1 };
        uint32_t stride { 1 };
        uint32_t pad { 0 };
        uint32_t dilation { 1 };
        uint32_t extra { 0 };
    };

    uint32_t c_in {};
    uint32_t c_out {};
    uint32_t groups { 1 };
    /** Of the last axis, which is time in a sequence. */
    Axis width {};
    /** Of the axis before it. Left as it is for a sequence. */
    Axis height {};
    /** Of the first of three axes. */
    Axis depth {};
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
 * @param axis The layer's down() or along(). Kernel, stride and dilation must be at least 1.
 * @param kernel The layer's kernel extent along this axis.
 * @param extent Input extent along this axis.
 * @throws std::invalid_argument When kernel, stride or dilation is 0.
 */
[[nodiscard]] inline uint32_t conv2d_length(const Conv2d::Axis& axis, uint32_t kernel, uint32_t extent)
{
    if (kernel == 0 || axis.stride == 0 || axis.dilation == 0) {
        detail::refuse("Conv2d needs a kernel, stride and dilation of at least 1");
    }
    const uint64_t span = static_cast<uint64_t>(axis.dilation) * (kernel - 1U) + 1U;
    const uint64_t padded = static_cast<uint64_t>(extent) + 2ULL * axis.pad;
    return padded < span ? 0U : static_cast<uint32_t>((padded - span) / axis.stride + 1U);
}

/** @brief As above along an axis whose numbers are those of the height. */
[[nodiscard]] inline uint32_t conv2d_length(const Conv2d& layer, uint32_t kernel, uint32_t extent)
{
    if (layer.groups == 0) {
        detail::refuse("Conv2d needs groups of at least 1");
    }
    return conv2d_length(layer.down(), kernel, extent);
}

/** @brief As above for one axis of a Conv3d or a Pool. */
template <typename Axis>
    requires requires(const Axis& axis) { axis.kernel; axis.pad; axis.dilation; }
[[nodiscard]] uint32_t window_length(const Axis& axis, uint32_t extent, bool rounds_up = false)
{
    const uint32_t whole = conv2d_length(Conv2d::Axis { .stride = axis.stride, .pad = axis.pad, .dilation = axis.dilation }, axis.kernel, extent);
    const uint64_t next = static_cast<uint64_t>(whole) * axis.stride;
    const uint64_t reached = whole == 0 ? 0 : next - axis.stride + static_cast<uint64_t>(axis.dilation) * (axis.kernel - 1U) + 1U;
    const bool more = rounds_up && whole != 0 && reached < extent + 2ULL * axis.pad && next < static_cast<uint64_t>(extent) + axis.pad;
    return whole + (more ? 1U : 0U);
}

/**
 * @brief Output extent of a transposed convolution along one axis, 0 when its padding takes everything away.
 * @throws std::invalid_argument When kernel, stride or dilation is 0.
 */
[[nodiscard]] inline uint32_t conv_transpose_length(const ConvTranspose::Axis& axis, uint32_t extent)
{
    if (axis.kernel == 0 || axis.stride == 0 || axis.dilation == 0) {
        detail::refuse("ConvTranspose needs a kernel, stride and dilation of at least 1");
    }
    if (extent == 0) {
        return 0U;
    }
    const uint64_t full = (extent - 1ULL) * axis.stride + static_cast<uint64_t>(axis.dilation) * (axis.kernel - 1U) + axis.extra + 1U;
    return full > 2ULL * axis.pad ? static_cast<uint32_t>(full - 2ULL * axis.pad) : 0U;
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

/** Widest hidden state an Lstm or a Gru has. */
inline constexpr uint32_t recurrent_max_hidden = 768;
/** Most axes a Permute reorders. */
inline constexpr size_t permute_max_axes = 4;

/** Most axes a Combine walks, once neighbours that repeat alike are joined. */
inline constexpr size_t combine_max_axes = 4;

/**
 * @struct Pairing
 * @brief How two shapes line up for a Combine.
 */
struct Pairing {
    std::vector<uint64_t> shape; ///< Shape of the result
    std::array<uint32_t, combine_max_axes> extent { 1, 1, 1, 1 };
    std::array<uint32_t, combine_max_axes> a_stride {};
    std::array<uint32_t, combine_max_axes> b_stride {};
};

/**
 * @brief Line two shapes up at their last axis, an extent of 1 standing for any number of the same.
 * @return The pairing, or nothing when two extents differ and neither is 1, or when the
 *         two take turns repeating over more than combine_max_axes runs of axes.
 */
[[nodiscard]] inline std::optional<Pairing> pair_shapes(std::span<const uint64_t> a, std::span<const uint64_t> b)
{
    struct Run {
        uint64_t extent;
        bool in_a;
        bool in_b;
    };
    Pairing pairing;
    std::vector<Run> runs;
    const size_t rank = std::max(a.size(), b.size());
    for (size_t axis = 0; axis < rank; ++axis) {
        const uint64_t x = axis + a.size() < rank ? 1 : a[axis + a.size() - rank];
        const uint64_t y = axis + b.size() < rank ? 1 : b[axis + b.size() - rank];
        if (x != y && x != 1 && y != 1) {
            return std::nullopt;
        }
        const uint64_t extent = x == 1 ? y : x;
        pairing.shape.push_back(extent);
        if (extent == 1) {
            continue;
        }
        if (!runs.empty() && runs.back().in_a == (x != 1) && runs.back().in_b == (y != 1)) {
            runs.back().extent *= extent;
        } else {
            runs.push_back({ .extent = extent, .in_a = x != 1, .in_b = y != 1 });
        }
    }
    if (runs.size() > combine_max_axes) {
        return std::nullopt;
    }
    uint64_t a_step = 1;
    uint64_t b_step = 1;
    for (size_t i = 0; i < runs.size(); ++i) {
        const Run& run = runs[runs.size() - 1 - i];
        const size_t axis = combine_max_axes - 1 - i;
        pairing.extent[axis] = static_cast<uint32_t>(run.extent);
        pairing.a_stride[axis] = run.in_a ? static_cast<uint32_t>(a_step) : 0U;
        pairing.b_stride[axis] = run.in_b ? static_cast<uint32_t>(b_step) : 0U;
        a_step *= run.in_a ? run.extent : 1;
        b_step *= run.in_b ? run.extent : 1;
    }
    return pairing;
}

/**
 * @struct FrameAudio
 * @brief Samples cut into overlapping frames, each mirrored at its end.
 *
 * Takes [context + chunks * chunk_size] samples and gives [chunks, 1, context + chunk_size + pad].
 */
struct FrameAudio {
    uint32_t chunk_size {};
    uint32_t context { 0 };
    uint32_t pad { 0 };
};

/**
 * @struct Linear
 * @brief A dense layer over every column of [..., in, columns], with weights [out, in] and an optional bias [out].
 */
struct Linear {
    uint32_t in {};
    uint32_t out {};
    Activation activation { Activation::None };
};

/**
 * @struct Lstm
 * @brief An LSTM over [..., steps, width], giving [..., steps, hidden], whose state [..., 2, hidden] continues from one run to the next.
 *
 * Weights are those of PyTorch, in its order: input [4 * hidden, width], hidden
 * [4 * hidden, hidden] and, where it has them, a bias [4 * hidden] for each. The
 * state holds h and then c for each sequence. Given a second value of the shape of
 * the state, a run starts from it.
 *
 * With projected set, h is that wide and is a matrix times what it would have been:
 * it gives [..., steps, projected], the hidden weight is [4 * hidden, projected], and
 * the matrix [projected, hidden] comes last of the weights. The state keeps its shape, and
 * the rest of h in it is not used.
 */
struct Lstm {
    uint32_t hidden {};
    /** How wide the input is. 0 is as wide as the state. */
    uint32_t width { 0 };
    /** Walk from the last step to the first. Each result stays at its own step. */
    bool reverse { false };
    /** How wide h is, PyTorch's proj_size. 0 is as wide as the state. */
    uint32_t projected { 0 };
};

/**
 * @struct Gru
 * @brief A GRU over [..., steps, width], as Lstm, whose state [..., 1, hidden] is h alone and whose weights have 3 * hidden rows.
 */
struct Gru {
    uint32_t hidden {};
    /** How wide the input is. 0 is as wide as the state. */
    uint32_t width { 0 };
    /** Walk from the last step to the first. Each result stays at its own step. */
    bool reverse { false };
};

/**
 * @struct Rnn
 * @brief A plain recurrent layer over [..., steps, width], as Gru, whose next state is tanh of its input and its state weighed, and whose weights have hidden rows.
 */
struct Rnn {
    uint32_t hidden {};
    /** How wide the input is. 0 is as wide as the state. */
    uint32_t width { 0 };
    /** Walk from the last step to the first. Each result stays at its own step. */
    bool reverse { false };
    /** ReLU in place of tanh. */
    bool relu { false };
};

/**
 * @brief What a state holds after the steps before this one, as a value.
 *
 * Given a value, as many rows of it as that value has: a state whose first extent is 0 has one for each.
 */
struct Recall { };

/** @brief Puts a value of the shape of a state into it, for the next run. Its result is the value. */
struct Retain { };

/**
 * @struct Normalize
 * @brief Zero mean and unit variance along one axis, then a weight and bias when affine asks for them.
 */
struct Normalize {
    uint32_t axis {};
    float epsilon { 1.0e-5F };
    NormAffine affine { NormAffine::Along };
    Activation activation { Activation::None };
    /** False to leave the mean in and divide by the root mean square. */
    bool centred { true };
};

/**
 * @struct Rotate
 * @brief Pairs of entries, one from each half of an axis, each turned by an angle: rotary position embeddings.
 *
 * Takes the value, then the cosines and the sines, which have its extents from that axis on and repeat over those before.
 */
struct Rotate {
    uint32_t axis {};
};

/** @brief Softmax along one axis. */
struct Softmax {
    uint32_t axis {};
};

/**
 * @struct AttentionScores
 * @brief The product of every query with every key, per head.
 *
 * Takes queries [..., heads * width, queries] and keys [..., heads * width, keys] and
 * gives [..., heads, queries, keys]. A third value of [keys] is added to the scores of
 * its key, so a large negative one hides it.
 */
struct AttentionScores {
    uint32_t heads { 1 };
    /** Factor on every product. 0 is one over the square root of a head's width. */
    float scale { 0.0F };
    /** Divide each product by the lengths of its query and key. */
    bool cosine { false };
    /** Hide from every query the keys after its own position. */
    bool causal { false };
};

/** @brief Values [..., heads * width, keys] mixed by scores [..., heads, queries, keys] into [..., heads * width, queries]. */
struct AttentionMix { };

/** @brief The sum of two values of one shape. */
struct Add { };

/**
 * @struct Combine
 * @brief Two values combined element by element, where an extent of 1 stands for any number of the same.
 *
 * Shapes line up at their last axis, and one with fewer axes is repeated along those it lacks.
 */
struct Combine {
    Arithmetic op { Arithmetic::Multiply };
    /** What Fill puts where the second is not 0. */
    float value { 0.0F };
};

/**
 * @struct Lookup
 * @brief Rows of a table picked by number, such as the embedding of tokens.
 *
 * Takes any value of whole numbers and a weight [rows, width], and gives [width, ...], one
 * column for each. A number that names no row gives a column that is not a number.
 */
struct Lookup {
    uint32_t rows {};
    uint32_t width {};
};

/** @brief 0, 1, 2 and on, as many as a value is long along like. */
struct Positions {
    uint32_t like { 0 };
};

/** @brief function(scale * x + shift) of every element. */
struct Map {
    Activation function { Activation::None };
    float scale { 1.0F };
    float shift { 0.0F };
    float first { 1.0F };
    float second { 1.0F };
};

/** @brief One axis made longer by before elements ahead of it and after behind it. */
struct Pad {
    uint32_t axis {};
    uint32_t before { 0 };
    uint32_t after { 0 };
    PadEdge edge { PadEdge::Value };
    float value { 0.0F };
};

/** @brief One axis reduced by Sum, Max or Min and dropped, times scale. A mean is a Sum divided by the extent, whatever it is. */
struct Reduce {
    uint32_t axis {};
    Portal::Graphics::KernelOp op { Portal::Graphics::KernelOp::Sum };
    float scale { 1.0F };
    bool mean { false };
};

/** @brief Elements of one block of a Scan, which one workgroup runs. */
inline constexpr uint32_t scan_block = 256;

/** @brief Each element of one axis and all before it, as their Sum, their product by Multiply, or the Max or Min of them. */
struct Scan {
    uint32_t axis {};
    Portal::Graphics::KernelOp op { Portal::Graphics::KernelOp::Sum };
    /** Of Max or Min, give where it lies along the axis, the last of equal ones, and not the value. */
    bool places { false };
};

/** @brief Floats of working memory a Scan of [outer, extent, inner] needs. */
[[nodiscard]] constexpr size_t scan_work(uint32_t outer, uint32_t extent, uint32_t inner, bool places = false) noexcept
{
    return extent <= scan_block ? 0 : static_cast<size_t>(outer) * inner * ((extent + scan_block - 1) / scan_block) * (places ? 2 : 1);
}

/** Most points a Fourier of a length that is no power of two has. */
inline constexpr uint32_t fourier_any_most = 65535;
/** Most points a Fourier has. */
inline constexpr uint32_t fourier_most = 1U << 22U;

/**
 * @struct Fourier
 * @brief The Fourier transform of real values along one axis, or the way back.
 *
 * Takes [..., extent, ...] and gives [..., points / 2 + 1, ..., 2], the real and the
 * imaginary part of each bin behind every other axis. inverse takes the second and
 * gives the first, divided by points, so the two undo each other. An axis shorter
 * than it should be is followed by zeros, and what is beyond that is left out.
 */
struct Fourier {
    uint32_t axis {};
    /** Samples of the transform, any number up to fourier_any_most and powers of two up to fourier_most. 0 is as many as the axis has, or the even number its bins come from. */
    uint32_t points { 0 };
    bool inverse { false };
    /** Take and give complex values, [..., extent, ..., 2] to [..., points, ..., 2], with every bin and not half of them. */
    bool complex { false };
};

/**
 * @brief The power of two a transform of so many points runs at: points, or for any other number the least that holds
 *        twice as many, as it is then a convolution.
 */
[[nodiscard]] constexpr uint32_t fourier_size(uint32_t points) noexcept
{
    return std::has_single_bit(points) ? points : std::bit_ceil(2U * points - 1U);
}

/** @brief The samples of a transform over an axis of this extent, 0 when it has no bins to go back from. */
[[nodiscard]] constexpr uint64_t fourier_points(const Fourier& layer, uint64_t extent) noexcept
{
    return layer.points != 0 ? layer.points : (layer.inverse && !layer.complex ? 2 * (extent - 1) : extent);
}

/** @brief Whether one workgroup holds a whole transform of so many points. */
[[nodiscard]] constexpr bool fourier_fits_group(uint32_t points) noexcept
{
    return fourier_size(points) <= (std::has_single_bit(points) ? 2048U : 1024U);
}

/** @brief Floats of working memory a Fourier of so many points needs for these lines. */
[[nodiscard]] constexpr size_t fourier_work(size_t lines, uint32_t points) noexcept
{
    const size_t size = fourier_size(points);
    return fourier_fits_group(points) ? 0 : 4 * size * (lines + (size == points ? 0 : 1));
}

/** @brief The length of complex values [batch, 2 * channels, time], real parts in the first half of the channels. */
struct Magnitude { };

/** @brief The largest value of each window of [..., channels, height, width]. */
struct MaxPool {
    uint32_t kernel {};
    uint32_t stride { 1 };
    uint32_t pad { 0 };
};

/**
 * @struct Conv3d
 * @brief A convolution over [batch, c_in, depth, height, width], with weights [c_out, c_in / groups, kernels along depth, height and width].
 *
 * The input is zero padded on every side. Groups are those of Conv2d.
 */
struct Conv3d {
    /** @brief How windows lie along one axis. */
    struct Axis {
        uint32_t kernel { 1 };
        uint32_t stride { 1 };
        uint32_t pad { 0 };
        uint32_t dilation { 1 };
    };

    uint32_t c_in {};
    uint32_t c_out {};
    uint32_t groups { 1 };
    Axis depth {};
    Axis height {};
    Axis width {};
    Activation activation { Activation::None };
};

/**
 * @struct Pool
 * @brief The largest value or the average of each window of [..., channels, depth, height, width].
 *
 * An axis left alone has windows of 1, so planes and sequences are volumes with extents of 1.
 */
struct Pool {
    using Axis = Conv3d::Axis;

    Axis depth {};
    Axis height {};
    Axis width {};
    /** The average and not the largest. */
    bool average { false };
    /** Average over the whole window, the padding in it as zeros, and not over what lies inside alone. */
    bool counts_padding { false };
    /** Give a last window that begins inside and reaches past the end its own value, PyTorch's ceil_mode. */
    bool rounds_up { false };
};

/** @brief [..., channels * factor * factor, height, width] to [..., channels, height * factor, width * factor]. */
struct PixelShuffle {
    uint32_t factor {};
};

/** @brief [..., channels, height, width] resampled to another height and width. */
struct Resize {
    uint32_t height {};
    uint32_t width {};
    bool nearest { false };
};

/**
 * @struct GridSample
 * @brief A plane or a volume read at any places: [batch, channels, height, width] at [batch, out_height, out_width, 2], giving [batch, channels, out_height, out_width].
 *
 * A place is x then y, from -1 to 1 over the plane. It is read between the four elements
 * around it, as the nearest, or by a cubic over sixteen. A volume has a depth ahead of its
 * height, and places of x, y and z. It is read between eight elements, or as the nearest.
 */
struct GridSample {
    bool nearest { false };
    /** Read by PyTorch's cubic, over planes alone. */
    bool cubic { false };
    /** -1 and 1 are the centres of the outermost elements, and not their outer edges. */
    bool aligned { false };
    /** What lies past the plane: 0 for Value, or Hold or Mirror. */
    PadEdge edge { PadEdge::Value };
};

/** Most values a Largest keeps. */
inline constexpr uint32_t largest_most = 32;

/**
 * @struct Largest
 * @brief The largest values along the last axis, [..., extent] to [..., keep], the largest first and of equal ones the earlier.
 */
struct Largest {
    uint32_t keep { 1 };
    /** Give where each lies along the axis, and not the value. */
    bool places { false };
};

/** Most values a Sort puts in order along its axis, as a place is a float. */
inline constexpr uint32_t sort_most = 1U << 24U;
/** @brief Elements of one block of a Sort, which one workgroup holds. */
inline constexpr uint32_t sort_block = 512;

/**
 * @struct Sort
 * @brief Each line along one axis in order, of any length, where Largest picks a few.
 *
 * Equal values keep the order they had, and -0 equals 0. What is not a number comes
 * last, or first when descending.
 */
struct Sort {
    uint32_t axis {};
    bool descending { false };
    /** Give the place each value had along the axis, and not the value. */
    bool places { false };
};

/** @brief Floats of working memory a Sort of [outer, extent, inner] needs. */
[[nodiscard]] constexpr size_t sort_work(uint32_t outer, uint32_t extent, uint32_t inner) noexcept
{
    return extent <= sort_block ? 0 : size_t { 2 } * outer * inner * std::bit_ceil(extent);
}

/**
 * @struct Gather
 * @brief Elements picked along one axis by the whole numbers of a second value.
 *
 * Takes values and places with as many axes, whose extents agree or are 1 but along the
 * axis, so that one list of places serves every line or each has its own. Gives as many
 * elements along the axis as there are places. A negative place counts from the end,
 * and one that names none gives what is not a number.
 */
struct Gather {
    uint32_t axis {};
};

/**
 * @struct Scatter
 * @brief Elements written by place along one axis of a first value, the way back from a Gather.
 *
 * Takes the value written over, whole numbers, and a source whose extents are those of the value but along the
 * axis. There is one place for each element of the source, or an extent of 1 in all axes ahead of
 * the axis, or in all behind it, where one list serves every line. A negative place counts from the end, and one
 * that names none writes nothing.
 *
 * Of elements with one place the last along the axis is written. With op they are joined with each other and with what
 * was there, by Sum, Multiply, Max or Min. The order a sum is taken in is not fixed, so its last bits may differ from
 * run to run.
 */
struct Scatter {
    uint32_t axis {};
    std::optional<Portal::Graphics::KernelOp> op {};
};

/** @brief How a Gather walks its two values. */
struct Picking {
    std::vector<uint64_t> shape; ///< Shape of the result
    std::array<uint32_t, combine_max_axes> extent { 1, 1, 1, 1 };
    std::array<uint32_t, combine_max_axes> value_stride {};
    std::array<uint32_t, combine_max_axes> place_stride {};
    uint32_t step {}; ///< Elements from one place of the axis to the next
    uint32_t limit {}; ///< Places there are
};

/**
 * @brief Line the shapes of a Gather up.
 * @return Nothing when they have another number of axes, two extents differ and neither is 1, or they take turns
 *         repeating over more than combine_max_axes runs of axes.
 */
[[nodiscard]] inline std::optional<Picking> pick_shapes(std::span<const uint64_t> values, std::span<const uint64_t> places, size_t axis)
{
    struct Run {
        uint64_t extent;
        uint64_t value;
        uint64_t place;
    };
    if (values.size() != places.size() || axis >= values.size()) {
        return std::nullopt;
    }
    Picking out { .shape = std::vector<uint64_t>(values.size()), .limit = static_cast<uint32_t>(values[axis]) };
    std::vector<Run> runs;
    uint64_t value_step = 1;
    uint64_t place_step = 1;
    for (size_t i = values.size(); i-- > 0;) {
        if (i != axis && values[i] != places[i] && values[i] != 1 && places[i] != 1) {
            return std::nullopt;
        }
        out.shape[i] = i == axis ? places[i] : std::max(values[i], places[i]);
        const Run run { .extent = out.shape[i], .value = i == axis || values[i] == 1 ? 0 : value_step, .place = places[i] == 1 ? 0 : place_step };
        if (i == axis) {
            out.step = static_cast<uint32_t>(value_step);
        }
        value_step *= values[i];
        place_step *= places[i];
        if (run.extent == 1) {
            continue;
        }
        if (!runs.empty() && run.value == runs.back().value * runs.back().extent && run.place == runs.back().place * runs.back().extent) {
            runs.back().extent *= run.extent;
        } else {
            runs.push_back(run);
        }
    }
    if (runs.size() > combine_max_axes) {
        return std::nullopt;
    }
    for (size_t i = 0; i < runs.size(); ++i) {
        const size_t at = combine_max_axes - 1 - i;
        out.extent[at] = static_cast<uint32_t>(runs[i].extent);
        out.value_stride[at] = static_cast<uint32_t>(runs[i].value);
        out.place_stride[at] = static_cast<uint32_t>(runs[i].place);
    }
    return out;
}

/** @brief A weight as a value, for a step that takes values. */
struct Constant { };

/** @brief Values joined along one axis, in the order given. */
struct Concat {
    uint32_t axis {};
};

/**
 * @struct Slice
 * @brief A run of one axis. A count of 0 takes everything from first on.
 *
 * Given a second value, the run is as long as that value is along like, whatever that is.
 * With from_end, first counts back from the end: a first and count of 1 take the last element.
 *
 * In an InferenceGraph one number takes the place of first and a second that of count, so
 * that each run may take another part. What a number stands for is left at 0 here.
 */
struct Slice {
    uint32_t axis {};
    uint32_t first { 0 };
    uint32_t count { 0 };
    uint32_t like { 0 };
    bool from_end { false };
    /** Elements left at the end, when count is 0. */
    uint32_t leave { 0 };
};

/** @brief The axes in another order: axis i of the result is axis order[i] of the input. */
struct Permute {
    std::vector<uint32_t> order;
};

/**
 * @struct Reshape
 * @brief The same elements under another shape.
 *
 * One extent may be 0 and takes what is left. Any may be as_axis(i), the input's own along axis i.
 */
struct Reshape {
    std::vector<uint64_t> shape;

    /** @brief The extent the input has along an axis, whatever it is. */
    [[nodiscard]] static constexpr uint64_t as_axis(uint32_t axis) noexcept { return input_extents + axis; }

    /** @brief Extents from here on name an axis of the input. */
    static constexpr uint64_t input_extents = uint64_t { 1 } << 63U;
};

} // namespace MayaFlux::Yantra::TensorKernels
