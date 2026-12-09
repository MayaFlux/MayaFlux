#include "GrainOperations.hpp"

#include "ContourTransformer.hpp"
#include "GrainSorter.hpp"
#include "ScatterTransformer.hpp"

namespace MayaFlux::Yantra::Granular {

void add_operations(OperationRegistry& registry)
{
    registry.add<ScatterTransformer>()
        .add<SegmentScatterTransformer>()
        .add<ContourTransformer>()
        .add<SegmentContourTransformer>()
        .add<GrainSorter>()
        .add<SegmentGrainSorter>();
}

}
