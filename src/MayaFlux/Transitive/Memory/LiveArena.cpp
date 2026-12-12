#include "LiveArena.hpp"

#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"

namespace MayaFlux {

namespace internal {

    std::atomic<bool> g_live_exposure_enabled { false };

    void enable_live_exposure() noexcept
    {
        g_live_exposure_enabled.store(true, std::memory_order_relaxed);
    }

    bool live_exposure_enabled() noexcept
    {
        return g_live_exposure_enabled.load(std::memory_order_relaxed);
    }

    alignas(std::max_align_t) unsigned char g_live_arena_storage[LIVE_ARENA_CAPACITY] {};
    uint32_t g_live_arena_bump {};
    std::shared_ptr<void> g_live_arena_shared_ptrs[LIVE_ARENA_MAX_ENTRIES] {};

    namespace {

        struct Observer {
            uint64_t id;
            LiveArenaCallback call;
            void* user;
        };

        Memory::SnapshotCell<std::vector<Observer>>& observers()
        {
            static Memory::SnapshotCell<std::vector<Observer>> s_observers;
            return s_observers;
        }

        std::atomic<uint64_t> g_next_observer { 1 };

        LiveArenaView view_of(const LiveArenaEntry& entry) noexcept
        {
            return {
                .key = std::string_view(entry.key),
                .type = entry.type,
                .kind = entry.kind,
                .size = entry.kind == LiveArenaKind::Arena ? entry.size : 0U,
            };
        }

        void* object_of(const LiveArenaEntry& entry) noexcept
        {
            if (entry.offset == UINT32_MAX) {
                return g_live_arena_shared_ptrs[&entry - live_arena_header()->entries].get();
            }
            return live_arena_object_region() + entry.offset;
        }

    } // namespace

    void live_arena_published(const LiveArenaEntry& entry) noexcept
    {
        const auto held = observers().read();
        if (!held) {
            return;
        }

        const LiveArenaView view = view_of(entry);
        for (const Observer& observer : *held) {
            try {
                observer.call(observer.user, view);
            } catch (...) {
            }
        }
    }

} // namespace internal

MAYAFLUX_ARENA_API void* live_cast_impl(const char* key) noexcept
{
    const auto* entry = internal::live_arena_find(key);
    return entry ? internal::object_of(*entry) : nullptr;
}

MAYAFLUX_ARENA_API void* live_cast_impl(const char* key, const std::type_info& type) noexcept
{
    const auto* entry = internal::live_arena_find(key);
    if (!entry || !entry->type || *entry->type != type) {
        return nullptr;
    }
    return internal::object_of(*entry);
}

MAYAFLUX_ARENA_API void live_arena_for_each(LiveArenaCallback visit, void* user)
{
    if (!visit) {
        return;
    }

    auto* hdr = internal::live_arena_header();
    const uint32_t count = internal::live_arena_count();
    for (uint32_t i = 0; i < count; ++i) {
        auto& entry = hdr->entries[i];
        if (std::atomic_ref(entry.state).load(std::memory_order_acquire) == internal::LiveArenaState::Live) {
            visit(user, internal::view_of(entry));
        }
    }
}

MAYAFLUX_ARENA_API uint64_t live_arena_observe(LiveArenaCallback observer, void* user)
{
    if (!observer) {
        return 0;
    }

    const uint64_t id = internal::g_next_observer.fetch_add(1, std::memory_order_relaxed);
    internal::observers().update([&](std::vector<internal::Observer>& list) {
        list.push_back({ .id = id, .call = observer, .user = user });
    });
    return id;
}

MAYAFLUX_ARENA_API void live_arena_unobserve(uint64_t id) noexcept
{
    internal::observers().update([id](std::vector<internal::Observer>& list) {
        std::erase_if(list, [id](const internal::Observer& observer) { return observer.id == id; });
    });
}

MAYAFLUX_ARENA_API void live_arena_dump() noexcept
{
    auto* hdr = internal::live_arena_header();
    const uint32_t count = internal::live_arena_count();
    for (uint32_t i = 0; i < count; ++i) {
        auto& entry = hdr->entries[i];
        if (std::atomic_ref(entry.state).load(std::memory_order_acquire) != internal::LiveArenaState::Live) {
            continue;
        }
        fprintf(stderr, "[LiveArena] %u: key=\"%s\" offset=%u\n", i, entry.key, entry.offset);
    }
    fprintf(stderr, "[LiveArena] entry_count=%u bump=%u\n",
        count, std::atomic_ref(internal::g_live_arena_bump).load(std::memory_order_relaxed));
}

} // namespace MayaFlux
