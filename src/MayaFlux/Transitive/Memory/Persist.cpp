#include "Persist.hpp"

#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"

namespace MayaFlux::internal {

namespace {

    struct Stored {
        uint64_t order {};
        std::shared_ptr<void> object;
    };

    Memory::SweepList<Stored>& persistent_store()
    {
        static Memory::SweepList<Stored> s_store;
        return s_store;
    }

    uint64_t next_order()
    {
        static std::atomic<uint64_t> s_order { 0 };
        return s_order.fetch_add(1);
    }

    /** Lets go of each in turn, newest first. */
    void release(std::vector<Stored> stored)
    {
        std::ranges::sort(stored, {}, &Stored::order);
        while (!stored.empty()) {
            stored.pop_back();
        }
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
    persistent_store().push({ .order = next_order(), .object = std::move(obj) });
}

std::vector<std::shared_ptr<void>> held_objects()
{
    std::vector<Stored> stored;
    persistent_store().sweep(
        [&stored](Stored& entry) { stored.push_back(entry); return false; }, [](Stored&) { });
    std::ranges::sort(stored, {}, &Stored::order);

    std::vector<std::shared_ptr<void>> objects;
    objects.reserve(stored.size());
    for (auto& entry : stored) {
        objects.push_back(std::move(entry.object));
    }
    return objects;
}

void release_held(std::span<const std::shared_ptr<void>> objects)
{
    std::unordered_map<const void*, size_t> wanted;
    for (const auto& object : objects) {
        ++wanted[object.get()];
    }

    std::vector<Stored> stored;
    persistent_store().sweep(
        [&wanted](Stored& entry) { return wanted.contains(entry.object.get()); },
        [&stored](Stored& entry) { stored.push_back(std::move(entry)); });

    std::ranges::sort(stored, std::ranges::greater {}, &Stored::order);
    std::vector<Stored> going;
    for (auto& entry : stored) {
        auto& left = wanted[entry.object.get()];
        if (left != 0) {
            --left;
            going.push_back(std::move(entry));
        } else {
            persistent_store().push(std::move(entry));
        }
    }
    release(std::move(going));

    std::vector<HeldState> leaving;
    states().update([&](std::vector<HeldState>& held) {
        leaving.clear();
        std::erase_if(held, [&](const HeldState& state) {
            const bool goes = std::ranges::contains(objects, state.object);
            if (goes) {
                leaving.push_back(state);
            }
            return goes;
        });
        return !leaving.empty();
    });
    while (!leaving.empty()) {
        leaving.pop_back();
    }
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
        std::vector<Stored> stored;
        held.drain([&stored](Stored& entry) { stored.push_back(std::move(entry)); });
        release(std::move(stored));
    }

    for (auto last = held_states(); !last.empty(); last = held_states()) {
        states().reset();
        while (!last.empty()) {
            last.pop_back();
        }
    }
}

} // namespace MayaFlux::internal
