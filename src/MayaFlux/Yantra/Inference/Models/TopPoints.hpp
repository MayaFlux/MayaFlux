#pragma once

#include "MayaFlux/Yantra/Inference/InferenceGraph.hpp"

/**
 * @file TopPoints.hpp
 * @brief Where the largest cells of a map lie, as steps of a graph.
 */

namespace MayaFlux::Yantra {

/**
 * @brief The centres of the largest cells of each map, x then y, normalised to the map, largest first.
 * @param graph Graph to add to.
 * @param maps A value whose last extent, or last extents together, are height * width cells.
 * @param keep Cells of each map, at most TensorKernels::largest_most.
 * @return A value of [maps * keep, 2].
 */
[[nodiscard]] inline InferenceGraph::Value add_top_points(
    InferenceGraph& graph, InferenceGraph::Value maps, uint32_t height, uint32_t width, uint32_t keep)
{
    using namespace TensorKernels;
    using Value = InferenceGraph::Value;
    const auto columns = graph.weight(*Kakshya::TensorData::from_values<float>(std::vector { static_cast<float>(width) }, { 1, 1 }));
    const Value across = graph.add(Constant {}, {}, { columns });
    const Value rows = graph.add(Reshape { { 0, static_cast<uint64_t>(height) * width } }, { maps });
    const Value cells = graph.add(Reshape { { 0, 1 } }, { graph.add(Largest { .keep = keep, .places = true }, { rows }) });
    const auto centre = [&](Arithmetic which, uint32_t extent) {
        const float cell = 1.0F / static_cast<float>(extent);
        return graph.add(Map { .scale = cell, .shift = 0.5F * cell }, { graph.add(Combine { .op = which }, { cells, across }) });
    };
    const Value x = centre(Arithmetic::Remainder, width);
    const Value y = centre(Arithmetic::FloorDivide, height);
    return graph.add(Concat { .axis = 1 }, { x, y });
}

} // namespace MayaFlux::Yantra
