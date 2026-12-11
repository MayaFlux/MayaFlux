#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Kinesis::Vision::PoseMotion> {
    static constexpr std::string_view name = "MayaFlux::Kinesis::Vision::PoseMotion";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kinesis::Vision::PoseMotion::velocity> { "velocity" },
            Member<&::MayaFlux::Kinesis::Vision::PoseMotion::angle> { "angle" },
            Member<&::MayaFlux::Kinesis::Vision::PoseMotion::angle_rate> { "angle_rate" },
        };
    }
};

}

#endif
