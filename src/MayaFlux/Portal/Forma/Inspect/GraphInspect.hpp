#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file GraphInspect.hpp
 * @brief All that a NodeGraphManager runs, as a tree and as one diagram.
 */

namespace MayaFlux::Nodes {
class NodeGraphManager;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief Every registered node and network with what modulates or feeds it, up to the channels they are on.
 *
 * What is shared is one box. The ends are the audio channels and, for the other tokens, the token. What
 * runs there and is left out of the output is joined by a wire that says "not sent". The first 64 nodes
 * and networks only.
 */
[[nodiscard]] MAYAFLUX_API Diagram graph_diagram(const std::shared_ptr<Nodes::NodeGraphManager>& graph);

/**
 * @brief A NodeGraphManager as a tree: the diagram, and for each token its networks and nodes.
 *
 * Each says which channels it is on, with its weight on each while it is routed, and has the action
 * "open", which inspects it in a window of its own. The manager and what it runs are held weakly. The tree goes stale
 * when a node or a network is registered or unregistered.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree graph_tree(const std::shared_ptr<Nodes::NodeGraphManager>& graph);

} // namespace MayaFlux::Portal::Forma
