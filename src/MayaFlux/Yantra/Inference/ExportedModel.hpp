#pragma once

#include "InferenceGraph.hpp"

/**
 * @file ExportedModel.hpp
 * @brief A model read from the file PyTorch exports, ready to run.
 */

namespace MayaFlux::IO {
struct ExportedProgram;
}

namespace MayaFlux::Yantra {

/**
 * @struct ExportedModel
 * @brief A model from a file: its graph, and the weights the graph names.
 *
 * Inputs and outputs have the shapes and the order they have in PyTorch.
 */
struct ExportedModel {
    InferenceGraph graph;
    Kakshya::TensorSet weights;
};

/** @brief Gives a tensor of a file by its name, or nothing when it cannot be read. */
using StoredTensor = std::function<std::optional<Kakshya::TensorData>(std::string_view)>;

/**
 * @brief Read a model from a .pt2 file.
 *
 * In PyTorch, once:
 * @code{.py}
 * program = torch.export.export(model, (example,), dynamic_shapes=({2: torch.export.Dim.AUTO},))
 * torch.export.save(program, "detector.pt2")
 * @endcode
 *
 * and in the program:
 * @code
 * const auto model = read_exported_model("detector.pt2");
 * InferenceExecutionContext detector(*model);
 * const auto scores = detector.run(samples);
 * @endcode
 *
 * A buffer the model writes to, such as the cache of transformers' static cache, goes on from run to run as it
 * does in PyTorch. InferenceExecutionContext::reset_state puts back what the file has.
 *
 * An extent marked with Dim.AUTO may differ from the example's where the file
 * allows it. The others are those of the example.
 *
 * @param path The file.
 * @param state What a run finds in the state of a recurrent layer. Fresh starts every run from zero, as calling the
 *        model in PyTorch does. Carried goes on from the run before, for a stream.
 * @return The model, or why it cannot run: each operator that is not supported, with the line of Python it came from.
 */
[[nodiscard]] MAYAFLUX_API std::expected<ExportedModel, std::string> read_exported_model(
    const std::string& path, InferenceGraph::StateUse state = InferenceGraph::StateUse::Fresh);

/** @brief As above, from a graph already read, with the tensors it names. */
[[nodiscard]] MAYAFLUX_API std::expected<ExportedModel, std::string> translate_exported(
    const IO::ExportedProgram& program, const StoredTensor& stored,
    InferenceGraph::StateUse state = InferenceGraph::StateUse::Fresh);

} // namespace MayaFlux::Yantra
