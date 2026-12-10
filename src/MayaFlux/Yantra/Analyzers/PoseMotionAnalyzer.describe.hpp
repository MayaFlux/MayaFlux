#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::PoseMotionAnalyzerConfig> {
    static constexpr std::string_view name = "MayaFlux::Yantra::PoseMotionAnalyzerConfig";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::PoseMotionAnalyzerConfig::window_size> { "window_size" },
            Member<&::MayaFlux::Yantra::PoseMotionAnalyzerConfig::hop_size> { "hop_size" },
            Member<&::MayaFlux::Yantra::PoseMotionAnalyzerConfig::granularity> { "granularity" },
            Member<&::MayaFlux::Yantra::PoseMotionAnalyzerConfig::classification_enabled> { "classification_enabled" },
            Member<&::MayaFlux::Yantra::PoseMotionAnalyzerConfig::model> { "model" },
            Member<&::MayaFlux::Yantra::PoseMotionAnalyzerConfig::window> { "window" },
            Member<&::MayaFlux::Yantra::PoseMotionAnalyzerConfig::frame_interval> { "frame_interval" },
        };
    }
};

}

#endif
