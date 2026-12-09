#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::Granular::GrainScatter> {
    static constexpr std::string_view name = "MayaFlux::Yantra::Granular::GrainScatter";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::Granular::GrainScatter::config> { "config" },
            Member<&::MayaFlux::Yantra::Granular::GrainScatter::grain> { "grain" },
            Member<&::MayaFlux::Yantra::Granular::GrainScatter::start> { "start" },
            Member<&::MayaFlux::Yantra::Granular::GrainScatter::weight> { "weight" },
            Member<&::MayaFlux::Yantra::Granular::GrainScatter::levels> { "levels" },
            Member<&::MayaFlux::Yantra::Granular::GrainScatter::shape> { "shape" },
        };
    }
};

template <>
struct Description<::MayaFlux::Yantra::Granular::ScatterStep> {
    static constexpr std::string_view name = "MayaFlux::Yantra::Granular::ScatterStep";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::Granular::ScatterStep::quantity> { "quantity" },
            Member<&::MayaFlux::Yantra::Granular::ScatterStep::field> { "field" },
            Member<&::MayaFlux::Yantra::Granular::ScatterStep::map> { "map" },
            Member<&::MayaFlux::Yantra::Granular::ScatterStep::values> { "values" },
            Member<&::MayaFlux::Yantra::Granular::ScatterStep::low> { "low" },
            Member<&::MayaFlux::Yantra::Granular::ScatterStep::high> { "high" },
            Member<&::MayaFlux::Yantra::Granular::ScatterStep::measures> { "measures" },
            Member<&::MayaFlux::Yantra::Granular::ScatterStep::draw> { "draw" },
            Member<&::MayaFlux::Yantra::Granular::ScatterStep::seed> { "seed" },
            Member<&::MayaFlux::Yantra::Granular::ScatterStep::echoes> { "echoes" },
            Member<&::MayaFlux::Yantra::Granular::ScatterStep::decay> { "decay" },
        };
    }
};

template <>
struct Description<::MayaFlux::Yantra::Granular::ScatterTransformerConfig> {
    static constexpr std::string_view name = "MayaFlux::Yantra::Granular::ScatterTransformerConfig";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::Granular::ScatterTransformerConfig::strategy> { "strategy" },
            Member<&::MayaFlux::Yantra::Granular::ScatterTransformerConfig::quality> { "quality" },
            Member<&::MayaFlux::Yantra::Granular::ScatterTransformerConfig::scope> { "scope" },
            Member<&::MayaFlux::Yantra::Granular::ScatterTransformerConfig::intensity> { "intensity" },
            Member<&::MayaFlux::Yantra::Granular::ScatterTransformerConfig::operation> { "operation" },
            Member<&::MayaFlux::Yantra::Granular::ScatterTransformerConfig::steps> { "steps" },
            Member<&::MayaFlux::Yantra::Granular::ScatterTransformerConfig::outputs> { "outputs" },
            Member<&::MayaFlux::Yantra::Granular::ScatterTransformerConfig::shape> { "shape" },
            Member<&::MayaFlux::Yantra::Granular::ScatterTransformerConfig::window_size> { "window_size" },
            Member<&::MayaFlux::Yantra::Granular::ScatterTransformerConfig::hop_size> { "hop_size" },
            Member<&::MayaFlux::Yantra::Granular::ScatterTransformerConfig::channel> { "channel" },
            Member<&::MayaFlux::Yantra::Granular::ScatterTransformerConfig::frame_size> { "frame_size" },
        };
    }
};

}

#endif
