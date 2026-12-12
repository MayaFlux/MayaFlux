#include "DataIO.hpp"

namespace MayaFlux::Yantra {

namespace detail {

    template <typename F>
    const Facet<std::shared_ptr<F>>& container_key_storage()
    {
        static const Facet<std::shared_ptr<F>> key;
        return key;
    }

    template MAYAFLUX_API const Facet<std::shared_ptr<Kakshya::SignalSourceContainer>>& container_key_storage<Kakshya::SignalSourceContainer>();
    template MAYAFLUX_API const Facet<std::shared_ptr<Kakshya::CompositeContainer>>& container_key_storage<Kakshya::CompositeContainer>();
    template MAYAFLUX_API const Facet<std::shared_ptr<Kakshya::TensorContainer>>& container_key_storage<Kakshya::TensorContainer>();
    template MAYAFLUX_API const Facet<std::shared_ptr<Kakshya::MeshAssemblyContainer>>& container_key_storage<Kakshya::MeshAssemblyContainer>();
}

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
