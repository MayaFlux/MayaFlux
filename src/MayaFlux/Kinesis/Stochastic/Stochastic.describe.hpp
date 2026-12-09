#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Kinesis::Stochastic::StochasticSettings> {
    static constexpr std::string_view name = "MayaFlux::Kinesis::Stochastic::StochasticSettings";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::spread> { "spread" },
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::mean> { "mean" },
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::step> { "step" },
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::octaves> { "octaves" },
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::persistence> { "persistence" },
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::lacunarity> { "lacunarity" },
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::rate> { "rate" },
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::rows> { "rows" },
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::breakpoints> { "breakpoints" },
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::amplitude_step> { "amplitude_step" },
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::duration_step> { "duration_step" },
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::shortest> { "shortest" },
            Member<&::MayaFlux::Kinesis::Stochastic::StochasticSettings::longest> { "longest" },
        };
    }
};

}

#endif
