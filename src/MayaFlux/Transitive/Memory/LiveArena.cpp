#include "LiveArena.hpp"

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

} // namespace internal

MAYAFLUX_ARENA_API void* live_cast_impl(const char* key) noexcept
{
    auto* entry = internal::live_arena_find(key);
    if (!entry) {
        return nullptr;
    }
    if (entry->offset == UINT32_MAX) {
        return internal::g_live_arena_shared_ptrs[entry - internal::live_arena_header()->entries].get();
    }
    return internal::live_arena_object_region() + entry->offset;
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
