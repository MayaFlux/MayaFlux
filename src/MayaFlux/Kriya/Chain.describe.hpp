#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Kriya::ChainState> {
    static constexpr std::string_view name = "MayaFlux::Kriya::ChainState";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kriya::ChainState::steps> { "steps" },
            Member<&::MayaFlux::Kriya::ChainState::step> { "step" },
            Member<&::MayaFlux::Kriya::ChainState::pass> { "pass" },
            Member<&::MayaFlux::Kriya::ChainState::passes> { "passes" },
            Member<&::MayaFlux::Kriya::ChainState::endless> { "endless" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kriya::ChainStep> {
    static constexpr std::string_view name = "MayaFlux::Kriya::ChainStep";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kriya::ChainStep::delay_seconds> { "delay_seconds" },
            Member<&::MayaFlux::Kriya::ChainStep::waits> { "waits" },
        };
    }
};

}

#endif
