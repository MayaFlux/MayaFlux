#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Reflect::CallRecord> {
    static constexpr std::string_view name = "MayaFlux::Reflect::CallRecord";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Reflect::CallRecord::name> { "name" },
            Member<&::MayaFlux::Reflect::CallRecord::arguments> { "arguments" },
        };
    }
};

}

#endif
