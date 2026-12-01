#pragma once

#include "MayaFlux/Kakshya/NDData/MeshAssemblyData.hpp"

namespace MayaFlux::Kakshya {
class MeshAssemblyContainer;
}

namespace MayaFlux::IO::Detail {

/**
 * @brief Add what a glTF file animates through KHR_animation_pointer, and its node visibility.
 * @param file The glTF or binary glTF file the assembly was read from.
 * @param assembly The assembly, whose sources name the cameras and lights.
 * @param materials The assembly material of each material of the file, empty where none was made.
 * @param rows The rows each node name placed.
 * @param motions The motions read so far, matched to the file's animations by name. Tracks and
 *        channels are added to them, and an animation with no motion yet gets one.
 * @return The rows the file hides at rest.
 */
MAYAFLUX_API Kakshya::MeshAssemblyVisibility read_gltf_motions(const std::string& file,
    const Kakshya::MeshAssemblyContainer& assembly,
    std::span<const std::optional<uint64_t>> materials,
    const std::unordered_map<std::string, std::vector<uint64_t>>& rows,
    std::vector<Kakshya::MeshAssemblyMotion>& motions);

/**
 * @brief Add to a written glTF file the cameras, lights, hidden rows and motion tracks of an
 *        assembly that the exporter leaves out.
 * @param file The file, whose materials are in the assembly's order.
 * @param assembly The assembly the file was written from.
 * @param names The node name written for each row.
 * @return false when the file could not be read or written.
 *
 * A track whose target the file does not hold, such as a map that was not written, is left out
 * with a warning, as is a light of a kind glTF has none for.
 */
MAYAFLUX_API bool write_gltf_motions(const std::string& file,
    const Kakshya::MeshAssemblyContainer& assembly, std::span<const std::string> names);

} // namespace MayaFlux::IO::Detail
