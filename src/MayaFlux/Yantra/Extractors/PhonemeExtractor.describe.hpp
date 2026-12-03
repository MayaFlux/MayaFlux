#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Yantra::PhonemeExtraction> {
    static constexpr std::string_view name = "MayaFlux::Yantra::PhonemeExtraction";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::PhonemeExtraction::config> { "config" },
            Member<&::MayaFlux::Yantra::PhonemeExtraction::speech> { "speech" },
            Member<&::MayaFlux::Yantra::PhonemeExtraction::events> { "events" },
            Member<&::MayaFlux::Yantra::PhonemeExtraction::segments> { "segments" },
            Member<&::MayaFlux::Yantra::PhonemeExtraction::voiced> { "voiced" },
            Member<&::MayaFlux::Yantra::PhonemeExtraction::probabilities> { "probabilities" },
            Member<&::MayaFlux::Yantra::PhonemeExtraction::confidence> { "confidence" },
            Member<&::MayaFlux::Yantra::PhonemeExtraction::event_confidence> { "event_confidence" },
            Member<&::MayaFlux::Yantra::PhonemeExtraction::speech_embeddings> { "speech_embeddings" },
            Member<&::MayaFlux::Yantra::PhonemeExtraction::posteriors> { "posteriors" },
            Member<&::MayaFlux::Yantra::PhonemeExtraction::embeddings> { "embeddings" },
        };
    }
};

template <>
struct Description<::MayaFlux::Yantra::PhonemeExtractorConfig> {
    static constexpr std::string_view name = "MayaFlux::Yantra::PhonemeExtractorConfig";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::PhonemeExtractorConfig::scope> { "scope" },
            Member<&::MayaFlux::Yantra::PhonemeExtractorConfig::method> { "method" },
            Member<&::MayaFlux::Yantra::PhonemeExtractorConfig::vad_weights_path> { "vad_weights_path" },
            Member<&::MayaFlux::Yantra::PhonemeExtractorConfig::weights_path> { "weights_path" },
            Member<&::MayaFlux::Yantra::PhonemeExtractorConfig::sample_rate> { "sample_rate" },
            Member<&::MayaFlux::Yantra::PhonemeExtractorConfig::merge_adjacent> { "merge_adjacent" },
            Member<&::MayaFlux::Yantra::PhonemeExtractorConfig::speech> { "speech" },
            Member<&::MayaFlux::Yantra::PhonemeExtractorConfig::gate> { "gate" },
            Member<&::MayaFlux::Yantra::PhonemeExtractorConfig::phonemes> { "phonemes" },
            Member<&::MayaFlux::Yantra::PhonemeExtractorConfig::families> { "families" },
            Member<&::MayaFlux::Yantra::PhonemeExtractorConfig::keep_embeddings> { "keep_embeddings" },
        };
    }
};

template <>
struct Description<::MayaFlux::Yantra::VoicingGate> {
    static constexpr std::string_view name = "MayaFlux::Yantra::VoicingGate";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Yantra::VoicingGate::enabled> { "enabled" },
            Member<&::MayaFlux::Yantra::VoicingGate::threshold> { "threshold" },
            Member<&::MayaFlux::Yantra::VoicingGate::hop> { "hop" },
        };
    }
};

}

#endif
