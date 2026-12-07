#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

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
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::quantity> { "quantity" },
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::channel> { "channel" },
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::pitch_weights> { "pitch_weights" },
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::confidence_threshold> { "confidence_threshold" },
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::window_size> { "window_size" },
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::hop_size> { "hop_size" },
            Member<&::MayaFlux::Yantra::Granular::ContourTransformerConfig::most_gain> { "most_gain" },
        };
    }
};

}

#endif
