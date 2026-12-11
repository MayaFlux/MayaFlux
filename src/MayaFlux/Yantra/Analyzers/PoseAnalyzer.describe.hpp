#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::PoseAnalyzerConfig> {
    static constexpr std::string_view name = "MayaFlux::Yantra::PoseAnalyzerConfig";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::window_size> { "window_size" },
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::hop_size> { "hop_size" },
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::granularity> { "granularity" },
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::classification_enabled> { "classification_enabled" },
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::weights_path> { "weights_path" },
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::wholebody_head_path> { "wholebody_head_path" },
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::boxes> { "boxes" },
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::from_analysis> { "from_analysis" },
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::max_people> { "max_people" },
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::min_confidence> { "min_confidence" },
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::min_joints> { "min_joints" },
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::follow_margin> { "follow_margin" },
            Member<&::MayaFlux::Yantra::PoseAnalyzerConfig::frame_index> { "frame_index" },
        };
    }
};

}

#endif
