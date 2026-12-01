#pragma once

namespace MayaFlux::Kakshya {
struct MeshAssemblyMaterial;
}

namespace MayaFlux::IO::Detail {

/**
 * @brief Add to a material what a glTF file states of KHR_materials_iridescence
 *        and KHR_materials_dispersion, which Assimp leaves out.
 *
 * Reads the factors, both iridescence maps with their sampling and UV transform,
 * and maps the file names, embeds in its binary chunk or holds as data URIs.
 *
 * @param file A .gltf or .glb file.
 * @param materials The assembly materials in the file's material order, null for
 *        those not wanted.
 */
MAYAFLUX_API void read_gltf_extensions(const std::string& file,
    const std::vector<Kakshya::MeshAssemblyMaterial*>& materials);

/**
 * @brief State in a written glTF file what Assimp's exporter leaves out or loses:
 *        iridescence, dispersion and the specular factor.
 *
 * Iridescence maps that carry pixels are held as PNG data URIs, others are named
 * by their path. A map whose UV transform shears is written without it.
 *
 * @param file A .gltf or .glb file, rewritten in place.
 * @param materials The materials in the file's material order.
 * @return false when the file cannot be read or written back. True also when
 *         nothing needed stating.
 */
MAYAFLUX_API bool write_gltf_extensions(const std::string& file,
    const std::vector<Kakshya::MeshAssemblyMaterial>& materials);

} // namespace MayaFlux::IO::Detail
