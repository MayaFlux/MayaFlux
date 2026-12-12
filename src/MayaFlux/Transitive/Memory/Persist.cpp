#include "Persist.hpp"

namespace MayaFlux::internal {

namespace {

    std::vector<std::shared_ptr<void>>& persistent_store()
    {
        static std::vector<std::shared_ptr<void>> s_store;
        return s_store;
    }

}

void retain_persistent(std::shared_ptr<void> obj)
{
    persistent_store().push_back(std::move(obj));
}

void cleanup_persistent_store()
{
    auto& held = persistent_store();
    while (!held.empty()) {
        const auto releasing = std::exchange(held, {});
    }
}

} // namespace MayaFlux::internal
