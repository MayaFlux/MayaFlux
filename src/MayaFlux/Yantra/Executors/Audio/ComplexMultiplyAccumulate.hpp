#pragma once

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/ShaderSpecBinding.hpp"
#include "MayaFlux/Yantra/Executors/WordPairExecutionContext.hpp"

/**
 * @file ComplexMultiplyAccumulate.hpp
 * @brief Sums of complex products of doubles on the GPU, exactly rounded, with no fp64 on the device.
 *
 * The product of two spectra, the cross spectrum with a conjugate, and the sum
 * over partitions of partitioned convolution are one kernel with different
 * geometries.
 */

namespace MayaFlux::Yantra {

/**
 * @struct ComplexOperand
 * @brief Where one operand of a complex sum is read, in complex elements.
 */
struct ComplexOperand {
    /** Element read for row 0, term 0, column 0. */
    uint32_t offset { 0 };
    /** Elements from one row to the next. */
    int32_t row_step { 0 };
    /** Elements from one term to the next, negative to walk back through earlier blocks. */
    int32_t term_step { 0 };
};

/**
 * @struct ComplexSumGeometry
 * @brief The shape of a complex multiply and accumulate.
 *
 * Result element r * width + k is the sum over p below terms of
 * a[offset + r * row_step + p * term_step + k] times b at the same expression
 * with its own operand.
 *
 * Uniformly partitioned convolution of blocks of width bins with a kernel of
 * P partitions, over a history that begins with P - 1 blocks of zeros:
 * @code
 * ComplexSumGeometry geometry {
 *     .width = width, .rows = blocks, .terms = P,
 *     .a = { .offset = (P - 1) * width, .row_step = int32_t(width), .term_step = -int32_t(width) },
 *     .b = { .offset = 0, .row_step = 0, .term_step = int32_t(width) },
 * };
 * @endcode
 */
struct ComplexSumGeometry {
    uint32_t width { 0 };
    uint32_t rows { 0 };
    uint32_t terms { 1 };
    ComplexOperand a;
    ComplexOperand b;
    /** Conjugate b, as a correlation does. */
    bool conjugate { false };
};

/**
 * @brief The spec of a ComplexMultiplyAccumulate kernel.
 *
 * Bindings: a 0, b 1, result 2, each interleaved re, im.
 *
 * @param workgroup Invocations per group, from 1 to 1024.
 * @param addressed Reach the buffers through device addresses, for the stage that takes them.
 */
[[nodiscard]] inline Portal::Graphics::ShaderSpec complex_multiply_accumulate_spec(
    uint32_t workgroup = 256, bool addressed = false)
{
    using Portal::Graphics::BindingDirection;
    auto assemble = Portal::Graphics::ShaderSpec::Assemble {};
    assemble.tmpl(Portal::Graphics::KernelTemplate::ComplexMultiplyAccumulate)
        .addressed(addressed)
        .ssbo("a", BindingDirection::Input, Kakshya::GpuDataFormat::VEC2_U32)
        .ssbo("b", BindingDirection::Input, Kakshya::GpuDataFormat::VEC2_U32)
        .ssbo("result", BindingDirection::Output, Kakshya::GpuDataFormat::VEC2_U32);
    for (const char* field : { "width", "rows", "terms", "a_offset", "a_row", "a_term",
             "b_offset", "b_row", "b_term", "conjugate" }) {
        assemble.pc(field, Kakshya::GpuDataFormat::UINT32);
    }
    return assemble.workgroup(workgroup).build();
}

namespace detail {

    /** @brief The push fields of a geometry, after refusing one that cannot be read. */
    [[nodiscard]] inline std::array<uint32_t, 10> complex_sum_fields(const ComplexSumGeometry& geometry)
    {
        const auto lowest = [&](const ComplexOperand& operand) {
            const int64_t rows = static_cast<int64_t>(geometry.rows) - 1;
            const int64_t terms = std::max<int64_t>(static_cast<int64_t>(geometry.terms) - 1, 0);
            return static_cast<int64_t>(operand.offset)
                + std::min<int64_t>(rows * operand.row_step, 0)
                + std::min<int64_t>(terms * operand.term_step, 0);
        };
        if (geometry.width == 0 || geometry.rows == 0 || lowest(geometry.a) < 0 || lowest(geometry.b) < 0) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::BufferProcessing,
                std::source_location::current(),
                "complex sum: the width and rows must be at least 1 and no operand may be read before its start");
        }
        return {
            geometry.width, geometry.rows, geometry.terms,
            geometry.a.offset, static_cast<uint32_t>(geometry.a.row_step), static_cast<uint32_t>(geometry.a.term_step),
            geometry.b.offset, static_cast<uint32_t>(geometry.b.row_step), static_cast<uint32_t>(geometry.b.term_step),
            geometry.conjugate ? 1U : 0U
        };
    }

    [[nodiscard]] inline std::array<uint32_t, 3> complex_sum_groups(const ComplexSumGeometry& geometry, uint32_t workgroup)
    {
        const size_t outputs = static_cast<size_t>(geometry.rows) * geometry.width;
        return { static_cast<uint32_t>((outputs + workgroup - 1) / workgroup), 1U, 1U };
    }

}

/**
 * @brief The stage that sums complex products of operands already on the device.
 *
 * The operands are whatever bindings 0 and 1 resolve to. One thread runs per
 * output element along one axis, so rows * width is limited to the device's
 * maximum workgroup count, 65535 at least, times the workgroup size.
 *
 * @param context Context built with config.
 * @param config Config of the spec the context was built from.
 * @param geometry Shape and where each operand is read.
 * @param workgroup Workgroup size of the spec.
 * @throws std::invalid_argument when width or rows is 0 or an operand would be read before its start.
 */
[[nodiscard]] inline DependencyStage complex_multiply_accumulate_stage(
    WordPairExecutionContext& context, const GpuComputeConfig& config, const ComplexSumGeometry& geometry,
    uint32_t workgroup = 256)
{
    const auto fields = detail::complex_sum_fields(geometry);
    const size_t result_bytes = static_cast<size_t>(geometry.rows) * geometry.width * 2U * sizeof(uint64_t);

    return DependencyStage {
        .config = config,
        .stage_fn = [&context, result_bytes, fields](GpuDispatchCore&) {
            if (!context.shared_buffer_info(0, 2)) {
                context.set_output_size(2, result_bytes);
            }
            context.set_push_constants(fields);
        },
        .explicit_groups = detail::complex_sum_groups(geometry, workgroup),
    };
}

/**
 * @brief The stage of an addressed spec, whose operands and result are device addresses.
 *
 * @param config Config of complex_multiply_accumulate_spec(workgroup, true).
 */
[[nodiscard]] inline DependencyStage complex_multiply_accumulate_stage(
    const GpuComputeConfig& config, const ComplexSumGeometry& geometry,
    uint64_t a, uint64_t b, uint64_t result, uint32_t workgroup = 256)
{
    const std::array<uint64_t, 3> addresses { a, b, result };

    return DependencyStage {
        .config = config,
        .stage_fn = [push = addressed_push(addresses, detail::complex_sum_fields(geometry))](GpuDispatchCore& core) {
            core.set_push_constants(push.data(), push.size());
        },
        .explicit_groups = detail::complex_sum_groups(geometry, workgroup),
    };
}

} // namespace MayaFlux::Yantra
