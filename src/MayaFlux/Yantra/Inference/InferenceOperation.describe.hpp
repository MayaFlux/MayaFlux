#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::InferenceConfig> {
    static constexpr std::string_view name = "MayaFlux::Yantra::InferenceConfig";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::InferenceConfig::model_path> { "model_path" },
            Member<&::MayaFlux::Yantra::InferenceConfig::half_weights> { "half_weights" },
            Member<&::MayaFlux::Yantra::InferenceConfig::pixels> { "pixels" },
            Member<&::MayaFlux::Yantra::InferenceConfig::keeps_state> { "keeps_state" },
        };
    }
};

}

#endif
