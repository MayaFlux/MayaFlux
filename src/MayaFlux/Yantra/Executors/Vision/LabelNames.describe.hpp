#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::LabelNamesFile> {
    static constexpr std::string_view name = "MayaFlux::Yantra::LabelNamesFile";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::LabelNamesFile::id2label> { "id2label" },
        };
    }
};

}

#endif
