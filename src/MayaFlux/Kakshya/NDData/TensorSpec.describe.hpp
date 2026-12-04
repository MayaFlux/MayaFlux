#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Kakshya::TensorQuantization> {
    static constexpr std::string_view name = "MayaFlux::Kakshya::TensorQuantization";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kakshya::TensorQuantization::scale> { "scale" },
            Member<&::MayaFlux::Kakshya::TensorQuantization::zero_point> { "zero_point" },
            Member<&::MayaFlux::Kakshya::TensorQuantization::axis> { "axis" },
        };
    }
};

}

#endif
