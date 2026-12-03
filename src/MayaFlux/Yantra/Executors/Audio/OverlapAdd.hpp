#pragma once

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/ShaderSpecBinding.hpp"
#include "MayaFlux/Yantra/Executors/WordPairExecutionContext.hpp"

#include "SegmentGeometry.hpp"

/**
 * @file OverlapAdd.hpp
 * @brief Weighted overlap add of frames of doubles on the GPU, exactly, with no fp64 on the device.
 *
 * The OverlapAdd kernel is run on a plain WordPairExecutionContext. This file
 * holds what is specific to it: the spec and the stage.
 */

namespace MayaFlux::Yantra {

/**
 * @brief The spec of an OverlapAdd kernel.
 *
 * Output sample i is the sum over the frames that cover it of the frame's real
 * part times the taper, in frame order, divided by the sum of the squared
 * tapers where that exceeds 1e-10 and left undivided elsewhere. This is the
 * synthesis of Kinesis::Discrete::apply_spectral. Bindings: frames 0, taper 1,
 * result 2.
 *
 * @param workgroup Invocations per group, from 1 to 1024.
 * @param addressed Reach the buffers through device addresses, for the stage that takes them.
 */
[[nodiscard]] inline Portal::Graphics::ShaderSpec overlap_add_spec(uint32_t workgroup = 256, bool addressed = false)
{
    using Portal::Graphics::BindingDirection;
    return Portal::Graphics::ShaderSpec::Assemble {}
        .tmpl(Portal::Graphics::KernelTemplate::OverlapAdd)
        .addressed(addressed)
        .ssbo("frames", BindingDirection::Input, Kakshya::GpuDataFormat::VEC2_U32)
        .ssbo("taper", BindingDirection::Input, Kakshya::GpuDataFormat::VEC2_U32)
        .ssbo("result", BindingDirection::Output, Kakshya::GpuDataFormat::VEC2_U32)
        .pc("length", Kakshya::GpuDataFormat::UINT32)
        .pc("stride", Kakshya::GpuDataFormat::UINT32)
        .pc("offset", Kakshya::GpuDataFormat::UINT32)
        .pc("frames_count", Kakshya::GpuDataFormat::UINT32)
        .pc("hop", Kakshya::GpuDataFormat::UINT32)
        .pc("samples", Kakshya::GpuDataFormat::UINT32)
        .workgroup(workgroup)
        .build();
}

/**
 * @brief The stage that overlap adds complex frames already on the device.
 *
 * The frames are whatever binding 0 resolves to: a shared buffer of the
 * context, or one imported from another context with import_shared, holding
 * interleaved re, im as an FftContext writes its complex result. Only the real
 * parts are read. For the output of an inverse FftContext the frame length and
 * stride are its points.
 *
 * One workgroup count covers samples / workgroup, so samples is limited to the
 * device's maximum workgroup count, 65535 at least, times the workgroup size.
 *
 * @code
 * const auto spec = overlap_add_spec();
 * const auto config = config_from_spec(spec);
 * WordPairExecutionContext context(config, bindings_from_spec(spec), false, "OverlapAdd");
 * context.set_recording(recording);
 * context.import_shared(0, 0, inverse.shared_slot(0, FftContext::result_binding), VEC2_U32);
 * context.record_stages({ overlap_add_stage(context, config,
 *     { .length = points, .stride = points, .offset = 0, .count = windows }, hop, samples, taper) });
 * const auto signal = context.download_words(2, samples);
 * @endcode
 *
 * @param context Context built with config.
 * @param config Config of the spec the context was built from.
 * @param frames Frame length in samples, stride and first offset in complex elements, and frame count.
 * @param hop Output samples between the starts of successive frames.
 * @param samples Output length. Samples no frame covers are zero.
 * @param taper Synthesis coefficients, frames.length of them. Empty is rectangular.
 * @param workgroup Workgroup size of the spec.
 * @throws std::invalid_argument when frames.length, hop or samples is 0, or the taper is shorter than a frame.
 */
[[nodiscard]] inline DependencyStage overlap_add_stage(
    WordPairExecutionContext& context, const GpuComputeConfig& config,
    const SegmentGeometry& frames, uint32_t hop, uint32_t samples,
    std::span<const double> taper = {}, uint32_t workgroup = 256)
{
    if (frames.length == 0 || hop == 0 || samples == 0) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::BufferProcessing,
            std::source_location::current(),
            "overlap_add_stage: the frame length, hop and sample count must be at least 1");
    }
    if (!taper.empty() && taper.size() < frames.length) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::BufferProcessing,
            std::source_location::current(),
            "overlap_add_stage: the taper holds {} coefficients, a frame has {} samples", taper.size(), frames.length);
    }

    std::vector<double> coefficients = taper.empty()
        ? std::vector<double>(frames.length, 1.0)
        : std::vector<double>(taper.begin(), taper.begin() + frames.length);

    const std::array<uint32_t, 6> push { frames.length, frames.stride, frames.offset, frames.count, hop, samples };
    const auto groups = static_cast<uint32_t>((static_cast<size_t>(samples) + workgroup - 1) / workgroup);
    const size_t result_bytes = static_cast<size_t>(samples) * sizeof(uint64_t);

    return DependencyStage {
        .config = config,
        .stage_fn = [&context, coefficients = std::move(coefficients), result_bytes, push](GpuDispatchCore&) {
            context.stage_words(1, coefficients);
            if (!context.shared_buffer_info(0, 2)) {
                context.set_output_size(2, result_bytes);
            }
            context.set_push_constants(push);
        },
        .explicit_groups = std::array<uint32_t, 3> { groups, 1U, 1U },
    };
}

/**
 * @brief The stage of an addressed spec, whose frames, taper and result are device addresses.
 *
 * As the other overlap_add_stage, with the taper already on the device,
 * frames.length doubles of it.
 *
 * @param config Config of overlap_add_spec(workgroup, true).
 * @throws std::invalid_argument when frames.length, hop or samples is 0.
 */
[[nodiscard]] inline DependencyStage overlap_add_stage(
    const GpuComputeConfig& config, const SegmentGeometry& frames, uint32_t hop, uint32_t samples,
    uint64_t values, uint64_t taper, uint64_t result, uint32_t workgroup = 256)
{
    if (frames.length == 0 || hop == 0 || samples == 0) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::BufferProcessing,
            std::source_location::current(),
            "overlap_add_stage: the frame length, hop and sample count must be at least 1");
    }

    const std::array<uint64_t, 3> addresses { values, taper, result };
    const std::array<uint32_t, 6> fields { frames.length, frames.stride, frames.offset, frames.count, hop, samples };
    const auto groups = static_cast<uint32_t>((static_cast<size_t>(samples) + workgroup - 1) / workgroup);

    return DependencyStage {
        .config = config,
        .stage_fn = [push = addressed_push(addresses, fields)](GpuDispatchCore& core) {
            core.set_push_constants(push.data(), push.size());
        },
        .explicit_groups = std::array<uint32_t, 3> { groups, 1U, 1U },
    };
}

} // namespace MayaFlux::Yantra
