#pragma once

namespace MayaFlux::Kakshya {
struct MeshAssemblyMaterial;
}

namespace MayaFlux::IO::Detail {

/**
 * @brief Add to a material what a glTF file states of KHR_materials_iridescence,
 *        which Assimp leaves out.
 *
 * Reads the factors, both maps with their sampling and UV transform, and maps the
 * file embeds in its binary chunk. Maps held as data URIs are not read.
 *
 * @param file A .gltf or .glb file.
 * @param materials The assembly materials in the file's material order, null for
 *        those not wanted.
 */
MAYAFLUX_API void read_gltf_iridescence(const std::string& file,
    const std::vector<Kakshya::MeshAssemblyMaterial*>& materials);

} // namespace MayaFlux::IO::Detail
