#include "OperationRegistry.hpp"

#include "MayaFlux/Yantra/Analyzers/EnergyAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/GpuEnergyAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/PoseMotionAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/SpectralAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/StatisticalAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/VisionAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/WaveformAnalyzer.hpp"
#include "MayaFlux/Yantra/Extractors/FeatureExtractor.hpp"
#include "MayaFlux/Yantra/Extractors/GpuFeatureExtractor.hpp"
#include "MayaFlux/Yantra/Extractors/IntervalExtractor.hpp"
#include "MayaFlux/Yantra/Extractors/VisionExtractor.hpp"
#include "MayaFlux/Yantra/Sorters/BitonicSorter.hpp"
#include "MayaFlux/Yantra/Sorters/RegionSelector.hpp"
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
        .add<GroupFeatureExtractor>()
        .add<ContainerGroupFeatureExtractor>()
        .add<GroupGpuFeatureExtractor>()
        .add<ContainerGroupGpuFeatureExtractor>()
        .add<ContainerSegmentFeatureExtractor>()
        .add<ContainerSegmentGpuFeatureExtractor>()
        .add<MatrixIntervalExtractor>()
        .add<StandardIntervalExtractor>()
        .add<VisionAnalyzer>()
        .add<PoseMotionAnalyzer>()
        .add<VisionExtractor>()
        .add<StandardDataSorter>()
        .add<RegionSelector>()
        .add<SegmentSelector>()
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

}
