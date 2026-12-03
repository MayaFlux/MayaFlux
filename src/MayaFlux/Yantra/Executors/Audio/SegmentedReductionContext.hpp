#pragma once

#include "MayaFlux/Yantra/Executors/ShaderSpecBinding.hpp"
#include "MayaFlux/Yantra/Executors/WordPairExecutionContext.hpp"

#include "SegmentGeometry.hpp"

/**
 * @file SegmentedReductionContext.hpp
 * @brief Reduces segments of doubles on the GPU, exactly, with no fp64 on the device.
 */

namespace MayaFlux::Yantra {

/**
 * @class SegmentedReductionContext
 * @brief One reduction per segment, as one dispatch of the SegmentedReduction template.
 *
 * Values are staged as word pairs and combined by the template's emulated
 * IEEE double arithmetic, so a result agrees with a CPU reduction up to the
 * order the partial results are combined in. The map is applied to each value
 * before the combine. Max and Min follow the library order key, where every
 * NaN is the largest. An empty segment yields the combine's identity: zero for
 * Sum, negative infinity for Max, NaN for Min.
 */
class SegmentedReductionContext : public WordPairExecutionContext {
public:
    /**
     * @param combine Sum, Max or Min.
     * @param map Pointwise map applied before the combine.
     * @param workgroup Invocations per segment. A power of two, at least 2.
     * @param compute_isolated False to record on the graphics queue, as a recording shared with a draw needs.
     */
    SegmentedReductionContext(
        Portal::Graphics::KernelOp combine,
        Portal::Graphics::ReductionMap map = Portal::Graphics::ReductionMap::Identity,
        uint32_t workgroup = 256,
        bool compute_isolated = true)
        : SegmentedReductionContext(reduction_spec(combine, map, workgroup), compute_isolated)
    {
    }

    /**
     * @brief Reduce every segment.
     * @param values Doubles the segments index into.
     * @param geometry Segment length, stride, first offset and count. Every segment must lie inside values.
     * @return One double per segment, empty when there are no segments.
     */
    [[nodiscard]] std::vector<double> reduce(std::span<const double> values, const SegmentGeometry& geometry)
    {
        if (geometry.count == 0) {
            return {};
        }
        stage(values, geometry);
        execute(Datum<std::vector<Kakshya::DataVariant>> {}, ExecutionContext {});

        const auto result = primary_values();
        return { result.begin(), result.end() };
    }

    /**
     * @brief Stage values and geometry for the next dispatch without running it.
     *
     * Follow with dispatch_async and collect_result, then decode_primary, to
     * run the reduction without blocking. reduce is stage followed by a
     * synchronous execute.
     */
    void stage(std::span<const double> values, const SegmentGeometry& geometry)
    {
        stage_words(0, values);
        stage(geometry);
    }

    /**
     * @brief Stage the geometry for values that are already on the device.
     *
     * The values are whatever binding 0 resolves to: a shared buffer of this
     * context, or one imported from another with import_shared. Nothing is
     * staged from the host.
     */
    void stage(const SegmentGeometry& geometry)
    {
        m_segments = geometry.count;
        set_output_size(1, static_cast<size_t>(geometry.count) * sizeof(uint64_t));
        push(Push { .length = geometry.length, .stride = geometry.stride, .offset = geometry.offset });
    }

    /**
     * @brief The spec of the template instance this context drives.
     */
    [[nodiscard]] static Portal::Graphics::ShaderSpec reduction_spec(
        Portal::Graphics::KernelOp combine, Portal::Graphics::ReductionMap map, uint32_t workgroup,
        bool addressed = false)
    {
        using Portal::Graphics::BindingDirection;
        return Portal::Graphics::ShaderSpec::Assemble {}
            .tmpl(Portal::Graphics::KernelTemplate::SegmentedReduction)
            .addressed(addressed)
            .op(combine)
            .map(map)
            .ssbo("values", BindingDirection::Input, Kakshya::GpuDataFormat::VEC2_U32)
            .ssbo("result", BindingDirection::Output, Kakshya::GpuDataFormat::VEC2_U32)
            .pc("length", Kakshya::GpuDataFormat::UINT32)
            .pc("stride", Kakshya::GpuDataFormat::UINT32)
            .pc("offset", Kakshya::GpuDataFormat::UINT32)
            .workgroup(workgroup)
            .build();
    }

protected:
    /**
     * @brief One workgroup per segment.
     */
    [[nodiscard]] std::array<uint32_t, 3> calculate_dispatch_size(
        size_t /*total_elements*/, const DataStructureInfo& /*structure_info*/) const override
    {
        return { m_segments, 1U, 1U };
    }

private:
    struct Push {
        uint32_t length;
        uint32_t stride;
        uint32_t offset;
    };

    SegmentedReductionContext(const Portal::Graphics::ShaderSpec& spec, bool compute_isolated)
        : WordPairExecutionContext(config_from_spec(spec), bindings_from_spec(spec), false, "SegmentedReductionContext", compute_isolated)
    {
    }

    uint32_t m_segments { 1 };
};

/**
 * @brief The stage of an addressed reduction: one value per segment, from and to device addresses.
 *
 * @param config Config of SegmentedReductionContext::reduction_spec(combine, map, workgroup, true).
 * @param geometry Segment length, stride, first offset and count, in doubles.
 * @param values Device address of the doubles.
 * @param result Device address of geometry.count doubles.
 */
[[nodiscard]] inline DependencyStage segmented_reduction_stage(
    const GpuComputeConfig& config, const SegmentGeometry& geometry, uint64_t values, uint64_t result)
{
    const std::array<uint64_t, 2> addresses { values, result };
    const std::array<uint32_t, 3> fields { geometry.length, geometry.stride, geometry.offset };

    return DependencyStage {
        .config = config,
        .stage_fn = [push = addressed_push(addresses, fields)](GpuDispatchCore& core) {
            core.set_push_constants(push.data(), push.size());
        },
        .explicit_groups = std::array<uint32_t, 3> { geometry.count, 1U, 1U },
    };
}

} // namespace MayaFlux::Yantra
