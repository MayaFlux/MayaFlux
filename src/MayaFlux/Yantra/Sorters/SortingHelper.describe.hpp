#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::SortKey> {
    static constexpr std::string_view name = "MayaFlux::Yantra::SortKey";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::SortKey::feature> { "feature" },
            Member<&::MayaFlux::Yantra::SortKey::direction> { "direction" },
            Member<&::MayaFlux::Yantra::SortKey::weight> { "weight" },
            Member<&::MayaFlux::Yantra::SortKey::normalize> { "normalize" },
        };
    }
};

}

#endif
