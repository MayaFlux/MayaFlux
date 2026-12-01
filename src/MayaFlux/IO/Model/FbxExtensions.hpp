#pragma once

namespace MayaFlux::IO::Detail {

/**
 * @brief What an FBX file states that Assimp leaves out of the textures of its
 *        materials: for a material's name and a texture's file name in lower
 *        case, the rotation pivot, the scaling pivot and whether u and v are
 *        exchanged.
 */
using FbxTexturePlacements = std::map<std::pair<std::string, std::string>, std::tuple<glm::vec2, glm::vec2, bool>>;

/**
 * @brief The control points of a mesh whose skin mixes linear and dual
 *        quaternion blending, and the share of the latter at each.
 */
using FbxBlendShares = std::vector<std::pair<std::vector<glm::vec3>, std::vector<float>>>;

/**
 * @brief Whether an FBX file states dual quaternion blending for its skins.
 *
 * Reads the skinning type of every skin deformer, binary or text, which Assimp
 * leaves out.
 *
 * @return True only when the file has a skin and every one of them states dual
 *         quaternion blending.
 */
[[nodiscard]] MAYAFLUX_API bool fbx_skins_are_dual_quaternion(const std::string& path);

/**
 * @brief The blend weights of every skin an FBX file states the type Blend for,
 *        one entry per mesh geometry it deforms.
 * @return Empty for a file without such a skin or one that cannot be read.
 */
[[nodiscard]] MAYAFLUX_API FbxBlendShares fbx_blend_shares(const std::string& path);

/**
 * @brief The pivots and exchanged axes of the textures an FBX file connects to its
 *        materials, listing those that state either.
 */
[[nodiscard]] MAYAFLUX_API FbxTexturePlacements fbx_texture_placements(const std::string& path);

} // namespace MayaFlux::IO::Detail
