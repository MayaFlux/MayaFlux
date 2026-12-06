#pragma once

/**
 * @file Ground.hpp
 * @brief A canvas under everything on a surface, drawn by whatever fragment shader its kind names.
 *
 * A kind is any type that names its compiled shader and gives the constants that
 * shader reads. Paper is one; write others the same way.
 *
 * @code
 * struct Stripes {
 *     static constexpr const char* k_shader = "stripes.frag.spv";
 *     float spacing { 12.F };
 *     [[nodiscard]] float constants() const { return spacing; }
 * };
 * const auto id = Pastelle::ground(surface, Stripes {});
 * @endcode
 *
 * The shader declares its constants as a push_constant block and lays its
 * pattern out in gl_FragCoord, so nothing has to be done when the surface
 * changes size. Colours handed to it are its own business; the window encodes
 * what it writes, so it writes linear.
 */

namespace MayaFlux::Portal::Forma {
class Surface;
}

namespace MayaFlux::Portal::Forma::Pastelle {

/** @brief The most constants a ground may carry, which every Vulkan device takes. */
inline constexpr size_t k_ground_constants = 128;

/** @brief A type that names a compiled fragment shader and gives its push constants. */
template <typename K>
concept GroundKind = requires(const K& kind) {
    { K::k_shader } -> std::convertible_to<std::string_view>;
    { kind.constants() };
    requires std::is_trivially_copyable_v<decltype(kind.constants())>;
    requires sizeof(decltype(kind.constants())) <= k_ground_constants;
};

/**
 * @brief Cover a surface with a shader, drawn before everything placed on it.
 *
 * It has a buffer of its own and takes no input.
 *
 * @param shader    Compiled fragment shader, as a RenderConfig names one.
 * @param constants Its push constants, k_ground_constants bytes at most.
 * @return Its element on the surface's layer, which Surface::destroy takes away.
 * @throws std::invalid_argument When there is no shader or too many constants.
 */
[[nodiscard]] MAYAFLUX_API uint32_t ground(Surface& surface, std::string_view shader,
    std::span<const std::byte> constants);

/** @brief As above, for a kind. */
template <GroundKind K>
[[nodiscard]] uint32_t ground(Surface& surface, const K& kind)
{
    const auto constants = kind.constants();
    return ground(surface, K::k_shader, std::as_bytes(std::span(&constants, 1)));
}

} // namespace MayaFlux::Portal::Forma::Pastelle
