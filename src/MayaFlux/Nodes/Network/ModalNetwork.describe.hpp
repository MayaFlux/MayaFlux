#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Nodes::Network::ModalControls> {
    static constexpr std::string_view name = "MayaFlux::Nodes::Network::ModalControls";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Nodes::Network::ModalControls::scale> { "scale" },
            Member<&::MayaFlux::Nodes::Network::ModalControls::frequency> { "frequency" },
            Member<&::MayaFlux::Nodes::Network::ModalControls::decay> { "decay" },
            Member<&::MayaFlux::Nodes::Network::ModalControls::amplitude> { "amplitude" },
            Member<&::MayaFlux::Nodes::Network::ModalControls::detune> { "detune" },
            Member<&::MayaFlux::Nodes::Network::ModalControls::coupling_enabled> { "coupling_enabled" },
            Member<&::MayaFlux::Nodes::Network::ModalControls::exciter_duration> { "exciter_duration" },
        };
    }
};

template <>
struct Description<::MayaFlux::Nodes::Network::ModalNetwork::ModalNode> {
    static constexpr std::string_view name = "MayaFlux::Nodes::Network::ModalNetwork::ModalNode";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Nodes::Network::ModalNetwork::ModalNode::oscillator> { "oscillator" },
            Member<&::MayaFlux::Nodes::Network::ModalNetwork::ModalNode::base_frequency> { "base_frequency" },
            Member<&::MayaFlux::Nodes::Network::ModalNetwork::ModalNode::current_frequency> { "current_frequency" },
            Member<&::MayaFlux::Nodes::Network::ModalNetwork::ModalNode::frequency_ratio> { "frequency_ratio" },
            Member<&::MayaFlux::Nodes::Network::ModalNetwork::ModalNode::decay_time> { "decay_time" },
            Member<&::MayaFlux::Nodes::Network::ModalNetwork::ModalNode::amplitude> { "amplitude" },
            Member<&::MayaFlux::Nodes::Network::ModalNetwork::ModalNode::initial_amplitude> { "initial_amplitude" },
            Member<&::MayaFlux::Nodes::Network::ModalNetwork::ModalNode::decay_coefficient> { "decay_coefficient" },
            Member<&::MayaFlux::Nodes::Network::ModalNetwork::ModalNode::phase> { "phase" },
            Member<&::MayaFlux::Nodes::Network::ModalNetwork::ModalNode::index> { "index" },
        };
    }
};

}

#endif
