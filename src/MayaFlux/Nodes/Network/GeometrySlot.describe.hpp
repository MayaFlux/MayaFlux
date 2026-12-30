#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Nodes::Network::GeometrySlot> {
    static constexpr std::string_view name = "MayaFlux::Nodes::Network::GeometrySlot";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::index> { "index" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::name> { "name" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::node> { "node" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::transform> { "transform" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::tint> { "tint" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::scalar> { "scalar" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::texture> { "texture" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::skin> { "skin" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::morphs> { "morphs" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::palette> { "palette" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::morph_weights> { "morph_weights" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::vertex_sets> { "vertex_sets" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::conform> { "conform" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::refinement> { "refinement" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::visible> { "visible" },
            Member<&::MayaFlux::Nodes::Network::GeometrySlot::dirty> { "dirty" },
        };
    }
};

}

#endif
