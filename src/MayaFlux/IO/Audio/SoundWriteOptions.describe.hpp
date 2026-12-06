#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::IO::SoundWriteOptions> {
    static constexpr std::string_view name = "MayaFlux::IO::SoundWriteOptions";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::IO::SoundWriteOptions::codec_id> { "codec_id" },
            Member<&::MayaFlux::IO::SoundWriteOptions::bit_depth> { "bit_depth" },
            Member<&::MayaFlux::IO::SoundWriteOptions::bit_rate> { "bit_rate" },
            Member<&::MayaFlux::IO::SoundWriteOptions::tags> { "tags" },
        };
    }
};

}

#endif
