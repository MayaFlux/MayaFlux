#include "Persist.hpp"

#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"

namespace MayaFlux::internal {

namespace {

    Memory::SweepList<std::shared_ptr<void>>& persistent_store()
    {
        static Memory::SweepList<std::shared_ptr<void>> s_store;
        return s_store;
    }

    Memory::SnapshotCell<std::vector<HeldState>>& states()
    {
        static Memory::SnapshotCell<std::vector<HeldState>> s_states;
        return s_states;
    }

    std::shared_ptr<void> object_of(const std::vector<HeldState>& held, const void* type)
    {
        const auto it = std::ranges::find(held, type, &HeldState::type);
        return it == held.end() ? nullptr : it->object;
    }

}

void retain_persistent(std::shared_ptr<void> obj)
{
    persistent_store().push(std::move(obj));
}

std::shared_ptr<void> find_state(const void* type) noexcept
{
    const auto held = states().read();
    return held ? object_of(*held, type) : nullptr;
}

std::shared_ptr<void> hold_state(HeldState made)
{
    std::shared_ptr<void> kept;
    states().update([&](std::vector<HeldState>& held) {
        kept = object_of(held, made.type);
        if (kept) {
            return false;
        }
        held.push_back(made);
        kept = made.object;
        return true;
    });
    return kept;
}

std::vector<HeldState> held_states()
{
    const auto held = states().read();
    return held ? *held : std::vector<HeldState> {};
}

void cleanup_persistent_store()
{
    auto& held = persistent_store();
    while (!held.empty()) {
        held.drain([](std::shared_ptr<void>& object) { object.reset(); });
    }

    for (auto last = held_states(); !last.empty(); last = held_states()) {
        states().reset();
        while (!last.empty()) {
            last.pop_back();
        }
    }
}

} // namespace MayaFlux::internal
