#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::RegionMeasure> {
    static constexpr std::string_view name = "MayaFlux::Yantra::RegionMeasure";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::RegionMeasure::by> { "by" },
            Member<&::MayaFlux::Yantra::RegionMeasure::energy> { "energy" },
            Member<&::MayaFlux::Yantra::RegionMeasure::statistics> { "statistics" },
            Member<&::MayaFlux::Yantra::RegionMeasure::spectral> { "spectral" },
            Member<&::MayaFlux::Yantra::RegionMeasure::waveform> { "waveform" },
            Member<&::MayaFlux::Yantra::RegionMeasure::weight> { "weight" },
            Member<&::MayaFlux::Yantra::RegionMeasure::direction> { "direction" },
            Member<&::MayaFlux::Yantra::RegionMeasure::low> { "low" },
            Member<&::MayaFlux::Yantra::RegionMeasure::high> { "high" },
            Member<&::MayaFlux::Yantra::RegionMeasure::target> { "target" },
        };
    }
};

template <>
struct Description<::MayaFlux::Yantra::RegionSelection> {
    static constexpr std::string_view name = "MayaFlux::Yantra::RegionSelection";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::RegionSelection::config> { "config" },
            Member<&::MayaFlux::Yantra::RegionSelection::score> { "score" },
            Member<&::MayaFlux::Yantra::RegionSelection::cluster> { "cluster" },
        };
    }
};

template <>
struct Description<::MayaFlux::Yantra::RegionSelectorConfig> {
    static constexpr std::string_view name = "MayaFlux::Yantra::RegionSelectorConfig";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::RegionSelectorConfig::method> { "method" },
            Member<&::MayaFlux::Yantra::RegionSelectorConfig::measures> { "measures" },
            Member<&::MayaFlux::Yantra::RegionSelectorConfig::window_size> { "window_size" },
            Member<&::MayaFlux::Yantra::RegionSelectorConfig::hop_size> { "hop_size" },
            Member<&::MayaFlux::Yantra::RegionSelectorConfig::channel> { "channel" },
            Member<&::MayaFlux::Yantra::RegionSelectorConfig::clusters> { "clusters" },
        };
    }
};

}

#endif
