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

namespace {

    using Data = std::vector<Kakshya::DataVariant>;
    using Tensor = std::shared_ptr<Kakshya::TensorContainer>;
    using Records = std::shared_ptr<Kakshya::CompositeContainer>;
    using Assembly = std::shared_ptr<Kakshya::MeshAssemblyContainer>;

    template <template <ComputeData, ComputeData> class Op>
    void add_transformer(OperationRegistry& registry)
    {
        registry.add_forms<Op<Data, Data>, Op<Tensor, Tensor>, Op<Records, Records>, Op<Assembly, Assembly>>();
    }

    /** The signal container analyzer also reads the other containers, all answering a matrix. */
    template <template <ComputeData, ComputeData> class Op>
    void add_analyzer(OperationRegistry& registry)
    {
        registry.add_forms<Op<std::shared_ptr<Kakshya::SignalSourceContainer>, Eigen::MatrixXd>,
            Op<Tensor, Eigen::MatrixXd>, Op<Records, Eigen::MatrixXd>, Op<Assembly, Eigen::MatrixXd>>();
    }

}

OperationRegistry make_default_registry()
{
    OperationRegistry registry;

    registry.add<StandardStatisticalAnalyzer>();
    add_analyzer<StatisticalAnalyzer>(registry);
    registry.add<StandardEnergyAnalyzer>();
    add_analyzer<EnergyAnalyzer>(registry);

    registry.add<StandardGpuEnergyAnalyzer>()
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
        .add_forms<StandardDataSorter, StandardSorter<Tensor>>()
        .add<RegionSelector>()
        .add<SegmentSelector>()
        .add<BitonicSorter<>>()
        .add<StandardMatrixSorter>()
        .add<StandardVectorSorterEigen>();

    add_transformer<MathematicalTransformer>(registry);
    add_transformer<TemporalTransformer>(registry);
    add_transformer<SpectralTransformer>(registry);
    registry.add<GpuSpectralTransformer<>>();
    add_transformer<ConvolutionTransformer>(registry);
    registry.add<GpuConvolutionTransformer<>>();

    return registry;
}

}
