#pragma once

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/ShaderSpecBinding.hpp"
#include "MayaFlux/Yantra/Executors/WordPairExecutionContext.hpp"

/**
 * @file WordPairMap.hpp
 * @brief Element-wise IEEE double arithmetic on the GPU, exactly rounded, with no fp64 on the device.
 *
 * The WordPairMap kernel is run on a plain WordPairExecutionContext. This file
 * holds what is specific to it: the spec and the stage.
 */

namespace MayaFlux::Yantra {

/**
 * @brief True for an operation that takes no second operand.
 */
[[nodiscard]] constexpr bool word_pair_unary(Portal::Graphics::WordPairOp op) noexcept
{
    return op == Portal::Graphics::WordPairOp::Sqrt || op == Portal::Graphics::WordPairOp::ToFloat32
        || op == Portal::Graphics::WordPairOp::PairPower;
}

/**
 * @brief Bytes of one result element: a word pair, or a float32 for ToFloat32.
 */
[[nodiscard]] constexpr size_t word_pair_result_bytes(Portal::Graphics::WordPairOp op) noexcept
{
    return op == Portal::Graphics::WordPairOp::ToFloat32 ? sizeof(float) : sizeof(uint64_t);
}

/**
 * @brief The spec of a WordPairMap kernel.
 *
 * Result i is op(a[i], b[i]) in the template's emulated IEEE 754 binary64
 * arithmetic, rounded to nearest even, with the IEEE results for signed zeros,
 * infinities, NaN and subnormals. Sqrt, ToFloat32 and PairPower take only a. Bindings:
 * a 0, b 1, result 2, or a 0 and result 1 for those three. The result of ToFloat32
 * is float32, the double rounded to nearest even, so it can feed a network.
 *
 * A binary kernel takes three UINT32 push constants, count, repeat and period,
 * and reads b[(i / repeat) % period] for result i; repeat and period must be at
 * least 1. word_pair_map_stage sets them, b[i] unless the second operand says
 * otherwise. A unary kernel takes count alone.
 *
 * @param op Operation applied to every element.
 * @param workgroup Invocations per group, from 1 to 1024.
 * @param addressed Reach the operands through device addresses, for the stage that takes them.
 */
[[nodiscard]] inline Portal::Graphics::ShaderSpec word_pair_map_spec(
    Portal::Graphics::WordPairOp op, uint32_t workgroup = 256, bool addressed = false)
{
    using Portal::Graphics::BindingDirection;
    auto assemble = Portal::Graphics::ShaderSpec::Assemble {};
    assemble.tmpl(Portal::Graphics::KernelTemplate::WordPairMap)
        .addressed(addressed)
        .word_op(op)
        .ssbo("a", BindingDirection::Input, Kakshya::GpuDataFormat::VEC2_U32);
    if (!word_pair_unary(op)) {
        assemble.ssbo("b", BindingDirection::Input, Kakshya::GpuDataFormat::VEC2_U32);
    }
    const auto result = op == Portal::Graphics::WordPairOp::ToFloat32 ? Kakshya::GpuDataFormat::FLOAT32 : Kakshya::GpuDataFormat::VEC2_U32;
    assemble.ssbo("result", BindingDirection::Output, result)
        .pc("count", Kakshya::GpuDataFormat::UINT32);
    if (!word_pair_unary(op)) {
        assemble.pc("repeat", Kakshya::GpuDataFormat::UINT32)
            .pc("period", Kakshya::GpuDataFormat::UINT32);
    }
    return assemble.workgroup(workgroup).build();
}

/**
 * @brief The stage that applies the operation to count elements whose operands are already on the device.
 *
 * The operands are whatever the context's bindings resolve to: shared buffers
 * of the context, or buffers imported from another context with
 * import_shared. Nothing is staged from the host. Give the context that owns
 * the operands and this one the same recording, and record the owner's stage
 * first.
 *
 * @code
 * producer.ensure_shared_buffer(0, 2, count, GpuBufferBinding::ElementType::VEC2_U32);
 * consumer.import_shared(0, 0, producer, 0, 2, GpuBufferBinding::ElementType::VEC2_U32);
 * producer.record_stages({ word_pair_map_stage(producer, product_config, WordPairOp::Mul, a, b) });
 * consumer.record_stages({ word_pair_map_stage(consumer, root_config, WordPairOp::Sqrt, count) });
 * const auto roots = consumer.download_words(1, count);
 * @endcode
 *
 * @param context Context built with config.
 * @param config Config of the spec the context was built from.
 * @param op Operation of the spec.
 * @param count Elements to compute. The operand buffers must hold at least this many.
 * @param workgroup Workgroup size of the spec.
 */
[[nodiscard]] inline DependencyStage word_pair_map_stage(
    WordPairExecutionContext& context, const GpuComputeConfig& config, Portal::Graphics::WordPairOp op,
    size_t count, uint32_t workgroup = 256)
{
    if (op == Portal::Graphics::WordPairOp::PairPower && count % 2 != 0) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::BufferProcessing,
            std::source_location::current(), "word_pair_map_stage: PairPower takes pairs and was given {} elements", count);
    }

    const bool unary = word_pair_unary(op);
    const uint32_t result_binding = unary ? 1U : 2U;
    const std::array<uint32_t, 3> push {
        static_cast<uint32_t>(count), 1U, std::max<uint32_t>(1U, static_cast<uint32_t>(count))
    };
    const size_t push_bytes = (unary ? 1U : 3U) * sizeof(uint32_t);
    const uint32_t groups = std::max<uint32_t>(1U, static_cast<uint32_t>((count + workgroup - 1) / workgroup));

    return DependencyStage {
        .config = config,
        .stage_fn = [&context, count, result_binding, element_bytes = word_pair_result_bytes(op), push, push_bytes](GpuDispatchCore&) {
            if (!context.shared_buffer_info(0, result_binding)) {
                context.set_output_size(result_binding, count * element_bytes);
            }
            context.set_push_constants(push.data(), push_bytes);
        },
        .explicit_groups = std::array<uint32_t, 3> { groups, 1U, 1U },
    };
}

/**
 * @struct WordPairOperand
 * @brief Where one operand of a WordPairMap stage comes from.
 *
 * A host sequence is staged by the stage. An operand on the device is whatever
 * its binding already resolves to, a shared buffer of the context or one
 * imported from another context.
 *
 * The second operand may repeat, so that one short sequence serves a long first
 * one. A mask of one value per bin applied to windows of interleaved complex:
 * @code
 * WordPairOperand(mask).repeating(points, 2)
 * @endcode
 */
struct WordPairOperand {
    std::span<const double> host;
    bool resident { false };
    /** Consecutive results that read the same element. */
    uint32_t repeat { 1 };
    /** Elements after which the operand starts again, 0 for never. */
    size_t period { 0 };

    /**
     * @brief The same operand read at (i / each) % elements. Second operand only.
     * @param elements Elements in one pass of the operand, 0 for no wrap.
     * @param each Consecutive results that read the same element, at least 1.
     */
    [[nodiscard]] WordPairOperand repeating(size_t elements, uint32_t each = 1) const
    {
        WordPairOperand operand = *this;
        operand.period = elements;
        operand.repeat = each;
        return operand;
    }

    WordPairOperand() = default;
    WordPairOperand(std::span<const double> values)
        : host(values)
    {
    }

    WordPairOperand(const std::vector<double>& values)
        : host(values)
    {
    }

    /** @brief The operand is already on the device. */
    [[nodiscard]] static WordPairOperand on_device()
    {
        WordPairOperand operand;
        operand.resident = true;
        return operand;
    }
};

/**
 * @brief The stage that applies the operation to count elements, each operand from the host or the device.
 *
 * @code
 * consumer.record_stages({ word_pair_map_stage(*consumer, config, WordPairOp::Div, count,
 *     WordPairOperand::on_device(), divisors) });
 * @endcode
 *
 * @param context Context built with config.
 * @param config Config of the spec the context was built from.
 * @param op Operation of the spec.
 * @param count Elements to compute.
 * @param a First operand. A host operand must hold at least count elements. It cannot repeat.
 * @param b Second operand, ignored by a unary operation. A host operand must hold the elements it is
 *          read at: its period, or without one count / repeat rounded up.
 * @param workgroup Workgroup size of the spec.
 * @throws std::invalid_argument when a host operand holds too few elements, a repeats, or b repeats 0 times.
 */
[[nodiscard]] inline DependencyStage word_pair_map_stage(
    WordPairExecutionContext& context, const GpuComputeConfig& config, Portal::Graphics::WordPairOp op,
    size_t count, const WordPairOperand& a, const WordPairOperand& b, uint32_t workgroup = 256)
{
    const bool unary = word_pair_unary(op);
    if (a.repeat != 1 || a.period != 0) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::BufferProcessing,
            std::source_location::current(), "word_pair_map_stage: only the second operand can repeat");
    }
    if (!unary && b.repeat == 0) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::BufferProcessing,
            std::source_location::current(), "word_pair_map_stage: an operand repeats each element at least once");
    }

    const size_t each = unary ? 1 : b.repeat;
    const size_t reached = (count + each - 1) / each;
    const size_t b_elements = b.period != 0 ? b.period : reached;

    const auto check = [](const WordPairOperand& operand, size_t required) {
        if (!operand.resident && operand.host.size() < required) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::BufferProcessing,
                std::source_location::current(),
                "word_pair_map_stage: a host operand holds {} elements, {} are required", operand.host.size(), required);
        }
    };
    check(a, count);
    if (!unary) {
        check(b, b_elements);
    }

    const std::array<uint32_t, 3> push {
        static_cast<uint32_t>(count), static_cast<uint32_t>(each),
        std::max<uint32_t>(1U, static_cast<uint32_t>(b.period != 0 ? b.period : count))
    };

    auto stage = word_pair_map_stage(context, config, op, count, workgroup);
    stage.stage_fn = [&context, a, b, unary, count, b_elements, push, resident = std::move(stage.stage_fn)](GpuDispatchCore& core) {
        if (!a.resident) {
            context.stage_words(0, a.host.first(count));
        }
        if (!unary && !b.resident) {
            context.stage_words(1, b.host.first(b_elements));
        }
        resident(core);
        if (!unary) {
            context.set_push_constants(push);
        }
    };
    return stage;
}

/**
 * @brief The stage that applies the operation to every element of two host sequences.
 *
 * The element count is the length of a, or the shorter of a and b for a binary
 * operation. The result is that many doubles.
 *
 * @code
 * const auto spec = word_pair_map_spec(WordPairOp::Div);
 * const auto config = config_from_spec(spec);
 * WordPairExecutionContext context(config, bindings_from_spec(spec), false, "WordPairMap");
 * context.record_stages({ word_pair_map_stage(context, config, WordPairOp::Div, numerators, denominators) });
 * const auto quotients = context.download_words(2, numerators.size());
 * @endcode
 *
 * @param context Context built with config.
 * @param config Config of the spec the context was built from.
 * @param op Operation of the spec.
 * @param a First operand of every element.
 * @param b Second operand of every element, ignored for Sqrt.
 * @param workgroup Workgroup size of the spec.
 */
[[nodiscard]] inline DependencyStage word_pair_map_stage(
    WordPairExecutionContext& context, const GpuComputeConfig& config, Portal::Graphics::WordPairOp op,
    std::span<const double> a, std::span<const double> b, uint32_t workgroup = 256)
{
    const bool unary = word_pair_unary(op);
    const size_t count = unary ? a.size() : std::min(a.size(), b.size());

    return word_pair_map_stage(context, config, op, count, WordPairOperand(a), WordPairOperand(b), workgroup);
}

/**
 * @brief The stage of an addressed spec, whose operands and result are device addresses.
 *
 * One context records any number of these over different buffers, as the stages
 * of TensorKernels are recorded, with no bindings and no imports. Result i is
 * op(a[i], b[(i / repeat) % period]).
 *
 * @code
 * const auto config = config_from_spec(word_pair_map_spec(WordPairOp::Mul, 256, true));
 * context.record_stages({ word_pair_map_stage(config, WordPairOp::Mul, count,
 *     context.shared_buffer_address(0, spectrum), context.shared_buffer_address(0, gains),
 *     context.shared_buffer_address(0, product), 2, points) });
 * @endcode
 *
 * @param config Config of word_pair_map_spec(op, workgroup, true).
 * @param op Operation of the spec.
 * @param count Elements to compute.
 * @param a Device address of the first operand.
 * @param b Device address of the second operand, ignored by a unary operation.
 * @param result Device address of the result.
 * @param repeat Consecutive results that read the same element of b, at least 1.
 * @param period Elements of b after which it starts again, 0 for never.
 * @param workgroup Workgroup size of the spec.
 * @throws std::invalid_argument when repeat is 0 or PairPower is given an odd count.
 */
[[nodiscard]] inline DependencyStage word_pair_map_stage(
    const GpuComputeConfig& config, Portal::Graphics::WordPairOp op, size_t count,
    uint64_t a, uint64_t b, uint64_t result, uint32_t repeat = 1, size_t period = 0, uint32_t workgroup = 256)
{
    if (repeat == 0 || (op == Portal::Graphics::WordPairOp::PairPower && count % 2 != 0)) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::BufferProcessing,
            std::source_location::current(),
            "word_pair_map_stage: an operand repeats each element at least once, and PairPower takes pairs");
    }

    std::vector<uint8_t> push;
    if (word_pair_unary(op)) {
        const std::array<uint64_t, 2> addresses { a, result };
        const std::array<uint32_t, 1> fields { static_cast<uint32_t>(count) };
        push = addressed_push(addresses, fields);
    } else {
        const std::array<uint64_t, 3> addresses { a, b, result };
        const std::array<uint32_t, 3> fields { static_cast<uint32_t>(count), repeat,
            std::max<uint32_t>(1U, static_cast<uint32_t>(period != 0 ? period : count)) };
        push = addressed_push(addresses, fields);
    }
    const uint32_t groups = std::max<uint32_t>(1U, static_cast<uint32_t>((count + workgroup - 1) / workgroup));

    return DependencyStage {
        .config = config,
        .stage_fn = [push = std::move(push)](GpuDispatchCore& core) { core.set_push_constants(push.data(), push.size()); },
        .explicit_groups = std::array<uint32_t, 3> { groups, 1U, 1U },
    };
}

/**
 * @brief Read the float32 results of a ToFloat32 stage recorded on the context.
 *
 * Reads the shared buffer of the result binding when it has one, otherwise the
 * context's own.
 *
 * @param context The context the stage was recorded on.
 * @param count Elements the stage converted.
 */
[[nodiscard]] inline std::vector<float> read_float_results(WordPairExecutionContext& context, size_t count)
{
    std::vector<float> out(count);
    if (count == 0) {
        return out;
    }
    if (context.shared_buffer_info(0, 1)) {
        context.download_shared(0, 1, out.data(), count * sizeof(float));
    } else {
        context.download_binding(1, out.data(), count * sizeof(float));
    }
    return out;
}

} // namespace MayaFlux::Yantra
