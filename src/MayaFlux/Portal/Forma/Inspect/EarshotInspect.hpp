#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file EarshotInspect.hpp
 * @brief What an Earshot hears, what it hands that to, and who is still busy with it.
 */

namespace MayaFlux::Kriya {
struct EarshotState;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief From the buffers of an Earshot through each cut to its record and to all that is given what it hears.
 *
 * A consumer is a box by its type, marked while it runs. A function of on_heard() or on_span() is a box called "function". A wire says "spans"
 * where whole spans are given and not deliveries.
 */
[[nodiscard]] MAYAFLUX_API Diagram earshot_diagram(const Kriya::EarshotState& state);

/**
 * @brief An Earshot as a tree: earshot_diagram(), the span that is open, what was dropped, its consumers, and its buffers and pipeline.
 *
 * Each consumer has the cut it is given, whether it runs and how many deliveries wait for it. The buffers and the pipeline can be opened.
 * @param read Earshot::state(), or nothing once it is gone. It must not keep the Earshot alive.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree earshot_tree(std::function<std::optional<Kriya::EarshotState>()> read);

} // namespace MayaFlux::Portal::Forma
