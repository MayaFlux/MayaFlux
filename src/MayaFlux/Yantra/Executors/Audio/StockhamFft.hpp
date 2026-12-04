#pragma once

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/ShaderSpecBinding.hpp"
#include "MayaFlux/Yantra/Executors/WordPairExecutionContext.hpp"

#include <bit>

/**
 * @file StockhamFft.hpp
 * @brief FFTs of any power of two length on the GPU, in doubles on word pairs.
 *
 * FftContext transforms many windows of up to 2048 points in shared memory.
 * This transforms one long sequence through device buffers, a pass per power of
 * two, for work such as convolution that needs a whole signal at once.
 */

namespace MayaFlux::Yantra {

/**
 * @brief The spec of a StockhamPass kernel, reached through device addresses.
 *
 * Bindings: source 0, twiddle 1, result 2.
 *
 * @param workgroup Invocations per group, from 1 to 1024.
 */
[[nodiscard]] inline Portal::Graphics::ShaderSpec stockham_pass_spec(uint32_t workgroup = 256)
{
    using Portal::Graphics::BindingDirection;
    return Portal::Graphics::ShaderSpec::Assemble {}
        .tmpl(Portal::Graphics::KernelTemplate::StockhamPass)
        .addressed()
        .ssbo("source", BindingDirection::Input, Kakshya::GpuDataFormat::VEC2_U32)
        .ssbo("twiddle", BindingDirection::Input, Kakshya::GpuDataFormat::VEC2_U32)
        .ssbo("result", BindingDirection::Output, Kakshya::GpuDataFormat::VEC2_U32)
        .pc("half", Kakshya::GpuDataFormat::UINT32)
        .pc("span", Kakshya::GpuDataFormat::UINT32)
        .workgroup(workgroup)
        .build();
}

/** @brief Whether the transform of these points ends in the scratch buffer. */
[[nodiscard]] inline bool stockham_ends_in_scratch(size_t points)
{
    return (std::countr_zero(points) & 1) != 0;
}

/**
 * @brief The stages of one transform, one per pass, in the order they must run.
 *
 * The input is overwritten. The result is in natural order, in scratch when
 * stockham_ends_in_scratch() and back in values otherwise, and is not scaled:
 * an inverse needs dividing by points. The direction is that of the twiddle
 * factors, FftContext::twiddles(points, inverse).
 *
 * @param config Config of stockham_pass_spec(workgroup).
 * @param points Complex elements, a power of two of at least 2. One thread runs per butterfly along one axis,
 *        so points / 2 is limited to the device's maximum workgroup count, 65535 at least, times the workgroup.
 * @param values Device address of the interleaved re, im input.
 * @param scratch Device address of a second buffer of the same size.
 * @param twiddle Device address of the twiddle factors.
 * @param workgroup Workgroup size of the spec.
 * @throws std::invalid_argument when points is not a power of two of at least 2.
 */
[[nodiscard]] inline std::vector<DependencyStage> stockham_stages(
    const GpuComputeConfig& config, size_t points, uint64_t values, uint64_t scratch, uint64_t twiddle,
    uint32_t workgroup = 256)
{
    if (points < 2 || !std::has_single_bit(points) || points > (size_t { 1 } << 30)) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::BufferProcessing,
            std::source_location::current(), "stockham_stages: {} points is not a power of two of at least 2", points);
    }

    const auto half = static_cast<uint32_t>(points / 2);
    std::vector<DependencyStage> stages;
    uint64_t source = values;
    uint64_t result = scratch;
    for (uint32_t span = 1; span <= half; span *= 2) {
        const std::array<uint64_t, 3> addresses { source, twiddle, result };
        const std::array<uint32_t, 2> fields { half, span };
        stages.push_back(DependencyStage {
            .config = config,
            .stage_fn = [push = addressed_push(addresses, fields)](GpuDispatchCore& core) {
                core.set_push_constants(push.data(), push.size());
            },
            .explicit_groups = std::array<uint32_t, 3> { (half + workgroup - 1) / workgroup, 1U, 1U },
        });
        std::swap(source, result);
    }
    return stages;
}

} // namespace MayaFlux::Yantra
