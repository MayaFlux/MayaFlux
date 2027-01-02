#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::PixelLayout> {
    static constexpr std::string_view name = "MayaFlux::Yantra::PixelLayout";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::PixelLayout::width> { "width" },
            Member<&::MayaFlux::Yantra::PixelLayout::height> { "height" },
            Member<&::MayaFlux::Yantra::PixelLayout::multiple> { "multiple" },
            Member<&::MayaFlux::Yantra::PixelLayout::fit> { "fit" },
            Member<&::MayaFlux::Yantra::PixelLayout::cubic> { "cubic" },
            Member<&::MayaFlux::Yantra::PixelLayout::mean> { "mean" },
            Member<&::MayaFlux::Yantra::PixelLayout::deviation> { "deviation" },
        };
    }
};

}

#endif
