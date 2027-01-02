#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::InferenceGraph::Stream> {
    static constexpr std::string_view name = "MayaFlux::Yantra::InferenceGraph::Stream";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::InferenceGraph::Stream::hop_size> { "hop_size" },
            Member<&::MayaFlux::Yantra::InferenceGraph::Stream::before> { "before" },
            Member<&::MayaFlux::Yantra::InferenceGraph::Stream::after> { "after" },
            Member<&::MayaFlux::Yantra::InferenceGraph::Stream::context> { "context" },
            Member<&::MayaFlux::Yantra::InferenceGraph::Stream::max_results> { "max_results" },
            Member<&::MayaFlux::Yantra::InferenceGraph::Stream::axis> { "axis" },
        };
    }
};

}

#endif
