#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Kriya::LineState> {
    static constexpr std::string_view name = "MayaFlux::Kriya::LineState";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kriya::LineState::value> { "value" },
            Member<&::MayaFlux::Kriya::LineState::end> { "end" },
            Member<&::MayaFlux::Kriya::LineState::step> { "step" },
        };
    }
};

}

#endif
