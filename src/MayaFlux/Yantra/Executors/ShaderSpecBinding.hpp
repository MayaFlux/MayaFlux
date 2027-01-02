#pragma once

#include "GpuResourceManager.hpp"
#include "MayaFlux/Portal/Graphics/ShaderFoundry.hpp"
#include "MayaFlux/Portal/Graphics/ShaderSpec.hpp"

namespace MayaFlux::Yantra {

/**
 * @brief Translate a BindingDirection to a GpuBufferBinding::Direction.
 */
[[nodiscard]] inline GpuBufferBinding::Direction to_binding_direction(
    Portal::Graphics::BindingDirection d) noexcept
{
    switch (d) {
    case Portal::Graphics::BindingDirection::Input:
        return GpuBufferBinding::Direction::INPUT;
    case Portal::Graphics::BindingDirection::Output:
        return GpuBufferBinding::Direction::OUTPUT;
    default:
        return GpuBufferBinding::Direction::INPUT_OUTPUT;
    }
}

/**
 * @brief Translate a BindingSlot modality to a GpuBufferBinding::ElementType.
 */
[[nodiscard]] inline GpuBufferBinding::ElementType to_element_type(
    Kakshya::DataModality m, Kakshya::GpuDataFormat fmt) noexcept
{
    switch (m) {
    case Kakshya::DataModality::TEXTURE_2D:
        return GpuBufferBinding::ElementType::IMAGE_SAMPLED;
    case Kakshya::DataModality::IMAGE_2D:
        return GpuBufferBinding::ElementType::IMAGE_STORAGE;
    default:
        break;
    }
    switch (fmt) {
    case Kakshya::GpuDataFormat::UINT32:
    case Kakshya::GpuDataFormat::UINT8:
    case Kakshya::GpuDataFormat::UINT16:
        return GpuBufferBinding::ElementType::UINT32;
    case Kakshya::GpuDataFormat::INT32:
        return GpuBufferBinding::ElementType::INT32;
    case Kakshya::GpuDataFormat::VEC2_U32:
        return GpuBufferBinding::ElementType::VEC2_U32;
    case Kakshya::GpuDataFormat::FLOAT64:
        return GpuBufferBinding::ElementType::FLOAT64;
    default:
        return GpuBufferBinding::ElementType::FLOAT32;
    }
}

/**
 * @brief Derive a GpuBufferBinding list from a ShaderSpec.
 *
 * Translates ShaderSpec binding declarations to the GpuBufferBinding
 * vocabulary understood by GpuResourceManager and any GpuExecutionContext
 * subclass. The result is suitable for passing to declare_buffer_bindings()
 * overrides or directly to GpuResourceManager::initialise().
 */
[[nodiscard]] inline std::vector<GpuBufferBinding> bindings_from_spec(
    const Portal::Graphics::ShaderSpec& spec)
{
    std::vector<GpuBufferBinding> out;
    out.reserve(spec.bindings.size());
    for (const auto& b : spec.bindings) {
        out.push_back({
            .set = b.set,
            .binding = b.binding_index,
            .direction = to_binding_direction(b.direction),
            .element_type = to_element_type(b.modality, b.format),
            .record_bytes = b.record ? b.record->stride : 0U,
        });
    }
    return out;
}

/**
 * @brief Derive a GpuComputeConfig from a ShaderSpec.
 *
 * Compiles (or retrieves cached) the shader via ShaderFoundry and
 * packages the result with workgroup size and push constant size.
 * Returns a config with INVALID_SHADER on compilation failure.
 *
 * Callers use this alongside bindings_from_spec() to configure any
 * concrete GpuExecutionContext subclass without depending on a specific
 * executor type.
 *
 * @code
 * auto spec  = ShaderSpec::Assemble{}
 *     .ssbo("sig", BindingDirection::InOut, Kakshya::GpuDataFormat::FLOAT32)
 *     .pc("gain")
 *     .op(KernelOp::Scale)
 *     .build();
 *
 * auto cfg      = config_from_spec(spec);
 * auto bindings = bindings_from_spec(spec);
 *
 * auto exec = std::make_shared<ShaderExecutionContext<>>(cfg, bindings);
 * auto op = std::make_shared<GpuTransformer<>>(exec);
 * @endcode
 */
[[nodiscard]] inline GpuComputeConfig config_from_spec(
    const Portal::Graphics::ShaderSpec& spec)
{
    return GpuComputeConfig {
        .workgroup_size = spec.workgroup_size,
        .push_constant_size = spec.push_constant_bytes,
        .shader_id = Portal::Graphics::get_shader_foundry().load_shader(spec),
    };
}

/**
 * @brief The push constant bytes of an addressed spec: its device addresses, then its uint32 fields.
 *
 * @param addresses One device address per binding of the spec, in declaration order.
 * @param fields The declared push constant fields, all uint32, in declaration order.
 */
[[nodiscard]] inline std::vector<uint8_t> addressed_push(
    std::span<const uint64_t> addresses, std::span<const uint32_t> fields)
{
    const size_t bytes = addresses.size_bytes() + fields.size_bytes();
    std::vector<uint8_t> push((bytes + 7U) / 8U * 8U, 0U);
    std::memcpy(push.data(), addresses.data(), addresses.size_bytes());
    std::memcpy(push.data() + addresses.size_bytes(), fields.data(), fields.size_bytes());
    return push;
}

} // namespace MayaFlux::Yantra
