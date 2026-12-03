#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::PitchAnalysis> {
    static constexpr std::string_view name = "MayaFlux::Yantra::PitchAnalysis";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::PitchAnalysis::config> { "config" },
            Member<&::MayaFlux::Yantra::PitchAnalysis::frequencies> { "frequencies" },
            Member<&::MayaFlux::Yantra::PitchAnalysis::network_frequencies> { "network_frequencies" },
            Member<&::MayaFlux::Yantra::PitchAnalysis::confidence> { "confidence" },
            Member<&::MayaFlux::Yantra::PitchAnalysis::positions> { "positions" },
        };
    }
};

template <>
struct Description<::MayaFlux::Yantra::PitchAnalyzerConfig> {
    static constexpr std::string_view name = "MayaFlux::Yantra::PitchAnalyzerConfig";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::PitchAnalyzerConfig::window_size> { "window_size" },
            Member<&::MayaFlux::Yantra::PitchAnalyzerConfig::hop_size> { "hop_size" },
            Member<&::MayaFlux::Yantra::PitchAnalyzerConfig::granularity> { "granularity" },
            Member<&::MayaFlux::Yantra::PitchAnalyzerConfig::classification_enabled> { "classification_enabled" },
            Member<&::MayaFlux::Yantra::PitchAnalyzerConfig::flush_tail> { "flush_tail" },
            Member<&::MayaFlux::Yantra::PitchAnalyzerConfig::sample_rate> { "sample_rate" },
            Member<&::MayaFlux::Yantra::PitchAnalyzerConfig::min_frequency> { "min_frequency" },
            Member<&::MayaFlux::Yantra::PitchAnalyzerConfig::max_frequency> { "max_frequency" },
            Member<&::MayaFlux::Yantra::PitchAnalyzerConfig::refine> { "refine" },
            Member<&::MayaFlux::Yantra::PitchAnalyzerConfig::refine_periods> { "refine_periods" },
        };
    }
};

}

#endif
