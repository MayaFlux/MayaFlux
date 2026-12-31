#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file ChimeraInspect.hpp
 * @brief What feeds the layers of a Chimera, and the moment each shows.
 */

namespace MayaFlux::Kriya {
struct ChimeraState;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief From the rings, collections and images of a Chimera through its layers to its buffer.
 *
 * What feeds several layers is one box. A layer is marked while it is fed: its delay is over, it has a source, and the moment it
 * is at is there.
 */
[[nodiscard]] MAYAFLUX_API Diagram chimera_diagram(const Kriya::ChimeraState& state);

/**
 * @brief A Chimera as a tree: chimera_diagram(), each layer with its source, level and position, its buffer, and its pipeline.
 *
 * The buffer can be opened. A level is the one the Chimera was given, which a program may have changed on the buffer since.
 * @param read Chimera::state(), or nothing once it is gone. It must not keep the Chimera alive.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree chimera_tree(std::function<std::optional<Kriya::ChimeraState>()> read);

} // namespace MayaFlux::Portal::Forma
