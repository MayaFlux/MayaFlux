#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Nodes::Network::RelationSlot> {
    static constexpr std::string_view name = "MayaFlux::Nodes::Network::RelationSlot";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Nodes::Network::RelationSlot::index> { "index" },
            Member<&::MayaFlux::Nodes::Network::RelationSlot::name> { "name" },
            Member<&::MayaFlux::Nodes::Network::RelationSlot::node> { "node" },
            Member<&::MayaFlux::Nodes::Network::RelationSlot::level> { "level" },
            Member<&::MayaFlux::Nodes::Network::RelationSlot::active> { "active" },
            Member<&::MayaFlux::Nodes::Network::RelationSlot::block> { "block" },
            Member<&::MayaFlux::Nodes::Network::RelationSlot::on_enter> { "on_enter" },
            Member<&::MayaFlux::Nodes::Network::RelationSlot::on_leave> { "on_leave" },
        };
    }
};

}

#endif
