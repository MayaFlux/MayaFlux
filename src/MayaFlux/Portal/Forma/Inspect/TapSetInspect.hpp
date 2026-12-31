#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file TapSetInspect.hpp
 * @brief The taps of a TapSet, from their stream to the channels they sound on.
 */

namespace MayaFlux::Kriya {
struct TapState;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief From the stream through each tap to the buffer of every channel it sounds on, which draws its block.
 *
 * Taps on one channel meet at its buffer. A tap is marked while it sounds.
 */
[[nodiscard]] MAYAFLUX_API Diagram taps_diagram(const std::vector<Kriya::TapState>& taps);

/**
 * @brief A TapSet as a tree: taps_diagram(), and each tap with whether it has entered, its speed, its level and where it reads.
 *
 * The buffer of each channel can be opened, and has every voice on it.
 * @param read TapSet::watch().
 */
[[nodiscard]] MAYAFLUX_API AccessorTree taps_tree(std::function<std::optional<std::vector<Kriya::TapState>>()> read);

} // namespace MayaFlux::Portal::Forma
