#include "DataIO.hpp"

namespace MayaFlux::Yantra {

template <SourceContainer F>
    requires std::same_as<F, container_family_t<F>>
const Facet<std::shared_ptr<F>>& container_key()
{
    static const Facet<std::shared_ptr<F>> key;
    return key;
}

template MAYAFLUX_API const Facet<std::shared_ptr<Kakshya::SignalSourceContainer>>& container_key<Kakshya::SignalSourceContainer>();
template MAYAFLUX_API const Facet<std::shared_ptr<Kakshya::CompositeContainer>>& container_key<Kakshya::CompositeContainer>();
template MAYAFLUX_API const Facet<std::shared_ptr<Kakshya::TensorContainer>>& container_key<Kakshya::TensorContainer>();
template MAYAFLUX_API const Facet<std::shared_ptr<Kakshya::MeshAssemblyContainer>>& container_key<Kakshya::MeshAssemblyContainer>();

const Facet<std::vector<std::pair<std::pair<size_t, size_t>, std::pair<size_t, size_t>>>>& laid_from()
{
    static const Facet<std::vector<std::pair<std::pair<size_t, size_t>, std::pair<size_t, size_t>>>> key;
    return key;
}

const Facet<std::vector<std::pair<uint64_t, uint64_t>>>& connected_to()
{
    static const Facet<std::vector<std::pair<uint64_t, uint64_t>>> key;
    return key;
}

} // namespace MayaFlux::Yantra
