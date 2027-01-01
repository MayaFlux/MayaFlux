#pragma once

#include "MayaFlux/Yantra/Executors/ShaderSpecBinding.hpp"
#include "MayaFlux/Yantra/Inference/Layers.hpp"

/**
 * @file Specs.hpp
 * @brief The tensor kernels that are made from a ShaderSpec, one for each operation.
 *
 * map_stage, combine_stage and add_stage use them. The configs are for a stage of a program's own.
 */

namespace MayaFlux::Yantra::TensorKernels {

/** @brief The StridedMap kernel of a function. */
[[nodiscard]] MAYAFLUX_API Portal::Graphics::ShaderSpec map_spec(Activation function);

/** @brief The StridedPair kernel of an operation. */
[[nodiscard]] MAYAFLUX_API Portal::Graphics::ShaderSpec combine_spec(Arithmetic op);

/**
 * @brief The addressed Elementwise kernel of an operation over two sequences of one length.
 * @param op Any but Fill, which reads a number.
 */
[[nodiscard]] MAYAFLUX_API Portal::Graphics::ShaderSpec elements_spec(Arithmetic op);

/**
 * @brief The config of map_spec, its shader loaded once for the whole program.
 *
 * Needs a device. The shader id is INVALID_SHADER when it could not be loaded.
 */
[[nodiscard]] MAYAFLUX_API GpuComputeConfig map_config(Activation function);

/** @brief The config of combine_spec. See map_config. */
[[nodiscard]] MAYAFLUX_API GpuComputeConfig combine_config(Arithmetic op);

/** @brief The config of elements_spec. See map_config. */
[[nodiscard]] MAYAFLUX_API GpuComputeConfig elements_config(Arithmetic op);

} // namespace MayaFlux::Yantra::TensorKernels
