#pragma once

#include "MayaFlux/IO/Tensor/SafetensorsFormat.hpp"
#include "MayaFlux/IO/Tensor/TensorFormat.hpp"
#include "MayaFlux/IO/Tensor/TorchFormat.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/NDData/Tensor.hpp"

/**
 * @file WeightFile.hpp
 * @brief Reading the weights of a native model from the file a config names.
 */

namespace MayaFlux::Yantra {

/**
 * @brief Read every tensor of a safetensors file or a PyTorch checkpoint, chosen by its extension or content.
 *
 * Registers the two readers when the tensor format registry does not know them yet.
 *
 * @param path File to read. A relative one is looked for from the working directory and then from the project root.
 * @param owner Name of the analyzer asking, used in the errors.
 * @return The tensors with their metadata.
 * @throws std::runtime_error When there is no file there or it cannot be read.
 */
[[nodiscard]] inline Kakshya::TensorSet read_weight_file(const std::string& path, std::string_view owner)
{
    if (!std::filesystem::exists(IO::FileReader::resolve_path(path))) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::FileIO,
            std::source_location::current(),
            "{}: no weights at '{}'. Fetch them in Weave, or set the weights path in the config", owner, path);
    }
    auto& formats = IO::TensorFormatRegistry::instance();
    if (!formats.find("safetensors")) {
        IO::SafetensorsReader::register_with_registry();
    }
    if (!formats.find("torch")) {
        IO::TorchCheckpointReader::register_with_registry();
    }
    const auto reader = formats.create_reader(path);
    std::optional<Kakshya::TensorSet> tensors;
    if (reader && reader->open(path)) {
        tensors = reader->read_tensors();
    }
    if (!tensors) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::FileIO,
            std::source_location::current(), "{}: the weights at '{}' cannot be read", owner, path);
    }
    return std::move(*tensors);
}

} // namespace MayaFlux::Yantra
