#pragma once

#include "MayaFlux/Kakshya/NDData/GpuRecords.hpp"
#include "MayaFlux/Kakshya/NDData/NDData.hpp"

namespace MayaFlux::Portal::Graphics {

/**
 * @enum BindingDirection
 * @brief Data flow direction for a shader binding slot.
 */
enum class BindingDirection : uint8_t {
    Input,
    Output,
    InOut,
};

/**
 * @enum KernelTemplate
 * @brief Structural shape of the generated compute kernel.
 *
 * Determines thread dispatch math, binding structure, and loop shape.
 */
enum class KernelTemplate : uint8_t {
    Elementwise, ///< f(x[i]) -> y[i]; one thread per element
    Reduction, ///< f(x[0..n]) -> scalar; shared-memory tree reduction
    Stencil, ///< f(x[i-k..i+k]) -> y[i]; neighbourhood reads, radius in PC
    GeometryEmit, ///< Writes into vertex SSBO with atomic counter
    BitonicSort, ///< Bitonic sort network; one thread per element
    Convolve2D, ///< 2D separable or non-separable convolution; kernel weights in SSBO, radius in PC
    Scan, ///< Inclusive prefix scan over one InOut SSBO, double-buffered
          ///< Hillis-Steele in shared memory. Op selects the combine function.
    SegmentedReduction, ///< One workgroup per segment over word-pair doubles.
                        ///< Input VEC2_U32 binding, Output VEC2_U32 binding, three UINT32
                        ///< push constants: length, stride, offset. Segment s covers
                        ///< length elements starting at offset + s * stride. Op is the
                        ///< combine (Sum, Max, Min); ReductionMap is applied first.
    FFT, ///< Radix 2 FFT of word-pair doubles, one workgroup per window, points a
         ///< power of two up to 2048. Bindings in order: values (interleaved re, im),
         ///< twiddle (cos, sin per k below points / 2), window (points reals), result,
         ///< and weights for a projection.
         ///< Five UINT32 push constants: length, stride, offset in complex elements,
         ///< then the low and high word of a double scale applied to the output.
    LaggedPair, ///< Sums a pairwise map of x[i] and x[i + lag] over a window, for every lag in
                ///< a range, as word-pair doubles. One workgroup per (lag, window): group x
                ///< is the lag index, group y the window. Bindings: values, result (VEC2_U32).
                ///< Seven UINT32 push constants: length, stride, offset (window w starts at
                ///< offset + w * stride and holds length elements), first_lag, lag_count,
                ///< then the low and high word of the double length, which a centred kernel
                ///< divides the window sum by. Result element
                ///< w * lag_count + l holds the sum for lag first_lag + l. A lag of length
                ///< or more sums nothing. Needs PairMap and optionally centring.
    WordPairMap, ///< Applies one IEEE double operation to word-pair doubles, one thread per
                 ///< element. Bindings: a, b, result (VEC2_U32); a unary operation has only
                 ///< a and result. One UINT32 push constant: count. Result i holds
                 ///< op(a[i], b[i]) rounded to nearest even. Needs WordPairOp.
    SegmentedArgMax, ///< The first maximum of each segment of word-pair doubles, one workgroup per
                     ///< segment. Bindings: values, result (VEC2_U32). Three UINT32 push
                     ///< constants: length, stride, offset (segment s covers length elements
                     ///< from offset + s * stride). Result words 2s and 2s + 1 hold the maximum
                     ///< and its index, in the low word of a word pair with a zero high word.
                     ///< Values compare by the library order key with every NaN smallest, so a
                     ///< NaN never wins. A segment with no non-NaN value yields a NaN and the
                     ///< index 0xFFFFFFFF.
    Skin, ///< Morphs and skins the vertices of a MeshVertex buffer, one thread per vertex, from rest
          ///< records, any number of joint indices and weights per vertex and a palette of joints.
          ///< Bindings in order: rest (FLOAT32, ten words per vertex: position, normal, tangent),
          ///< joints (UINT32), weights (FLOAT32), palette (FLOAT32, sixteen per joint, column
          ///< major), vertices (FLOAT32, the buffer that is drawn), deltas (FLOAT32, nine words per
          ///< vertex per morph target, target after target), morph_weights (FLOAT32, one per
          ///< target), ranges (UINT32, where each vertex's joints and weights start, with one
          ///< more entry for where the last end) and shares (FLOAT32, one per vertex). Seven
          ///< UINT32 push constants: first_vertex (record
          ///< of the buffer the first thread writes), vertex_count, stride_words (words of one
          ///< record of the buffer), palette_base (the first joint of the skin in the palette),
          ///< target_count, dual_quaternion and dual_base. When dual_quaternion is zero the
          ///< palette holds affine matrices and they are summed; when one it holds what
          ///< Kinesis::rotation_stretch_factors() packs and they blend as dual quaternions;
          ///< when two it holds the matrices and, dual_base joints further on, the packed
          ///< entries, and each vertex takes its share of the second.
          ///< Position, normal and tangent are written and every other word of a record is left
          ///< alone.
    WeightedRecords, ///< Makes the position, normal and tangent of MeshVertex records as weighted sums
                     ///< of source records, one thread per vertex. Bindings in order: source
                     ///< (FLOAT32, records), ranges (UINT32, where each vertex's terms start, with one
                     ///< more entry for where the last end), sources (UINT32, the record each term
                     ///< reads), weights (FLOAT32) and vertices (FLOAT32, the buffer written). Four
                     ///< UINT32 push constants: first_vertex, vertex_count, stride_words and
                     ///< source_stride_words. Every vertex needs at least one term.
    CornerNormals, ///< Makes the normal of each MeshVertex record from the positions round it, the
                   ///< sum of the cross products of its corner pairs, normalised, and turns the
                   ///< tangent perpendicular to it. Bindings in order: ranges (UINT32, where each
                   ///< vertex's pairs start, with one more entry), ring (UINT32, two record indices
                   ///< per pair, counted from first_vertex) and vertices (FLOAT32). Three UINT32
                   ///< push constants: first_vertex, vertex_count and stride_words.
    DisplacedRecords, ///< Moves the position of each MeshVertex record along the mean of the normals of
                      ///< a ring of source records by a height each. Bindings in order: source
                      ///< (FLOAT32, records), ranges (UINT32, where each vertex's ring starts, with
                      ///< one more entry), ring (UINT32, record indices counted from source_first),
                      ///< heights (FLOAT32) and vertices (FLOAT32, whose positions are written).
                      ///< Five UINT32 push constants: first_vertex, vertex_count, stride_words,
                      ///< source_first and source_stride_words.
    OverlapAdd, ///< Weighted overlap add of the real parts of word-pair complex frames, one thread
                ///< per output sample. Bindings in order: frames (interleaved re, im), taper (one
                ///< real per frame sample) and result (VEC2_U32). Six UINT32 push constants:
                ///< length (samples of a frame), stride and offset (frame f starts at complex
                ///< element offset + f * stride), frames, hop (output samples between frame
                ///< starts, at least 1) and samples (output length). Result i is the sum over the
                ///< frames covering i of re * taper, divided by the sum of the squared tapers
                ///< where that exceeds 1e-10 and left undivided elsewhere.
    ComplexMultiplyAccumulate, ///< Sums products of complex word-pair doubles, one thread per output
                               ///< element. Bindings in order: a, b (interleaved re, im) and result
                               ///< (VEC2_U32). Ten UINT32 push constants: width, rows, terms, then
                               ///< offset, row step and term step of a and the same of b, in complex
                               ///< elements with steps in two's complement, and a flag that conjugates
                               ///< b. Result element r * width + k is the sum over p below terms of
                               ///< a[oa + r * ra + p * ta + k] * b[ob + r * rb + p * tb + k], added
                               ///< in the order of p.
    StockhamPass, ///< One radix 2 Stockham pass of a complex word-pair FFT of any power of two points, one
                  ///< thread per butterfly. Bindings in order: source (interleaved re, im), twiddle (cos,
                  ///< sin per k below points / 2) and result (VEC2_U32). Two UINT32 push constants: half
                  ///< (points / 2) and span (1, 2, 4 and so on up to half). Passes of every span in that
                  ///< order, source and result exchanged after each, leave the transform in natural order.
    StridedMap, ///< function(scale * x + shift) of rows runs of inner floats, one thread per element. Always
                ///< addressed. Bindings in order: source and result (FLOAT32). Push constants: rows, inner,
                ///< source_stride and result_stride (UINT32), then scale, shift, first and second (FLOAT32).
                ///< Run r is read at r * source_stride and written at r * result_stride, so a map also copies,
                ///< cuts and places. Op is the function: ScaleOffset for none, Abs, Sqrt, Exp, Log, Tanh, Clip
                ///< (between first and second), Pow (to the power first), Relu, Sigmoid, Gelu, GeluTanh, Silu,
                ///< Hardswish, Elu, LeakyRelu, Softplus, Sin, Cos, Tan, Asin, Acos, Atan, Sinh, Cosh, Erf, Floor,
                ///< Ceil, Round (halves to even), Trunc, Sign, Expm1, IsNan or IsInf. result may be source when the
                ///< strides are equal.
    StridedPair, ///< Two float tensors combined into one of up to four axes, one thread per element. Always
                 ///< addressed. Bindings in order: a, b and result (FLOAT32). Push constants: four extents of
                 ///< the result, the last varying fastest, four strides of a, four of b and count (UINT32),
                 ///< then value (FLOAT32). A stride of 0 repeats one element along its axis. Op is Add, Sub,
                 ///< Multiply, Divide, MaxTwo, Min, Equal, Greater, CompareGE (a at least b), Fill, Atan2 (a up
                 ///< and b along), FloorDivide or Remainder.
};

/**
 * @enum WordPairOp
 * @brief Operation applied by a WordPairMap kernel.
 *
 * Results are the IEEE 754 binary64 results rounded to nearest even, including
 * signed zeros, infinities, NaN and subnormals.
 */
enum class WordPairOp : uint8_t {
    Add, ///< a + b
    Mul, ///< a * b
    Div, ///< a / b
    Sqrt, ///< sqrt(a). Unary: no b binding.
    ToFloat32, ///< float32(a) rounded to nearest even, with IEEE results for zeros, infinities, NaN, overflow and
               ///< float subnormals. Unary: no b binding, and the result binding is FLOAT32.
    PairPower, ///< For interleaved re, im: a[i] * a[i] + a[i ^ 1] * a[i ^ 1], so both words of a pair receive
               ///< its squared magnitude. Unary: no b binding. The count must be even.
    AtLeast, ///< 0.0 when a orders before b, else 1.0, by the library order key: -0.0 equals +0.0 and
             ///< every NaN is the largest.
};

/**
 * @enum PairMap
 * @brief Map of two elements, x[i] and x[i + lag], summed by a LaggedPair kernel.
 */
enum class PairMap : uint8_t {
    Product, ///< a * b
    SignChange, ///< 1 when exactly one of a, b is non-negative, else 0; NaN counts as negative
    AbsDifference, ///< |a - b|
    RectifiedDifference, ///< b - a where that is positive, else 0; a NaN difference is 0
};

/**
 * @enum SpectrumOutput
 * @brief What an FFT template writes for each window.
 */
enum class SpectrumOutput : uint8_t {
    Complex, ///< points complex bins, interleaved re, im, scaled
    Power, ///< points / 2 + 1 bins of re * re + im * im, after scaling
    Projection, ///< descriptors values per window: row r of a weights binding, one weight
                ///< per power bin, summed against the power spectrum. Needs a fifth binding,
                ///< weights, of descriptors rows of points / 2 + 1 entries.
};

/**
 * @enum ReductionMap
 * @brief Pointwise map applied to each element before a SegmentedReduction combines it.
 */
enum class ReductionMap : uint8_t {
    Identity, ///< x
    Abs, ///< |x|
    Square, ///< x * x
};

/**
 * @struct KernelSource
 * @brief Parsed representation of a user-supplied kernel lambda.
 *
 * Produced by the MF_KERNEL macro, which stringifies the lambda text
 * at the call site. The parameter names must match binding and push
 * constant field names declared on the enclosing ShaderSpec in
 * declaration order: SSBO bindings first, then PC fields, then
 * optionally a uint32_t index parameter named i.
 *
 * The body is extracted verbatim between the outermost braces and
 * injected into the generated GLSL compute shader by the emitter.
 *
 * @code
 * auto spec = ShaderSpec::Assemble{}
 *     .ssbo("sig", BindingDirection::InOut, Kakshya::GpuDataFormat::FLOAT32)
 *     .pc("gain")
 *     .kernel(MF_KERNEL([](float* sig, float gain, uint32_t i) {
 *         sig[i] = sig[i] * gain + sin(float(i) * 0.01f);
 *     }))
 *     .build();
 * @endcode
 */
struct KernelSource {
    std::string raw;
    std::vector<std::string> param_names;
    std::string body;

    /**
     * @brief Parse parameter names and body from a stringified lambda.
     *
     * Extracts identifiers from the parameter list by stripping type
     * tokens (everything up to and including the last space or * before
     * the identifier). Extracts body as the text between the first { and
     * the matching closing }.
     *
     * @param stringified Raw text produced by MF_KERNEL.
     * @return Populated KernelSource.
     */
    [[nodiscard]] static KernelSource parse(std::string_view stringified)
    {
        KernelSource ks;
        ks.raw = std::string(stringified);

        ///< Locate parameter list: between first '(' after '[' and its matching ')'
        const auto bracket = stringified.find('[');
        const auto paren_open = stringified.find('(', bracket);
        if (paren_open == std::string_view::npos)
            return ks;

        std::size_t depth = 1;
        std::size_t paren_close = paren_open + 1;
        while (paren_close < stringified.size() && depth > 0) {
            if (stringified[paren_close] == '(') {
                ++depth;
            } else if (stringified[paren_close] == ')') {
                --depth;
            }
            ++paren_close;
        }
        --paren_close; ///< points at the closing ')'

        const auto params_text = stringified.substr(paren_open + 1, paren_close - paren_open - 1);

        ///< Split on ',' and extract the last token (the identifier) from each param
        auto extract_name = [](std::string_view param) -> std::string {
            ///< strip trailing whitespace
            auto end = param.find_last_not_of(" \t\n\r");
            if (end == std::string_view::npos)
                return {};
            param = param.substr(0, end + 1);
            ///< find last space or * - identifier follows
            auto sep = param.find_last_of(" *\t");
            if (sep == std::string_view::npos)
                return std::string(param);
            return std::string(param.substr(sep + 1));
        };

        std::size_t start = 0;
        while (start < params_text.size()) {
            ///< find next comma not inside <> or ()
            int angle = 0, paren = 0;
            std::size_t pos = start;
            while (pos < params_text.size()) {
                char c = params_text[pos];
                if (c == '<') {
                    ++angle;
                } else if (c == '>') {
                    --angle;
                } else if (c == '(') {
                    ++paren;
                } else if (c == ')') {
                    --paren;
                } else if (c == ',' && angle == 0 && paren == 0) {
                    break;
                }
                ++pos;
            }
            auto name = extract_name(params_text.substr(start, pos - start));
            if (!name.empty())
                ks.param_names.push_back(std::move(name));
            start = (pos < params_text.size()) ? pos + 1 : pos;
        }

        ///< Locate body: between first '{' after ')' and its matching '}'
        const auto brace_open = stringified.find('{', paren_close);
        if (brace_open == std::string_view::npos)
            return ks;

        depth = 1;
        std::size_t brace_close = brace_open + 1;
        while (brace_close < stringified.size() && depth > 0) {
            if (stringified[brace_close] == '{') {
                ++depth;
            } else if (stringified[brace_close] == '}') {
                --depth;
            }
            ++brace_close;
        }
        --brace_close;

        ks.body = std::string(stringified.substr(brace_open + 1, brace_close - brace_open - 1));
        return ks;
    }
};

/**
 * @enum KernelOp
 * @brief Named operation the SPIR-V emitter knows how to lower to opcodes.
 *
 * Each value maps to a fixed, unambiguous instruction sequence. No string
 * parsing or expression compilation is involved.
 *
 * Naming convention: operands are listed in application order.
 * PC fields are consumed in declaration order from ShaderSpec::pc_fields.
 * SSBO operands are the InOut/Output bindings in declaration order.
 *
 * Single-SSBO elementwise — arithmetic (sig[i] = f(sig[i], pc...)):
 *   Scale        sig[i] = sig[i] * pc[0]
 *   ScaleOffset  sig[i] = sig[i] * pc[0] + pc[1]
 *   Fma          sig[i] = sig[i] * pc[0] + pc[1]   (fused, single instruction)
 *   Offset       sig[i] = sig[i] + pc[0]
 *   Clip         sig[i] = clamp(sig[i], pc[0], pc[1])
 *   Abs          sig[i] = abs(sig[i])
 *   Negate       sig[i] = -sig[i]
 *   Floor        sig[i] = floor(sig[i])
 *   Ceil         sig[i] = ceil(sig[i])
 *   Round        sig[i] = round(sig[i])
 *   Trunc        sig[i] = trunc(sig[i])
 *   Fract        sig[i] = fract(sig[i])
 *   Sqrt         sig[i] = sqrt(sig[i])
 *   InverseSqrt  sig[i] = 1/sqrt(sig[i])
 *
 * Single-SSBO elementwise — transcendental (sig[i] = f(sig[i])):
 *   Sin          sig[i] = sin(sig[i])
 *   Cos          sig[i] = cos(sig[i])
 *   Tan          sig[i] = tan(sig[i])
 *   Asin         sig[i] = asin(sig[i])
 *   Acos         sig[i] = acos(sig[i])
 *   Atan         sig[i] = atan(sig[i])
 *   Sinh         sig[i] = sinh(sig[i])
 *   Cosh         sig[i] = cosh(sig[i])
 *   Tanh         sig[i] = tanh(sig[i])
 *   Exp          sig[i] = e^sig[i]
 *   Exp2         sig[i] = 2^sig[i]
 *   Log          sig[i] = ln(sig[i])
 *   Log2         sig[i] = log2(sig[i])
 *
 * Two-SSBO elementwise (out[i] = f(a[i], b[i])):
 *   Add          out[i] = a[i] + b[i]
 *   Multiply     out[i] = a[i] * b[i]
 *   Mix          out[i] = a[i] + (b[i] - a[i]) * pc[0]
 *   Sub          out[i] = a[i] - b[i]
 *   Pow          out[i] = pow(a[i], b[i])
 *   Atan2        out[i] = atan(a[i], b[i])
 *   Min          out[i] = min(a[i], b[i])
 *   MaxTwo       out[i] = max(a[i], b[i])
 *   Step         out[i] = step(a[i], b[i])   edge=a, x=b
 *
 * Two-SSBO + one PC:
 *   SmoothStep   out[i] = smoothstep(a[i], b[i], pc[0])
 *
 * Image body elementwise (out = f(pixel, pc)):
 *   CompareGE           out[ch] = pixel[ch] >= pc[0] ? 1.0 : 0.0
 *   CompareGEPreserve   out[ch] = pixel[ch] >= pc[0] ? pc[1] : pixel[ch]
 *   ChannelDot          out = dot(pixel.rgba, pc[0..3]) broadcast to all channels
 *   ChannelReplicate    out = pixel[pc_channel_index].xxxx (single channel to all)
 *
 * Reduction operations (one InOut SSBO, shared memory):
 *   Sum          accumulate + into shared[lid], tree reduce
 *   Max          accumulate max into shared[lid], tree reduce
 *   Min          as the combine of SegmentedReduction, where it is the minimum
 *   IndexScale   sig[i] = float(i) * sig[i]
 */
enum class KernelOp : uint8_t {
    // arithmetic
    Scale,
    ScaleOffset,
    Fma,
    Offset,
    Clip,
    Abs,
    Negate,
    Floor,
    Ceil,
    Round,
    Trunc,
    Fract,
    Sqrt,
    InverseSqrt,
    // transcendental
    Sin,
    Cos,
    Tan,
    Asin,
    Acos,
    Atan,
    Sinh,
    Cosh,
    Tanh,
    Exp,
    Exp2,
    Log,
    Log2,
    // two-SSBO
    Add,
    Multiply,
    Mix,
    Sub,
    Pow,
    Atan2,
    Min,
    MaxTwo,
    Step,
    SmoothStep,
    // reduction
    Sum,
    Max,
    ScanSum, ///< Inclusive prefix sum: shared[i] = sum(x[0..i])
    MaxIndex, ///< Reduction variant: finds max value AND its index.
    ///< First InOut SSBO holds the values (overwritten with the
    ///< max in slot 0). Second InOut SSBO (UINT32) receives the
    ///< winning index in slot 0.
    IndexScale, ///< out[i] = float(i) * a[i]. The only op that uses the
    ///< invocation index itself as an arithmetic operand rather
    ///< than purely for addressing.

    CompareGE, ///< out[ch] = pixel[ch] >= pc[0] ? 1.0 : 0.0
    CompareGEPreserve, ///< out[ch] = pixel[ch] >= pc[0] ? pc[1] : pixel[ch]
    ChannelDot, ///< out = dot(pixel.rgba, pc[0..3]) broadcast to all channels
    ChannelReplicate, ///< out = pixel[pc_channel_index].xxxx (single channel to all)

    /**
     * @brief Stencil-only: blends a cell toward a scaled neighbor sum by a
     *        rate factor: out = center + pc[N] * (sum * pc[N+1] - center),
     *        where N is the next available push-constant index after any
     *        fields the template itself has already declared (e.g. width/
     *        height for Stencil). pc[N] is the blend rate (0 = unchanged,
     *        1 = fully adopt the scaled neighbor value); pc[N+1] is the
     *        neighbor-sum scale, typically 1/neighbor_count to average
     *        (0.125 for an 8-neighbor Moore stencil). Covers Jacobi-style
     *        diffusion and any other rate-blended local-average relaxation.
     *        Float element formats only.
     */
    WeightedBlend,

    // two operands, for StridedPair and an addressed Elementwise
    Divide, ///< a / b
    Equal, ///< 1 where a equals b, else 0
    Greater, ///< 1 where a is greater than b, else 0
    Fill, ///< a, or value where b is not 0. StridedPair only
    FloorDivide, ///< How often b goes into a, rounded down
    Remainder, ///< What is then left, with the sign of b

    // functions of one value, for StridedMap
    Relu, ///< max(x, 0)
    Sigmoid, ///< 1 / (1 + exp(-x))
    Gelu, ///< x times the normal distribution up to x
    GeluTanh, ///< Gelu by its approximation with tanh
    Silu, ///< x * sigmoid(x)
    Hardswish, ///< x * clamp(x + 3, 0, 6) / 6
    Elu, ///< x above 0, else first * (exp(x) - 1)
    LeakyRelu, ///< x above 0, else first * x
    Softplus, ///< log(1 + exp(first * x)) / first
    Erf, ///< The error function
    Sign, ///< -1, 0 or 1
    Expm1, ///< exp(x) - 1
    IsNan, ///< 1 where x is not a number, else 0
    IsInf, ///< 1 where x is infinite, else 0
};

/**
 * @struct BindingSlot
 * @brief Declaration of one SSBO or image binding in a generated shader.
 */
struct BindingSlot {
    std::string name;
    BindingDirection direction;
    Kakshya::GpuDataFormat format;
    Kakshya::DataModality modality { Kakshya::DataModality::SCALAR_F32 };
    uint32_t set { 0 };
    uint32_t binding_index { 0 };
    /** The struct whose array the buffer is, in place of one of format. Of a user kernel only. */
    std::optional<Kakshya::GpuRecordLayout> record {};
};

/**
 * @struct PushConstantField
 * @brief One field in the generated push constant block.
 */
struct PushConstantField {
    std::string name;
    Kakshya::GpuDataFormat format { Kakshya::GpuDataFormat::FLOAT32 };
};

/**
 * @brief Offsets and total size of a push constant block, under std430.
 */
[[nodiscard]] inline Kakshya::GpuBlockLayout push_constant_layout(
    const std::vector<PushConstantField>& fields)
{
    std::vector<Kakshya::GpuDataFormat> formats;
    formats.reserve(fields.size());
    for (const auto& field : fields)
        formats.push_back(field.format);
    return Kakshya::gpu_block_layout(formats);
}

/**
 * @brief The fields of a spec's push constant block, in order.
 *
 * An addressed spec leads with one device address per declared binding, in
 * declaration order, followed by the declared fields.
 */
[[nodiscard]] inline std::vector<PushConstantField> push_block_fields(
    const std::vector<BindingSlot>& bindings, const std::vector<PushConstantField>& fields, bool addressed)
{
    std::vector<PushConstantField> block;
    if (addressed) {
        block.reserve(bindings.size() + fields.size());
        for (const auto& binding : bindings)
            block.push_back({ .name = "addr_" + binding.name, .format = Kakshya::GpuDataFormat::VEC2_U32 });
    }
    block.insert(block.end(), fields.begin(), fields.end());
    return block;
}

/**
 * @struct FunctionDef
 * @brief A standalone function emitted before main() in the generated GLSL.
 *
 * Body text is injected verbatim between the braces of the emitted signature.
 * Consumed by the GLSL kernel path only: the SPIR-V assembly emitter has no
 * function-call lowering and ignores this list.
 */
struct FunctionDef {
    std::string return_type;
    std::string name;
    std::string params;
    std::string body;
};

/**
 * @struct ShaderSpec
 * @brief Complete declarative description of a generated compute shader.
 *
 * Pure value type. Consumed by ShaderFoundry::load_shader(const ShaderSpec&)
 * which emits SPIR-V assembly via VKShaderModule::emit_spirv_asm() and
 * assembles it via VKShaderModule::create_from_spirv_asm(). No shaderc
 * or GLSL toolchain is involved.
 *
 * The op field selects a named operation the emitter knows how to lower
 * to SPIR-V opcodes deterministically. PC fields are consumed in
 * declaration order as operands.
 *
 * @code
 * auto spec = ShaderSpec::Assemble{}
 *     .ssbo("sig", BindingDirection::InOut, Kakshya::GpuDataFormat::FLOAT32)
 *     .pc("gain")
 *     .pc("offset")
 *     .op(KernelOp::ScaleOffset)
 *     .build();
 * @endcode
 */
struct ShaderSpec {
    KernelTemplate tmpl { KernelTemplate::Elementwise };
    KernelOp op { KernelOp::Scale };
    ReductionMap map { ReductionMap::Identity }; ///< SegmentedReduction only.
    uint32_t points { 0 }; ///< FFT only. Points per window.
    SpectrumOutput spectrum { SpectrumOutput::Complex }; ///< FFT only.
    uint32_t descriptors { 0 }; ///< FFT with SpectrumOutput::Projection only. Rows of weights.
    PairMap pair_map { PairMap::Product }; ///< LaggedPair only.
    bool centred { false }; ///< LaggedPair only. Subtract each window's mean from both operands first.
    WordPairOp word_op { WordPairOp::Add }; ///< WordPairMap only.
    /**
     * Of the word pair templates SegmentedReduction, FFT, LaggedPair,
     * WordPairMap, SegmentedArgMax, OverlapAdd, ComplexMultiplyAccumulate and StockhamPass,
     * and of float32 StridedMap, StridedPair and an Elementwise of the bindings a, b and
     * result with the push constant count, whose op is one of StridedPair other than Fill.
     * The buffers are reached through
     * device addresses in the push constants instead of descriptor bindings, so
     * the shaders of one context can each read different buffers. The declared
     * ssbos name the operands, and the push block is push_block_fields().
     *
     * Also of a user kernel, whose body reads and writes its buffers by name as ever
     * and whose i counts along x and then y. Such a kernel binds no images.
     */
    bool addressed { false };
    std::vector<BindingSlot> bindings;
    std::vector<PushConstantField> pc_fields;
    std::array<uint32_t, 3> workgroup_size { 256, 1, 1 };
    uint32_t push_constant_bytes { 0 };
    std::vector<FunctionDef> functions; ///< Emitted before main(). GLSL path only.
    std::string glsl_preamble; ///< Global declarations emitted before the functions, such as shared arrays. GLSL path only.
    std::optional<KernelSource> kernel; ///< When set, KernelOp is ignored.

    /**
     * @class Assemble
     * @brief Fluent assembler producing a ShaderSpec.
     *
     * Binding indices are assigned in declaration order starting at 1.
     */
    class Assemble {
    public:
        Assemble() = default;

        /** @brief Set the kernel template. Defaults to Elementwise. */
        Assemble& tmpl(KernelTemplate t)
        {
            m_tmpl = t;
            return *this;
        }

        /**
         * @brief Set the named operation the emitter will lower to SPIR-V.
         * @param o KernelOp value.
         */
        Assemble& op(KernelOp o)
        {
            m_op = o;
            return *this;
        }

        /** @brief Set the pointwise map of a SegmentedReduction. */
        Assemble& map(ReductionMap m)
        {
            m_map = m;
            return *this;
        }

        /** @brief Set the points per window of an FFT. */
        Assemble& points(uint32_t n)
        {
            m_points = n;
            return *this;
        }

        /** @brief Set what an FFT writes for each window. */
        Assemble& spectrum(SpectrumOutput s)
        {
            m_spectrum = s;
            return *this;
        }

        /** @brief Set the rows of weights of a projecting FFT. */
        Assemble& descriptors(uint32_t n)
        {
            m_descriptors = n;
            return *this;
        }

        /** @brief Set the pairwise map of a LaggedPair. */
        Assemble& pair_map(PairMap m)
        {
            m_pair_map = m;
            return *this;
        }

        /** @brief Subtract each window's mean from both operands of a LaggedPair before the map. */
        Assemble& centred(bool c = true)
        {
            m_centred = c;
            return *this;
        }

        /** @brief Set the operation of a WordPairMap. */
        Assemble& word_op(WordPairOp o)
        {
            m_word_op = o;
            return *this;
        }

        /** @brief Reach the buffers through device addresses. See ShaderSpec::addressed. */
        Assemble& addressed(bool value = true)
        {
            m_addressed = value;
            return *this;
        }

        Assemble& start_set(uint32_t s)
        {
            m_set = s;
            return *this;
        }

        Assemble& start_binding(uint32_t n)
        {
            m_next_binding = n;
            return *this;
        }

        /**
         * @brief Declare an SSBO binding.
         */
        Assemble& ssbo(std::string name, BindingDirection direction, Kakshya::GpuDataFormat format,
            Kakshya::DataModality modality = Kakshya::DataModality::SCALAR_F32)
        {
            m_bindings.push_back({
                .name = std::move(name),
                .direction = direction,
                .format = format,
                .modality = modality,
                .set = m_set,
                .binding_index = m_next_binding++,
            });
            return *this;
        }

        /**
         * @brief Declare an SSBO that holds an array of a described struct, whose members the kernel reads and writes by name.
         *
         * The struct is declared in the shader under its own name, laid out as Kakshya::pack_gpu_records writes it.
         * @code
         * .records<Boid>("boids", BindingDirection::InOut)
         * .pc("dt")
         * .kernel(MF_KERNEL([](Boid* boids, float dt, uint32_t i) {
         *     boids[i].position += boids[i].velocity * dt;
         * }))
         * @endcode
         */
        template <Reflect::Described T>
        Assemble& records(std::string name, BindingDirection direction)
        {
            ssbo(std::move(name), direction, Kakshya::GpuDataFormat::UINT32);
            m_bindings.back().record = Kakshya::gpu_record_layout<T>();
            return *this;
        }

        /**
         * @brief Declare a sampled image binding (sampler2D).
         */
        Assemble& texture(std::string name)
        {
            m_bindings.push_back({
                .name = std::move(name),
                .direction = BindingDirection::Input,
                .format = Kakshya::GpuDataFormat::VEC4_F32,
                .modality = Kakshya::DataModality::TEXTURE_2D,
                .binding_index = m_next_binding++,
            });
            return *this;
        }

        /**
         * @brief Declare a storage image binding (image2D).
         */
        Assemble& storage_image(
            std::string name,
            BindingDirection direction = BindingDirection::Output)
        {
            m_bindings.push_back({
                .name = std::move(name),
                .direction = direction,
                .format = Kakshya::GpuDataFormat::VEC4_F32,
                .modality = Kakshya::DataModality::IMAGE_2D,
                .binding_index = m_next_binding++,
            });
            return *this;
        }

        /**
         * @brief Declare a push constant field with explicit format.
         */
        Assemble& pc(std::string name, Kakshya::GpuDataFormat format)
        {
            m_pc_fields.push_back({ .name = std::move(name), .format = format });
            return *this;
        }

        /** @brief Declare a float push constant field. */
        Assemble& pc(std::string name)
        {
            return pc(std::move(name), Kakshya::GpuDataFormat::FLOAT32);
        }

        /** @brief Override workgroup size. Defaults to {256, 1, 1}. */
        Assemble& workgroup(uint32_t x, uint32_t y = 1, uint32_t z = 1)
        {
            m_workgroup = { x, y, z };
            return *this;
        }

        /**
         * @brief Declare a function emitted before main() in the generated GLSL.
         * @param return_type GLSL return type spelling.
         * @param name        Function name, callable from the kernel body.
         * @param params      Parameter list verbatim, including types ("vec3 p").
         * @param body        Function body text without the enclosing braces.
         *
         * Requires a kernel supplied via MF_KERNEL. Names are emitted as given;
         * two functions sharing a name produce a GLSL redefinition error rather
         * than a silent override.
         */
        Assemble& function(
            std::string return_type,
            std::string name,
            std::string params,
            std::string body)
        {
            m_functions.push_back({ .return_type = std::move(return_type),
                .name = std::move(name),
                .params = std::move(params),
                .body = std::move(body) });
            return *this;
        }

        /**
         * @brief Declare global GLSL text emitted after the push constants and before the functions.
         *
         * For declarations a function cannot hold, such as shared memory arrays.
         * Requires a kernel supplied via MF_KERNEL.
         */
        Assemble& preamble(std::string text)
        {
            m_preamble = std::move(text);
            return *this;
        }

        /**
         * @brief Supply a user kernel via MF_KERNEL. When set, KernelOp is ignored.
         * @param ks KernelSource produced by MF_KERNEL. If its param_names is
         *        empty, build() fills it from the declared bindings, then the
         *        push constant fields, then a trailing "i".
         */
        Assemble& kernel(KernelSource ks)
        {
            m_kernel = std::move(ks);
            return *this;
        }

        /** @brief Finalise and return the ShaderSpec. */
        [[nodiscard]] ShaderSpec build()
        {
            const uint32_t pc_bytes = push_constant_layout(push_block_fields(m_bindings, m_pc_fields, m_addressed)).size;

            if (m_kernel.has_value() && m_kernel->param_names.empty()) {
                auto& names = m_kernel->param_names;
                names.reserve(m_bindings.size() + m_pc_fields.size() + 1);
                for (const auto& b : m_bindings)
                    names.push_back(b.name);
                for (const auto& f : m_pc_fields)
                    names.push_back(f.name);
                names.emplace_back("i");
            }

            return ShaderSpec {
                .tmpl = m_tmpl,
                .op = m_op,
                .map = m_map,
                .points = m_points,
                .spectrum = m_spectrum,
                .descriptors = m_descriptors,
                .pair_map = m_pair_map,
                .centred = m_centred,
                .word_op = m_word_op,
                .addressed = m_addressed,
                .bindings = std::move(m_bindings),
                .pc_fields = std::move(m_pc_fields),
                .workgroup_size = m_workgroup,
                .push_constant_bytes = pc_bytes,
                .functions = std::move(m_functions),
                .glsl_preamble = std::move(m_preamble),
                .kernel = std::move(m_kernel),
            };
        }

    private:
        KernelTemplate m_tmpl { KernelTemplate::Elementwise };
        KernelOp m_op { KernelOp::Scale };
        ReductionMap m_map { ReductionMap::Identity };
        uint32_t m_points { 0 };
        SpectrumOutput m_spectrum { SpectrumOutput::Complex };
        uint32_t m_descriptors { 0 };
        PairMap m_pair_map { PairMap::Product };
        bool m_centred { false };
        WordPairOp m_word_op { WordPairOp::Add };
        bool m_addressed { false };
        std::vector<BindingSlot> m_bindings;
        std::vector<PushConstantField> m_pc_fields;
        std::array<uint32_t, 3> m_workgroup { 256, 1, 1 };
        uint32_t m_set { 0 };
        uint32_t m_next_binding { 0 };
        std::vector<FunctionDef> m_functions;
        std::string m_preamble;
        std::optional<KernelSource> m_kernel;
    };
};

/**
 * @brief Stringifies a kernel lambda for use with ShaderSpec::Assemble::kernel().
 *
 * The lambda is never evaluated. Its text is captured at the call site and
 * parsed into parameter names and a body by KernelSource::parse(). Parameter
 * names must match the binding and push constant field names declared on the
 * enclosing ShaderSpec in declaration order.
 *
 * @code
 * .kernel(MF_KERNEL([](float* sig, float gain, uint32_t i) {
 *     sig[i] *= gain;
 * }))
 * @endcode
 */
#define MF_KERNEL(lambda) \
    MayaFlux::Portal::Graphics::KernelSource::parse(#lambda)

namespace detail {

    /**
     * @brief Which soft-double functions a generated module needs.
     *
     * The functions are IEEE 754 double arithmetic on word pairs (uvec2, x the
     * low word, y the high word) built from 32-bit integer ops, so they need
     * neither shaderFloat64 nor shaderInt64.
     */
    struct SoftDoubleUse {
        bool add { false };
        bool mul { false };
        bool less { false };
        bool div { false };
        bool sqrt { false };
        bool to_float32 { false };
    };

    /**
     * @brief Assembly text for the requested soft-double functions.
     *
     * declarations holds the types and constants for the global section.
     * functions holds the OpFunction bodies and follows every global
     * declaration. Both rely on %u32, %bool, %v2u32 and the %glsl import
     * already being declared by the module.
     */
    struct SoftDoubleModule {
        std::string declarations;
        std::string functions;
    };

    /** @brief Function adding two doubles held as uvec2. Rounds to nearest even. */
    inline constexpr std::string_view soft_double_add = "%sd_f64_add";

    /** @brief Function multiplying two doubles held as uvec2. Rounds to nearest even. */
    inline constexpr std::string_view soft_double_mul = "%sd_f64_mul";

    /**
     * @brief Function dividing the first double by the second, held as uvec2.
     *
     * Exactly rounded to nearest even, with IEEE results for zeros, infinities,
     * NaN and subnormals.
     */
    inline constexpr std::string_view soft_double_div = "%sd_f64_div";

    /**
     * @brief Function taking the square root of the first double, held as uvec2.
     *
     * Exactly rounded to nearest even. The second parameter is unused. The root of
     * a negative non-zero value is NaN and the root of -0.0 is -0.0.
     */
    inline constexpr std::string_view soft_double_sqrt = "%sd_f64_sqrt";

    /**
     * @brief Function converting a double held as uvec2 to the bits of a float32, as a u32.
     *
     * Rounded to nearest even. The second parameter is unused. Bitcast the result to store a float.
     */
    inline constexpr std::string_view soft_double_to_float32 = "%sd_f64_to_f32";

    /**
     * @brief Function returning bool, true when the first double orders before the second.
     *
     * The order is the library order key: -0.0 equals +0.0 and every NaN is the largest.
     */
    inline constexpr std::string_view soft_double_less = "%sd_f64_less";

    /**
     * @brief Emit the requested soft-double functions.
     */
    [[nodiscard]] SoftDoubleModule emit_soft_double(const SoftDoubleUse& use);

    /**
     * @brief Emit the globals, soft-double functions and entry point of the FFT template.
     *
     * Returns an empty string when the spec does not have the template's shape:
     * four VEC2_U32 bindings (five for a projection, with descriptors of at least
     * one), five UINT32 push constants, points a power of two from 2 to 2048 and a
     * power of two workgroup size of at most points / 2.
     */
    [[nodiscard]] std::string emit_fft(const ShaderSpec& spec);

    /**
     * @brief Emit the globals, soft-double functions and entry point of the LaggedPair template.
     *
     * Returns an empty string when the spec does not have the template's shape:
     * two VEC2_U32 bindings, seven UINT32 push constants and a power of two
     * workgroup size from 2 to 1024.
     */
    [[nodiscard]] std::string emit_lagged_pair(const ShaderSpec& spec);

    /**
     * @brief Emit the globals, soft-double function and entry point of the WordPairMap template.
     *
     * Returns an empty string when the spec does not have the template's shape:
     * VEC2_U32 bindings (a, b and result, or a and result for a unary operation),
     * a FLOAT32 result for ToFloat32, UINT32 push constants (one for a unary
     * operation; count, repeat and period for a binary one) and a workgroup
     * size from 1 to 1024.
     */
    [[nodiscard]] std::string emit_word_pair_map(const ShaderSpec& spec);

    /**
     * @brief Emit the globals, soft-double functions and entry point of the OverlapAdd template.
     *
     * Returns an empty string when the spec does not have the template's shape:
     * three VEC2_U32 bindings, six UINT32 push constants and a workgroup size
     * from 1 to 1024.
     */
    [[nodiscard]] std::string emit_overlap_add(const ShaderSpec& spec);

    /**
     * @brief Emit the globals, soft-double functions and entry point of the ComplexMultiplyAccumulate template.
     *
     * Returns an empty string when the spec does not have the template's shape:
     * three VEC2_U32 bindings, ten UINT32 push constants and a workgroup size
     * from 1 to 1024.
     */
    [[nodiscard]] std::string emit_complex_multiply_accumulate(const ShaderSpec& spec);

    /**
     * @brief Emit the globals, soft-double functions and entry point of the StockhamPass template.
     *
     * Returns an empty string when the spec does not have the template's shape:
     * three VEC2_U32 bindings, two UINT32 push constants and a workgroup size
     * from 1 to 1024.
     */
    [[nodiscard]] std::string emit_stockham_pass(const ShaderSpec& spec);

    /**
     * @brief Emit the globals and entry point of the SegmentedArgMax template.
     *
     * Returns an empty string when the spec does not have the template's shape:
     * two VEC2_U32 bindings, three UINT32 push constants and a power of two
     * workgroup size from 2 to 1024.
     */
    [[nodiscard]] std::string emit_segmented_argmax(const ShaderSpec& spec);

    /**
     * @brief Emit the constants and entry point of the Skin template.
     *
     * Returns an empty string when the spec does not have the template's shape: the eight
     * bindings and six UINT32 push constants KernelTemplate::Skin lists and a workgroup size
     * from 1 to 1024.
     */
    [[nodiscard]] std::string emit_skin(const ShaderSpec& spec);

    /**
     * @brief Emit the constants and entry point of the WeightedRecords template.
     *
     * Returns an empty string when the spec does not have the template's shape: five bindings
     * and four UINT32 push constants and a workgroup size from 1 to 1024.
     */
    [[nodiscard]] std::string emit_weighted_records(const ShaderSpec& spec);

    /**
     * @brief Emit the constants and entry point of the CornerNormals template.
     *
     * Returns an empty string when the spec does not have the template's shape: three bindings
     * and three UINT32 push constants and a workgroup size from 1 to 1024.
     */
    [[nodiscard]] std::string emit_corner_normals(const ShaderSpec& spec);

    /**
     * @brief Emit the constants and entry point of the DisplacedRecords template.
     *
     * Returns an empty string when the spec does not have the template's shape: five bindings
     * and five UINT32 push constants and a workgroup size from 1 to 1024.
     */
    [[nodiscard]] std::string emit_displaced_records(const ShaderSpec& spec);

    /** @brief Whether a spec is StridedMap, StridedPair or an addressed Elementwise. */
    [[nodiscard]] bool is_strided(const ShaderSpec& spec) noexcept;

    /** @brief Whether only the kernels of is_strided() have an op. */
    [[nodiscard]] bool is_strided_op(KernelOp op) noexcept;

    /**
     * @brief Emit the decorations, and the globals and entry point, of a kernel of is_strided().
     *
     * Returns empty strings when the spec does not have the template's shape or its op: the
     * bindings and push constants the template lists and a workgroup size from 1 to 1024.
     */
    [[nodiscard]] std::pair<std::string, std::string> emit_strided(const ShaderSpec& spec);

} // namespace detail

} // namespace MayaFlux::Portal::Graphics
