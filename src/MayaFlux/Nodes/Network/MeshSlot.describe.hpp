#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Nodes::Network::MeshSlot> {
    static constexpr std::string_view name = "MayaFlux::Nodes::Network::MeshSlot";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Nodes::Network::MeshSlot::index> { "index" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::name> { "name" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::node> { "node" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::local_transform> { "local_transform" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::world_transform> { "world_transform" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::parent_index> { "parent_index" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::child_indices> { "child_indices" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::skin> { "skin" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::joints> { "joints" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::palette> { "palette" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::morphs> { "morphs" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::morph_weights> { "morph_weights" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::dirty> { "dirty" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::diffuse_texture> { "diffuse_texture" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::entry> { "entry" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::visible> { "visible" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::vertex_sets> { "vertex_sets" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::refinement> { "refinement" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::coarse_rest> { "coarse_rest" },
            Member<&::MayaFlux::Nodes::Network::MeshSlot::conform> { "conform" },
        };
    }
};

}

#endif
