#include "OperationRegistry.hpp"

#include "MayaFlux/Yantra/Analyzers/PhonemeAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/PitchAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/PoseAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/VadAnalyzer.hpp"
#include "MayaFlux/Yantra/Extractors/PhonemeExtractor.hpp"
#include "MayaFlux/Yantra/Extractors/SpeechSegmenter.hpp"
#include "MayaFlux/Yantra/Inference/InferenceOperation.hpp"

namespace MayaFlux::Yantra {

void add_model_operations(OperationRegistry& registry)
{
    const std::string pitch = PitchAnalyzerConfig {}.weights_path;
    const std::string voice = VadAnalyzerConfig {}.weights_path;
    const std::string phoneme = PhonemeAnalyzerConfig {}.weights_path;
    const std::string pose = PoseAnalyzerConfig {}.weights_path;

    registry.add<StandardPitchAnalyzer>(50, { pitch })
        .add<ContainerPitchAnalyzer>(50, { pitch })
        .add<StandardVadAnalyzer>(50, { voice })
        .add<ContainerVadAnalyzer>(50, { voice })
        .add<StandardPhonemeAnalyzer>(50, { phoneme })
        .add<CompositePhonemeAnalyzer>(50, { phoneme })
        .add<ContainerPhonemeAnalyzer>(50, { phoneme })
        .add<StandardPhonemeExtractor>(50, { voice, phoneme })
        .add<RegionPhonemeExtractor>(50, { voice, phoneme })
        .add<AudioPhonemeExtractor>(50, { voice, phoneme })
        .add<RegionSpeechSegmenter>(50, { voice })
        .add<AudioSpeechSegmenter>(50, { voice })
        .add<PoseAnalyzer>(50, { pose })
        .add_forms<TensorInferenceOperation, DataInferenceOperation, ContainerInferenceOperation>()
        .add<PictureInferenceOperation>();
}

}
