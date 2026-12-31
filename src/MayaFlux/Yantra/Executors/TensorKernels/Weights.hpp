#pragma once

#include "MayaFlux/Yantra/Executors/GpuDispatchCore.hpp"
#include "MayaFlux/Yantra/Inference/WeightPacking.hpp"

/**
 * @file Weights.hpp
 * @brief Putting packed weights on a context, where PackedWeights::address gives each tensor's device address for a stage.
 */

namespace MayaFlux::Yantra::TensorKernels {

/**
 * @brief Allocate a shared buffer on a context and fill it with packed weights.
 * @param context The context whose shared buffer holds the weights.
 * @param set Descriptor set of the buffer.
 * @param binding Binding of the buffer.
 * @param packed The weights. The buffer is device local, so it is read by the kernels and not from the host.
 */
inline void upload_packed_weights(GpuDispatchCore& context, uint32_t set, size_t binding, const PackedWeights& packed)
{
    if (packed.values.empty()) {
        return;
    }
    context.ensure_shared_buffer(set, binding, packed.values.size(), GpuBufferBinding::ElementType::FLOAT32,
        Portal::Graphics::BufferUsageHint::COMPUTE);
    context.upload_shared_raw(set, binding, reinterpret_cast<const uint8_t*>(packed.values.data()),
        packed.values.size() * sizeof(float));
}

} // namespace MayaFlux::Yantra::TensorKernels
