#pragma once

#include "MayaFlux/Kakshya/NDData/MeshAssemblyData.hpp"

namespace MayaFlux::IO::Detail {

/** @brief One map of a material as the layer table and the Alembic archives place it. */
struct MaterialMap {
    std::optional<Kakshya::MeshAssemblyTexture> Kakshya::MeshAssemblyMaps::*member;
    const char* name;
    bool colour; ///< Holds colour, encoded as sRGB in 8 and 16 bit images.
};

/** @brief The maps a layer table holds, in the order of its positions. */
inline constexpr std::array<MaterialMap, 19> k_table_maps { {
    { &Kakshya::MeshAssemblyMaps::base_color, "baseColor", true },
    { &Kakshya::MeshAssemblyMaps::normal, "normal", false },
    { &Kakshya::MeshAssemblyMaps::metalness, "metalness", false },
    { &Kakshya::MeshAssemblyMaps::roughness, "roughness", false },
    { &Kakshya::MeshAssemblyMaps::emissive, "emissive", true },
    { &Kakshya::MeshAssemblyMaps::occlusion, "occlusion", false },
    { &Kakshya::MeshAssemblyMaps::transmission, "transmission", false },
    { &Kakshya::MeshAssemblyMaps::thickness, "thickness", false },
    { &Kakshya::MeshAssemblyMaps::specular, "specular", false },
    { &Kakshya::MeshAssemblyMaps::specular_color, "specularColor", true },
    { &Kakshya::MeshAssemblyMaps::clearcoat, "clearcoat", false },
    { &Kakshya::MeshAssemblyMaps::clearcoat_roughness, "clearcoatRoughness", false },
    { &Kakshya::MeshAssemblyMaps::clearcoat_normal, "clearcoatNormal", false },
    { &Kakshya::MeshAssemblyMaps::sheen_color, "sheenColor", true },
    { &Kakshya::MeshAssemblyMaps::sheen_roughness, "sheenRoughness", false },
    { &Kakshya::MeshAssemblyMaps::anisotropy, "anisotropy", false },
    { &Kakshya::MeshAssemblyMaps::iridescence, "iridescence", false },
    { &Kakshya::MeshAssemblyMaps::iridescence_thickness, "iridescenceThickness", false },
    { &Kakshya::MeshAssemblyMaps::lightmap, "lightmap", true },
} };

}
