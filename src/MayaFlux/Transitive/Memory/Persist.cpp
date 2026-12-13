#include "Persist.hpp"

#include "MayaFlux/Transitive/Memory/SweepList.hpp"

namespace MayaFlux::internal {

namespace {

    Memory::SweepList<std::shared_ptr<void>>& persistent_store()
    {
        static Memory::SweepList<std::shared_ptr<void>> s_store;
        return s_store;
    }

}

void retain_persistent(std::shared_ptr<void> obj)
{
    persistent_store().push(std::move(obj));
}

void cleanup_persistent_store()
{
    auto& held = persistent_store();
    while (!held.empty()) {
        held.drain([](std::shared_ptr<void>& object) { object.reset(); });
    }
}

} // namespace MayaFlux::internal
