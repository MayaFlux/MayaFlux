#pragma once

#include <nlohmann/json.hpp>

namespace MayaFlux::IO::Detail {

/** @brief The bytes a base64 data URI holds, empty for any other URI. */
[[nodiscard]] std::vector<uint8_t> data_uri_bytes(std::string_view uri);

/** @brief A base64 data URI of a media type holding bytes. */
[[nodiscard]] std::string data_uri(std::string_view media_type, std::span<const uint8_t> bytes);

/** @brief The JSON of a glTF file and the binary chunk of a binary one. */
[[nodiscard]] std::pair<nlohmann::json, std::vector<uint8_t>> read_gltf_document(const std::string& file);

/** @brief Write a document over a glTF file, in the container the file already has. */
[[nodiscard]] bool write_gltf_document(const std::string& file, const nlohmann::json& document,
    std::vector<uint8_t> binary);

/** @brief Name extensions in a document's extensionsUsed. */
void use_gltf_extensions(nlohmann::json& document, const std::set<std::string>& names);

} // namespace MayaFlux::IO::Detail
