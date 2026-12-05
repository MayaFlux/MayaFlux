#include "OperationRegistry.hpp"

#include "MayaFlux/Yantra/Analyzers/EnergyAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/GpuEnergyAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/PhonemeAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/PitchAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/SpectralAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/StatisticalAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/VadAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/VisionAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/WaveformAnalyzer.hpp"
#include "MayaFlux/Yantra/Extractors/FeatureExtractor.hpp"
#include "MayaFlux/Yantra/Extractors/GpuFeatureExtractor.hpp"
#include "MayaFlux/Yantra/Extractors/IntervalExtractor.hpp"
#include "MayaFlux/Yantra/Extractors/PhonemeExtractor.hpp"
#include "MayaFlux/Yantra/Extractors/SpeechSegmenter.hpp"
#include "MayaFlux/Yantra/Extractors/VisionExtractor.hpp"
#include "MayaFlux/Yantra/Sorters/BitonicSorter.hpp"
#include "MayaFlux/Yantra/Sorters/StandardSorter.hpp"
#include "MayaFlux/Yantra/Transformers/ConvolutionTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/GpuConvolutionTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/GpuSpectralTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/MathematicalTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/SpectralTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/TemporalTransformer.hpp"

namespace MayaFlux::Yantra {

OperationRegistry make_default_registry()
{
    OperationRegistry registry;

    registry.add<StandardStatisticalAnalyzer>()
        .add<ContainerStatisticalAnalyzer>()
        .add<StandardEnergyAnalyzer>()
        .add<ContainerEnergyAnalyzer>()
        .add<StandardGpuEnergyAnalyzer>()
        .add<ContainerGpuEnergyAnalyzer>()
        .add<StandardSpectralAnalyzer>()
        .add<ContainerSpectralAnalyzer>()
        .add<StandardWaveformAnalyzer>()
        .add<ContainerWaveformAnalyzer>()
        .add<StandardFeatureExtractor>()
        .add<ContainerFeatureExtractor>()
        .add<StandardGpuFeatureExtractor>()
        .add<ContainerGpuFeatureExtractor>()
        .add<MatrixIntervalExtractor>()
        .add<StandardIntervalExtractor>()
        .add<VisionAnalyzer>()
        .add<VisionExtractor>()
        .add<StandardDataSorter>()
        .add<BitonicSorter<>>()
        .add<StandardMatrixSorter>()
        .add<StandardVectorSorterEigen>()
        .add<MathematicalTransformer<>>()
        .add<TemporalTransformer<>>()
        .add<SpectralTransformer<>>()
        .add<GpuSpectralTransformer<>>()
        .add<ConvolutionTransformer<>>()
        .add<GpuConvolutionTransformer<>>();

    return registry;
}

void add_model_operations(OperationRegistry& registry)
{
    const std::string pitch = PitchAnalyzerConfig {}.weights_path;
    const std::string voice = VadAnalyzerConfig {}.weights_path;
    const std::string phoneme = PhonemeAnalyzerConfig {}.weights_path;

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
        .add<AudioSpeechSegmenter>(50, { voice });
}

}
