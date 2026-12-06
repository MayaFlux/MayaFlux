#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::Common::SoundRenderConfig> {
    static constexpr std::string_view name = "MayaFlux::Yantra::Common::SoundRenderConfig";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::path> { "path" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::codec_id> { "codec_id" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::bit_depth> { "bit_depth" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::bit_rate> { "bit_rate" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::tags> { "tags" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::separate> { "separate" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::overlap_add> { "overlap_add" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::crossfade> { "crossfade" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::loop_count> { "loop_count" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::fade_in> { "fade_in" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::fade_out> { "fade_out" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::tail> { "tail" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::normalize> { "normalize" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::peak_db> { "peak_db" },
            Member<&::MayaFlux::Yantra::Common::SoundRenderConfig::seconds> { "seconds" },
        };
    }
};

}

#endif
