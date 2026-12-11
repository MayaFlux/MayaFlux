#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Kinesis::AABB2D> {
    static constexpr std::string_view name = "MayaFlux::Kinesis::AABB2D";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kinesis::AABB2D::min> { "min" },
            Member<&::MayaFlux::Kinesis::AABB2D::max> { "max" },
        };
    }
};

}

#endif
