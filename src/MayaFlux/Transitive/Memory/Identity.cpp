#include "Identity.hpp"

#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"

namespace MayaFlux::internal {

namespace {

    struct Identity {
        const std::type_info* type;
        std::shared_ptr<const char> token;
    };

    using Identities = std::vector<Identity>;

    Memory::SnapshotCell<Identities>& identities()
    {
        static auto* held = new Memory::SnapshotCell<Identities>();
        return *held;
    }

    const void* find(const Identities& all, const std::type_info& type) noexcept
    {
        for (const auto& one : all) {
            if (*one.type == type) {
                return one.token.get();
            }
        }
        return nullptr;
    }

}

const void* canonical_identity(const std::type_info& type) noexcept
{
    if (const auto view = identities().read()) {
        if (const void* known = find(*view, type)) {
            return known;
        }
    }

    const void* made = nullptr;
    identities().update([&](Identities& all) {
        made = find(all, type);
        if (made) {
            return false;
        }
        auto token = std::make_shared<const char>('\0');
        made = token.get();
        all.push_back({ &type, std::move(token) });
        return true;
    });
    return made;
}

} // namespace MayaFlux::internal
