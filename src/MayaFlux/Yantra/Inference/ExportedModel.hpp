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
 * @param inside Layers whose results are kept as well, by their name in PyTorch such as "encoder.layers.3". The graph
 *        has them by that name: see InferenceGraph::named and read_exported_layers. A layer is otherwise joined with those
 *        beside it where that is faster, so what it gives exists only when it is asked for here.
 * @return The model, or why it cannot run: each operator that is not supported, with the line of Python it came from, or
 *         a layer it does not have.
 */
[[nodiscard]] MAYAFLUX_API std::expected<ExportedModel, std::string> read_exported_model(
    const std::string& path, InferenceGraph::StateUse state = InferenceGraph::StateUse::Fresh, const std::vector<std::string>& inside = {});

/**
 * @struct ModelLayer
 * @brief A layer of an exported model: a module of it in PyTorch.
 */
struct ModelLayer {
    /** Its name in PyTorch: where it is in the model, as named_modules() gives it. */
    std::string name;
    /** Its class, such as Linear or LlamaDecoderLayer. */
    std::string kind;
    /** How many layers it is inside of. */
    size_t depth {};
    /** How often the model runs it. */
    size_t calls {};
    /** The shape of each tensor it gives to what is outside of it, call after call. 0 is a length that varies. */
    std::vector<std::vector<uint64_t>> shapes;
};

/**
 * @brief The layers of a .pt2 file in the order they run, each ahead of those inside it. Reads no weights.
 * @code
 * const auto layers = *read_exported_layers("vit.pt2");
 * const auto blocks = layers | std::views::filter([](const ModelLayer& layer) { return layer.kind == "ViTLayer"; });
 * const auto model = read_exported_model("vit.pt2", InferenceGraph::StateUse::Fresh, { (*std::next(blocks.begin(), 3)).name });
 * @endcode
 * @return The layers, none for a file that does not say, or why the file cannot be read.
 */
[[nodiscard]] MAYAFLUX_API std::expected<std::vector<ModelLayer>, std::string> read_exported_layers(const std::string& path);

/** @brief As above, from a graph already read, with the tensors it names. */
[[nodiscard]] MAYAFLUX_API std::expected<ExportedModel, std::string> translate_exported(
    const IO::ExportedProgram& program, const StoredTensor& stored,
    InferenceGraph::StateUse state = InferenceGraph::StateUse::Fresh, const std::vector<std::string>& inside = {});

} // namespace MayaFlux::Yantra
