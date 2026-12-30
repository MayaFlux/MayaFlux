#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Nodes::Network::ResonatorControls> {
    static constexpr std::string_view name = "MayaFlux::Nodes::Network::ResonatorControls";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Nodes::Network::ResonatorControls::scale> { "scale" },
            Member<&::MayaFlux::Nodes::Network::ResonatorControls::frequency> { "frequency" },
            Member<&::MayaFlux::Nodes::Network::ResonatorControls::q> { "q" },
            Member<&::MayaFlux::Nodes::Network::ResonatorControls::gain> { "gain" },
            Member<&::MayaFlux::Nodes::Network::ResonatorControls::retune> { "retune" },
            Member<&::MayaFlux::Nodes::Network::ResonatorControls::decay> { "decay" },
        };
    }
};

template <>
struct Description<::MayaFlux::Nodes::Network::ResonatorNetwork::ResonatorNode> {
    static constexpr std::string_view name = "MayaFlux::Nodes::Network::ResonatorNetwork::ResonatorNode";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Nodes::Network::ResonatorNetwork::ResonatorNode::filter> { "filter" },
            Member<&::MayaFlux::Nodes::Network::ResonatorNetwork::ResonatorNode::frequency> { "frequency" },
            Member<&::MayaFlux::Nodes::Network::ResonatorNetwork::ResonatorNode::q> { "q" },
            Member<&::MayaFlux::Nodes::Network::ResonatorNetwork::ResonatorNode::gain> { "gain" },
            Member<&::MayaFlux::Nodes::Network::ResonatorNetwork::ResonatorNode::last_output> { "last_output" },
            Member<&::MayaFlux::Nodes::Network::ResonatorNetwork::ResonatorNode::index> { "index" },
            Member<&::MayaFlux::Nodes::Network::ResonatorNetwork::ResonatorNode::exciter> { "exciter" },
        };
    }
};

}

#endif
