#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::Granular::GrainSequence> {
    static constexpr std::string_view name = "MayaFlux::Yantra::Granular::GrainSequence";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::Granular::GrainSequence::config> { "config" },
            Member<&::MayaFlux::Yantra::Granular::GrainSequence::taken> { "taken" },
        };
    }
};

template <>
struct Description<::MayaFlux::Yantra::Granular::GrainSorterConfig> {
    static constexpr std::string_view name = "MayaFlux::Yantra::Granular::GrainSorterConfig";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::Granular::GrainSorterConfig::method> { "method" },
            Member<&::MayaFlux::Yantra::Granular::GrainSorterConfig::measures> { "measures" },
            Member<&::MayaFlux::Yantra::Granular::GrainSorterConfig::pattern> { "pattern" },
            Member<&::MayaFlux::Yantra::Granular::GrainSorterConfig::count> { "count" },
            Member<&::MayaFlux::Yantra::Granular::GrainSorterConfig::repeats> { "repeats" },
            Member<&::MayaFlux::Yantra::Granular::GrainSorterConfig::stride> { "stride" },
            Member<&::MayaFlux::Yantra::Granular::GrainSorterConfig::keep> { "keep" },
            Member<&::MayaFlux::Yantra::Granular::GrainSorterConfig::revisit> { "revisit" },
            Member<&::MayaFlux::Yantra::Granular::GrainSorterConfig::seed> { "seed" },
            Member<&::MayaFlux::Yantra::Granular::GrainSorterConfig::window_size> { "window_size" },
            Member<&::MayaFlux::Yantra::Granular::GrainSorterConfig::hop_size> { "hop_size" },
            Member<&::MayaFlux::Yantra::Granular::GrainSorterConfig::channel> { "channel" },
        };
    }
};

}

#endif
