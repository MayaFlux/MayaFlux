#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file NetworkInspect.hpp
 * @brief A network as a tree, with what feeds it, how its elements are joined and what its operators do.
 */

namespace MayaFlux::Nodes::Network {
class NodeNetwork;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief What feeds a network and its operators, and the operators in the order they run, up to the network.
 *
 * A node that feeds something comes with all that modulates it. A wire says which control it drives, as the
 * description of the struct has it. The ends of a duct are joined to it each by itself.
 */
[[nodiscard]] MAYAFLUX_API Diagram network_diagram(const std::shared_ptr<Nodes::Network::NodeNetwork>& network);

/**
 * @brief Add a network to a diagram, with all that feeds it or one of its operators.
 *
 * It draws the last block it made when it makes audio. One that is there already is the same box.
 * @return The box of the network, which must not be null.
 */
MAYAFLUX_API size_t add_network(Diagram& diagram, const std::shared_ptr<Nodes::Network::NodeNetwork>& network);

/**
 * @brief The elements of a network that have to do with one another or with a node of their own.
 *
 * Joined as NodeNetwork::get_links() gives them: a mesh slot to its children, modes that are coupled,
 * slots by the operator between them, by its type, with the weight where it is not 1. The slots of a RelationNetwork
 * draw what their node puts out and go on to the outputs a CombineOperator makes of them.
 * The first 64 elements only.
 */
[[nodiscard]] MAYAFLUX_API Diagram element_diagram(const std::shared_ptr<Nodes::Network::NodeNetwork>& network);

/**
 * @brief A network as a tree.
 *
 * It has the last block the network made, its elements' outputs side by side, and both diagrams where
 * there is something to join. Below are its controls, its modes, resonators or slots, the nodes that feed
 * it, and its operators in their order. Controls and elements are the members of their described structs,
 * so they are here for any network or operator that declares its controls.
 *
 * Nothing here runs the network, which is held weakly. A control is shown and not set: its value, with
 * the type of what feeds it, or "not set" where there is none. The tree goes stale when an operator, a
 * feed or an element is added, replaced or removed.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree network_tree(const std::shared_ptr<Nodes::Network::NodeNetwork>& network);

} // namespace MayaFlux::Portal::Forma
