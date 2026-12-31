#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Kriya::PatternState> {
    static constexpr std::string_view name = "MayaFlux::Kriya::PatternState";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kriya::PatternState::step> { "step" },
            Member<&::MayaFlux::Kriya::PatternState::value> { "value" },
            Member<&::MayaFlux::Kriya::PatternState::wait> { "wait" },
            Member<&::MayaFlux::Kriya::PatternState::gaps> { "gaps" },
            Member<&::MayaFlux::Kriya::PatternState::gap> { "gap" },
            Member<&::MayaFlux::Kriya::PatternState::pass> { "pass" },
        };
    }
};

}

#endif
