#include "DataIO.hpp"

namespace MayaFlux::Yantra {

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
