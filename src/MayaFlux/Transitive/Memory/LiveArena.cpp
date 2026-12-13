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

    uint64_t live_arena_loaded_layout() noexcept
    {
        return live_arena_layout();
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

        struct Mark {
            uint32_t generation;
            uint32_t first_slot;
            uint32_t bump;
        };

        std::array<Mark, LIVE_ARENA_MAX_GENERATIONS> g_marks {};
        size_t g_open {};
        uint32_t g_next_generation { 1 };

        /**
         * Takes the directory for a begin or a retire, or says another has it. No claim can
         * succeed while it is held, so nothing is added and the count stands still.
         */
        bool close_directory() noexcept
        {
            return (std::atomic_ref(live_arena_header()->entry_count).fetch_or(LIVE_ARENA_CLOSED, std::memory_order_acq_rel) & LIVE_ARENA_CLOSED) == 0;
        }

        void open_directory() noexcept
        {
            std::atomic_ref(live_arena_header()->entry_count).fetch_and(~LIVE_ARENA_CLOSED, std::memory_order_acq_rel);
        }

        /**
         * Waits for the claims that began before the directory was closed to be made or given up.
         */
        void settle() noexcept
        {
            auto* header = live_arena_header();
            const uint32_t count = live_arena_count();
            for (uint32_t i = 0; i < count; ++i) {
                std::atomic_ref state(header->entries[i].state);
                LiveArenaState now = state.load(std::memory_order_acquire);
                while (now == LiveArenaState::Empty || now == LiveArenaState::Claimed) {
                    MF_PAUSE_INSTRUCTION();
                    now = state.load(std::memory_order_acquire);
                }
            }
        }

        void* object_of(const LiveArenaEntry& entry) noexcept
        {
            if (entry.offset == UINT32_MAX) {
                return g_live_arena_shared_ptrs[&entry - live_arena_header()->entries].get();
            }
            return live_arena_object_region() + entry.offset;
        }

        /**
         * Releases an entry's reference or runs its destructor. The entry is already not Live, and an
         * exception from the object is dropped.
         */
        void drop_object(uint32_t index) noexcept
        {
            const auto& entry = live_arena_header()->entries[index];
            try {
                if (entry.offset == UINT32_MAX) {
                    g_live_arena_shared_ptrs[index].reset();
                } else if (entry.destroy) {
                    entry.destroy(live_arena_object_region() + entry.offset);
                }
            } catch (...) {
            }
        }

        /**
         * Marks that the slot is being given to another entry. A reader that began before sees the
         * sequence differ when it checks again, and drops what it read.
         */
        void change_sequence(LiveArenaEntry& entry) noexcept
        {
            std::atomic_ref(entry.sequence).fetch_add(2, std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_release);
        }

        /**
         * An entry as one reader saw it, copied so that a slot given to another entry meanwhile cannot change it.
         */
        struct Snapshot {
            char key[LIVE_ARENA_KEY_MAX];
            const std::type_info* type;
            LiveArenaKind kind;
            uint32_t size;
            void* object;

            [[nodiscard]] LiveArenaView view() const noexcept
            {
                return { .key = std::string_view(key), .type = type, .kind = kind, .size = size };
            }
        };

        /**
         * Copies a Live entry. False if it is not Live, or its slot was given to another entry while it was read.
         */
        bool snapshot_of(LiveArenaEntry& entry, Snapshot& out) noexcept
        {
            const uint32_t seen = std::atomic_ref(entry.sequence).load(std::memory_order_acquire);
            if (std::atomic_ref(entry.state).load(std::memory_order_acquire) != LiveArenaState::Live) {
                return false;
            }

            std::memcpy(out.key, entry.key, LIVE_ARENA_KEY_MAX);
            out.key[LIVE_ARENA_KEY_MAX - 1] = '\0';
            out.type = entry.type;
            out.kind = entry.kind;
            out.size = entry.kind == LiveArenaKind::Arena ? entry.size : 0U;
            out.object = object_of(entry);

            std::atomic_thread_fence(std::memory_order_acquire);
            return std::atomic_ref(entry.sequence).load(std::memory_order_relaxed) == seen;
        }

        /**
         * The Live entry under @p key, copied. A slot being given to another entry as it is read is skipped.
         */
        bool lookup(const char* key, Snapshot& found) noexcept
        {
            if (!live_key_fits(key)) {
                return false;
            }

            auto* header = live_arena_header();
            const uint32_t count = live_arena_count();
            for (uint32_t i = 0; i < count; ++i) {
                auto& entry = header->entries[i];
                if (std::atomic_ref(entry.state).load(std::memory_order_acquire) == LiveArenaState::Live
                    && std::strncmp(entry.key, key, LIVE_ARENA_KEY_MAX) == 0
                    && snapshot_of(entry, found)
                    && std::strncmp(found.key, key, LIVE_ARENA_KEY_MAX) == 0) {
                    return true;
                }
            }
            return false;
        }

    } // namespace

    LiveArenaEntry* live_arena_reclaim(const char* key) noexcept
    {
        if (!live_key_fits(key) || !close_directory()) {
            return nullptr;
        }

        auto* header = live_arena_header();
        const uint32_t count = live_arena_count();

        bool occupied = false;
        for (uint32_t i = 0; i < count && !occupied; ++i) {
            auto& entry = header->entries[i];
            std::atomic_ref state(entry.state);
            LiveArenaState now = state.load(std::memory_order_acquire);
            while (now == LiveArenaState::Empty) {
                MF_PAUSE_INSTRUCTION();
                now = state.load(std::memory_order_acquire);
            }
            occupied = now != LiveArenaState::Dead && std::strncmp(entry.key, key, LIVE_ARENA_KEY_MAX) == 0;
        }

        LiveArenaEntry* taken = nullptr;
        if (!occupied) {
            const uint32_t first = g_open == 0 ? 0U : g_marks[g_open - 1].first_slot;
            for (uint32_t i = first; i < count && !taken; ++i) {
                auto& entry = header->entries[i];
                if (std::atomic_ref(entry.state).load(std::memory_order_acquire) != LiveArenaState::Dead) {
                    continue;
                }
                change_sequence(entry);
                std::strncpy(entry.key, key, LIVE_ARENA_KEY_MAX - 1);
                entry.key[LIVE_ARENA_KEY_MAX - 1] = '\0';
                live_arena_mark(entry, LiveArenaState::Claimed);
                taken = &entry;
            }
        }

        open_directory();
        return taken;
    }

    void live_arena_published(LiveArenaEntry& entry) noexcept
    {
        const auto held = observers().read();
        if (!held) {
            return;
        }

        Snapshot snapshot;
        if (!snapshot_of(entry, snapshot)) {
            return;
        }

        const LiveArenaView view = snapshot.view();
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
    internal::Snapshot found;
    return internal::lookup(key, found) ? found.object : nullptr;
}

MAYAFLUX_ARENA_API void* live_cast_impl(const char* key, const std::type_info& type) noexcept
{
    internal::Snapshot found;
    if (!internal::lookup(key, found) || !found.type || *found.type != type) {
        return nullptr;
    }
    return found.object;
}

MAYAFLUX_ARENA_API uint32_t live_arena_begin() noexcept
{
    if (!internal::close_directory()) {
        return 0;
    }
    internal::settle();

    uint32_t generation = 0;
    if (internal::g_open < internal::g_marks.size()) {
        generation = internal::g_next_generation++;
        internal::g_marks[internal::g_open++] = {
            .generation = generation,
            .first_slot = internal::live_arena_count(),
            .bump = std::atomic_ref(internal::g_live_arena_bump).load(std::memory_order_relaxed),
        };
    }

    internal::open_directory();
    return generation;
}

MAYAFLUX_ARENA_API void live_arena_retire(uint32_t generation) noexcept
{
    if (!internal::close_directory()) {
        return;
    }
    internal::settle();

    size_t at = internal::g_open;
    for (size_t i = 0; i < internal::g_open; ++i) {
        if (internal::g_marks[i].generation == generation) {
            at = i;
            break;
        }
    }
    if (at == internal::g_open) {
        internal::open_directory();
        return;
    }

    const internal::Mark mark = internal::g_marks[at];
    auto* header = internal::live_arena_header();
    const uint32_t end = internal::live_arena_count();

    for (uint32_t i = end; i-- > mark.first_slot;) {
        auto& entry = header->entries[i];
        std::atomic_ref state(entry.state);
        const bool made = state.load(std::memory_order_acquire) == internal::LiveArenaState::Live;
        state.store(internal::LiveArenaState::Dead, std::memory_order_release);
        if (made) {
            internal::drop_object(i);
        }
    }

    for (uint32_t i = mark.first_slot; i < end; ++i) {
        auto& entry = header->entries[i];
        internal::change_sequence(entry);
        entry.type = nullptr;
        entry.destroy = nullptr;
        entry.key[0] = '\0';
        internal::live_arena_mark(entry, internal::LiveArenaState::Empty);
    }

    std::atomic_ref(internal::g_live_arena_bump).store(mark.bump, std::memory_order_relaxed);
    internal::g_open = at;
    std::atomic_ref(header->entry_count).store(mark.first_slot | internal::LIVE_ARENA_CLOSED, std::memory_order_release);
    internal::open_directory();
}

MAYAFLUX_ARENA_API bool live_arena_remove(const char* key) noexcept
{
    if (!internal::live_key_fits(key) || !internal::close_directory()) {
        return false;
    }

    bool removed = false;
    if (auto* entry = internal::live_arena_find(key)) {
        internal::live_arena_mark(*entry, internal::LiveArenaState::Dead);
        internal::drop_object(static_cast<uint32_t>(entry - internal::live_arena_header()->entries));
        removed = true;
    }

    internal::open_directory();
    return removed;
}

MAYAFLUX_ARENA_API void live_arena_for_each(LiveArenaCallback visit, void* user)
{
    if (!visit) {
        return;
    }

    auto* hdr = internal::live_arena_header();
    const uint32_t count = internal::live_arena_count();
    for (uint32_t i = 0; i < count; ++i) {
        internal::Snapshot snapshot;
        if (internal::snapshot_of(hdr->entries[i], snapshot)) {
            visit(user, snapshot.view());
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
