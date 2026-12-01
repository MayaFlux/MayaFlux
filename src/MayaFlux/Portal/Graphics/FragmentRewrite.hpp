#pragma once

namespace MayaFlux::Portal::Graphics {

/**
 * @brief What a rewritten fragment shader does beyond the shader it came from.
 *
 * The first three split a draw by the alpha its shader writes to location 0,
 * against an opaque cutoff. The others split a draw by its depth against the
 * nearest surface of another draw, read from a depth image.
 */
enum class FragmentPass : uint8_t {
    Solid, ///< Keeps fragments at or above the cutoff and writes them opaque.
    Accumulate, ///< Keeps the rest; location 0 takes depth weighted premultiplied colour, location 1 the alpha.
    NearestDepth, ///< Keeps what Accumulate keeps, writing nothing of its own.
    Behind, ///< Keeps fragments farther than the nearest transparent surface.
    Front, ///< Keeps the others.
    Beyond ///< Keeps what Behind keeps, and every fragment where no nearest surface was drawn.
};

/** @brief The alpha at or above which a fragment of a transparent draw counts as opaque. */
inline constexpr float k_opaque_alpha = 0.99F;

/**
 * @brief Derive a fragment shader that runs another one and then applies a pass.
 *
 * The entry point is replaced by one that calls it, so its inputs, resources and
 * discards stay as they were. Splitting by alpha needs a float vec4 output at
 * location 0, and Accumulate also a free location 1. Splitting by depth needs the
 * given descriptor slot to be free.
 *
 * @param code          SPIR-V of a module with a fragment entry point.
 * @param entry_point   Name of that entry point.
 * @param pass          What to add.
 * @param depth_binding Binding in set 0 of the combined image sampler holding the
 *                      nearest depth, cleared to one, read by Behind, Front and Beyond.
 * @return The new module, or nothing when the shader cannot take the pass.
 */
[[nodiscard]] MAYAFLUX_API std::optional<std::vector<uint32_t>> rewrite_fragment(
    std::span<const uint32_t> code,
    std::string_view entry_point,
    FragmentPass pass,
    uint32_t depth_binding);

} // namespace MayaFlux::Portal::Graphics
