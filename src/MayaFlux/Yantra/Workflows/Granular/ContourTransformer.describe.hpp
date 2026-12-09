#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::Granular::ContourStep> {
    static constexpr std::string_view name = "MayaFlux::Yantra::Granular::ContourStep";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::Granular::ContourStep::quantity> { "quantity" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::measures> { "measures" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::amount> { "amount" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::window_size> { "window_size" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::hop_size> { "hop_size" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::candidates> { "candidates" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::pitched_move> { "pitched_move" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::most_octaves> { "most_octaves" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::most_share> { "most_share" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::pitch_weights> { "pitch_weights" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::low_frequency> { "low_frequency" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::high_frequency> { "high_frequency" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::confidence_threshold> { "confidence_threshold" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::most_factor> { "most_factor" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::most_curve> { "most_curve" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::rows> { "rows" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::band_edges> { "band_edges" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::as_ratios> { "as_ratios" },
            Member<&::MayaFlux::Yantra::Granular::ContourStep::most_tilt> { "most_tilt" },
        };
    }
};

template <>
struct Description<::MayaFlux::Yantra::Granular::ContourTransformerConfig> {
    static constexpr std::string_view name = "MayaFlux::Yantra::Granular::ContourTransformerConfig";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::strategy> { "strategy" },
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::quality> { "quality" },
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::scope> { "scope" },
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::intensity> { "intensity" },
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::operation> { "operation" },
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::steps> { "steps" },
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::channel> { "channel" },
        };
    }
};

}

#endif
