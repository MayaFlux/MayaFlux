#include "RoutineStates.hpp"

#include "MayaFlux/Transitive/Facet/Accessor.hpp"

namespace MayaFlux::Vruta {

std::vector<AccessorTree> RoutineStates::described() const
{
    std::vector<AccessorTree> trees;
    for (const auto& held : m_held) {
        if (held.describe) {
            held.describe(held.object, &trees.emplace_back());
        }
    }
    return trees;
}

} // namespace MayaFlux::Vruta
