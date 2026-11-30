#pragma once

namespace MayaFlux::IO::Detail {

/**
 * @brief Whether an FBX file states dual quaternion blending for its skins.
 *
 * Reads the skinning type of every skin deformer, binary or text, which Assimp
 * leaves out. Per vertex blend weights are not read.
 *
 * @return True only when the file has a skin and every one of them states dual
 *         quaternion blending.
 */
[[nodiscard]] MAYAFLUX_API bool fbx_skins_are_dual_quaternion(const std::string& path);

} // namespace MayaFlux::IO::Detail
