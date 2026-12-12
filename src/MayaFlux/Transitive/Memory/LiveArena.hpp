#pragma once

#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux {

namespace internal {

    /**
     * @brief Turns on exposure for the MF_LIVE_EXPOSE macros in the linked library.
     *
     * Called at load time by any translation unit compiled with MAYAFLUX_LIVE.
     * Library code such as the Creator factories cannot see the caller's define,
     * so they consult this flag instead. There is no way to turn it off again.
     */
    MAYAFLUX_ARENA_API void enable_live_exposure() noexcept;

    /**
     * @brief Reports whether live exposure has been enabled.
     *
     * @return true once any translation unit compiled with MAYAFLUX_LIVE has
     *         loaded, false otherwise.
     */
    MAYAFLUX_ARENA_API bool live_exposure_enabled() noexcept;

    /**
     * @brief Maximum number of objects that can be registered in the live arena.
     */
    inline constexpr std::size_t LIVE_ARENA_MAX_ENTRIES = 256;

    /**
     * @brief Maximum length of a live arena key, including null terminator.
     */
    inline constexpr std::size_t LIVE_ARENA_KEY_MAX = 64;

    /**
     * @brief Default capacity of the live arena in bytes.
     */
    inline constexpr std::size_t LIVE_ARENA_CAPACITY = static_cast<const std::size_t>(16 * 1024 * 1024);

    // =========================================================================

    /**
     * @brief Where a directory entry is in its life. Only Live entries can be looked up.
     */
    enum class LiveArenaState : uint8_t {
        Empty,
        Claimed,
        Live,
        Dead
    };

    /**
     * @brief Single directory entry mapping a string key to a location within the arena.
     *
     * offset == UINT32_MAX indicates an externally owned object whose pointer
     * is stored in g_live_arena_shared_ptrs at the same index. state is read and
     * written only through std::atomic_ref.
     */
    struct LiveArenaEntry {
        char key[LIVE_ARENA_KEY_MAX];
        uint32_t offset;
        uint32_t size;
        LiveArenaState state;
    };

    /**
     * @brief POD header block placed at the start of the arena storage.
     *
     * The directory array lives here. All offsets in LiveArenaEntry are
     * relative to the first byte of object storage that follows this header.
     */
    struct LiveArenaHeader {
        uint32_t entry_count;
        LiveArenaEntry entries[LIVE_ARENA_MAX_ENTRIES];
    };

    // =========================================================================

    /**
     * @brief Raw backing storage for the live arena with external linkage.
     *
     * Exported so the JIT can locate it via DynamicLibrarySearchGenerator.
     * The first sizeof(LiveArenaHeader) bytes are the directory.
     * Object storage begins immediately after.
     */
    alignas(std::max_align_t) extern MAYAFLUX_ARENA_API unsigned char g_live_arena_storage[LIVE_ARENA_CAPACITY];

    /**
     * @brief Byte offset of the bump pointer from the start of the object region.
     */
    extern MAYAFLUX_ARENA_API uint32_t g_live_arena_bump;

    /**
     * @brief Shared ownership table for objects registered via expose_live.
     *
     * Stores shared_ptr<void> so live_cast can reconstruct a typed shared_ptr<T>
     * via static_pointer_cast. Null for bump-allocated entries.
     */
    extern MAYAFLUX_ARENA_API std::shared_ptr<void> g_live_arena_shared_ptrs[LIVE_ARENA_MAX_ENTRIES];

    /**
     * @brief Whether the MF_LIVE_EXPOSE macros publish objects to the arena.
     *
     * Set through enable_live_exposure() and read through live_exposure_enabled().
     */
    extern MAYAFLUX_ARENA_API std::atomic<bool> g_live_exposure_enabled;

    // =========================================================================

    /**
     * @brief Returns a pointer to the header block at the start of arena storage.
     */
    inline LiveArenaHeader* live_arena_header() noexcept
    {
        return reinterpret_cast<LiveArenaHeader*>(g_live_arena_storage);
    }

    /**
     * @brief Returns a pointer to the object region (immediately after the header).
     */
    inline unsigned char* live_arena_object_region() noexcept
    {
        return g_live_arena_storage + sizeof(LiveArenaHeader);
    }

    /**
     * @brief Aligns @p value up to the next multiple of @p align.
     */
    inline uint32_t align_up(uint32_t value, uint32_t align) noexcept
    {
        return (value + align - 1U) & ~(align - 1U);
    }

    /**
     * @brief True if @p key is a non empty string the directory can hold whole.
     *
     * Longer keys are refused, never truncated, so two keys cannot alias.
     */
    inline bool live_key_fits(const char* key) noexcept
    {
        return key && *key != '\0' && std::memchr(key, '\0', LIVE_ARENA_KEY_MAX) != nullptr;
    }

    /**
     * @brief Number of directory slots claimed so far, live or not.
     */
    inline uint32_t live_arena_count() noexcept
    {
        return std::atomic_ref(live_arena_header()->entry_count).load(std::memory_order_acquire);
    }

    /**
     * @brief Sets the state of @p entry, publishing everything written to it before.
     */
    inline void live_arena_mark(LiveArenaEntry& entry, LiveArenaState state) noexcept
    {
        std::atomic_ref(entry.state).store(state, std::memory_order_release);
    }

    /**
     * @brief Locates a live directory entry by key.
     * @return Pointer to the matching entry, or nullptr if not found.
     */
    inline LiveArenaEntry* live_arena_find(const char* key) noexcept
    {
        if (!live_key_fits(key)) {
            return nullptr;
        }

        auto* hdr = live_arena_header();
        const uint32_t count = live_arena_count();
        for (uint32_t i = 0; i < count; ++i) {
            auto& entry = hdr->entries[i];
            if (std::atomic_ref(entry.state).load(std::memory_order_acquire) == LiveArenaState::Live
                && std::strncmp(entry.key, key, LIVE_ARENA_KEY_MAX) == 0) {
                return &entry;
            }
        }
        return nullptr;
    }

    /**
     * @brief Takes a directory slot for @p key without making it visible.
     *
     * Safe from any number of threads: of the claims on one key only the first
     * succeeds. The caller fills the entry, then marks it Live, or Dead to give
     * the key up. Returns nullptr if the key is taken, does not fit, or the
     * directory is full.
     */
    inline LiveArenaEntry* live_arena_claim(const char* key) noexcept
    {
        if (!live_key_fits(key) || live_arena_find(key)) {
            return nullptr;
        }

        auto* hdr = live_arena_header();
        std::atomic_ref count(hdr->entry_count);
        uint32_t index = count.load(std::memory_order_acquire);
        do {
            if (index >= LIVE_ARENA_MAX_ENTRIES) {
                return nullptr;
            }
        } while (!count.compare_exchange_weak(index, index + 1, std::memory_order_acq_rel, std::memory_order_acquire));

        auto& entry = hdr->entries[index];
        std::strncpy(entry.key, key, LIVE_ARENA_KEY_MAX - 1);
        entry.key[LIVE_ARENA_KEY_MAX - 1] = '\0';
        live_arena_mark(entry, LiveArenaState::Claimed);

        for (uint32_t i = 0; i < index; ++i) {
            auto& earlier = hdr->entries[i];
            std::atomic_ref earlier_state(earlier.state);
            LiveArenaState state = earlier_state.load(std::memory_order_acquire);
            while (state == LiveArenaState::Empty) {
                MF_PAUSE_INSTRUCTION();
                state = earlier_state.load(std::memory_order_acquire);
            }
            if (state != LiveArenaState::Dead && std::strncmp(earlier.key, key, LIVE_ARENA_KEY_MAX) == 0) {
                live_arena_mark(entry, LiveArenaState::Dead);
                return nullptr;
            }
        }
        return &entry;
    }

    /**
     * @brief Claims @p key and @p size bytes of the arena aligned to @p alignment.
     *
     * The entry is not visible until the caller has constructed the object and
     * marked it Live. Returns nullptr if the arena is full or the claim fails.
     */
    inline LiveArenaEntry* live_arena_alloc(const char* key, uint32_t size, uint32_t alignment) noexcept
    {
        constexpr auto capacity = static_cast<uint32_t>(LIVE_ARENA_CAPACITY - sizeof(LiveArenaHeader));
        if (size > capacity) {
            return nullptr;
        }

        auto* entry = live_arena_claim(key);
        if (!entry) {
            return nullptr;
        }

        const auto base = reinterpret_cast<std::uintptr_t>(live_arena_object_region());
        std::atomic_ref bump(g_live_arena_bump);
        uint32_t used = bump.load(std::memory_order_relaxed);
        uint32_t offset {};
        do {
            const std::uintptr_t aligned = (base + used + alignment - 1U) & ~static_cast<std::uintptr_t>(alignment - 1U);
            offset = static_cast<uint32_t>(aligned - base);
            if (offset > capacity || size > capacity - offset) {
                live_arena_mark(*entry, LiveArenaState::Dead);
                return nullptr;
            }
        } while (!bump.compare_exchange_weak(used, offset + size, std::memory_order_relaxed));

        entry->offset = offset;
        entry->size = size;
        return entry;
    }

    /**
     * @brief Registers an externally owned shared_ptr under @p key.
     *
     * Stores shared_ptr<void> in g_live_arena_shared_ptrs at the entry index.
     * offset is set to UINT32_MAX to distinguish from bump-allocated entries.
     *
     * @return true on success, false if @p shared is empty, the key is taken or
     *         does not fit, or the directory is full.
     */
    inline bool live_arena_expose(const char* key, std::shared_ptr<void> shared) noexcept
    {
        if (!shared) {
            return false;
        }

        auto* entry = live_arena_claim(key);
        if (!entry) {
            return false;
        }

        entry->offset = UINT32_MAX;
        entry->size = UINT32_MAX;
        g_live_arena_shared_ptrs[entry - live_arena_header()->entries] = std::move(shared);
        live_arena_mark(*entry, LiveArenaState::Live);
        return true;
    }

    /**
     * @brief Extracts the unqualified type name from a compiler-generated function signature.
     *
     * Parses __PRETTY_FUNCTION__ to extract the final component of a fully qualified
     * type name. Used by MF_LIVE_EXPOSE_AUTO to derive stable per-type key prefixes
     * without requiring the caller to supply a string literal.
     *
     * @tparam T Type to name.
     * @return string_view into static storage valid for the process lifetime.
     */
    template <typename T>
    constexpr std::string_view live_type_name() noexcept
    {
        return ::MayaFlux::Reflect::short_type_name<T>();
    }

    /**
     * @brief Formats a live arena key as "TypeName_N" into @p buf.
     *
     * @param buf   Destination buffer of at least LIVE_ARENA_KEY_MAX bytes.
     * @param name  Unqualified type name, typically from live_type_name<T>().
     * @param count Index appended after the name.
     */
    inline void live_format_key(char* buf, std::string_view name, uint32_t count) noexcept
    {
        const int suffix = std::snprintf(nullptr, 0, "_%u", count);
        const size_t room = LIVE_ARENA_KEY_MAX - 1 - static_cast<size_t>(suffix);
        std::snprintf(buf, LIVE_ARENA_KEY_MAX, "%.*s_%u",
            static_cast<int>(std::min(name.size(), room)), name.data(), count);
    }

} // namespace MayaFlux::internal

#ifdef MAYAFLUX_LIVE
namespace internal {
    /**
     * @brief Enables live exposure at load time in any translation unit compiled with MAYAFLUX_LIVE.
     */
    [[maybe_unused]] static const bool live_exposure_registration = []() noexcept {
        enable_live_exposure();
        return true;
    }();
}
#endif

/**
 * @brief Exposes @p ptr to the live arena under a user-supplied key when live exposure is enabled.
 *
 * Exposure is enabled by defining MAYAFLUX_LIVE before including MayaFlux
 * headers in the client. Without it the macro does nothing at runtime.
 */
#define MF_LIVE_EXPOSE(key, ptr)                           \
    do {                                                   \
        if (::MayaFlux::internal::live_exposure_enabled()) \
            ::MayaFlux::expose_live((key), (ptr));         \
    } while (0)

/**
 * @brief Auto-expose variant that deduces the key prefix from the shared_ptr element type.
 *
 * Generates keys of the form "TypeName_N" where N is the first index not yet
 * taken for that type, so each type keeps one sequence across every call site:
 * Sine_0, Sine_1, Phasor_0, Phasor_1, etc.
 *
 * Use when no explicit name is available at the call site (e.g. read_* methods).
 *
 * @param ptr shared_ptr whose element_type drives the key prefix.
 */
#define MF_LIVE_EXPOSE_AUTO(ptr)                                                    \
    do {                                                                            \
        if (::MayaFlux::internal::live_exposure_enabled()) {                        \
            using _MfT = typename std::remove_cvref_t<decltype(ptr)>::element_type; \
            ::MayaFlux::expose_live_indexed(                                        \
                ::MayaFlux::internal::live_type_name<_MfT>(), (ptr));               \
        }                                                                           \
    } while (0)

/**
 * @brief Auto-expose variant with an explicit name prefix.
 *
 * Generates keys of the form "name_N" where N is the first index not yet taken
 * for that name, so every overload of a Creator factory shares one sequence.
 * Use inside Creator factories where the method name is a string literal.
 *
 * @param name String literal key prefix, typically the factory name.
 * @param ptr  shared_ptr to expose.
 */
#define MF_LIVE_EXPOSE_NAMED(name, ptr)                          \
    do {                                                         \
        if (::MayaFlux::internal::live_exposure_enabled()) {     \
            ::MayaFlux::expose_live_indexed(                     \
                std::string_view { (name) }, (ptr));             \
        }                                                        \
    } while (0)
// =============================================================================

/**
 * @brief Constructs a T in-place inside the live arena and registers it under @p key.
 *
 * The arena owns the storage, and the returned shared_ptr is valid for the
 * process lifetime. Reachable from JIT'd code via live_cast<T>(key).
 *
 * @tparam T    Type to construct.
 * @param  key  Null-terminated string used to locate the object from the JIT.
 *              Must be unique within the arena.
 * @param  args Arguments forwarded to T's constructor.
 * @return shared_ptr to the constructed object, or nullptr if the arena is
 *         full, or @p key is already registered, null, empty or too long.
 */
template <typename T, typename... Args>
std::shared_ptr<T> make_live(const char* key, Args&&... args)
{
    auto* entry = internal::live_arena_alloc(
        key,
        static_cast<uint32_t>(sizeof(T)),
        static_cast<uint32_t>(alignof(T)));

    if (!entry) {
        return nullptr;
    }

    T* obj {};
    try {
        obj = ::new (internal::live_arena_object_region() + entry->offset) T(std::forward<Args>(args)...);
    } catch (...) {
        internal::live_arena_mark(*entry, internal::LiveArenaState::Dead);
        throw;
    }
    internal::live_arena_mark(*entry, internal::LiveArenaState::Live);
    return std::shared_ptr<T>(obj, [](T*) { });
}

/**
 * @brief Exposes an existing shared_ptr-managed object to the live arena under @p key.
 *
 * The shared_ptr ref-count is incremented; the object remains alive at least
 * as long as the arena entry exists. Reachable from JIT'd code via live_cast<T>(key).
 *
 * @tparam T   Type of the object.
 * @param  key Null-terminated string used to locate the object from the JIT.
 * @param  obj shared_ptr to the existing object.
 * @return true on success, false if @p key is already registered or the
 *         directory is full.
 */
template <typename T>
bool expose_live(const char* key, const std::shared_ptr<T>& obj) noexcept
{
    return internal::live_arena_expose(key, std::static_pointer_cast<void>(obj));
}

/**
 * @brief Exposes an existing raw pointer to the live arena under @p key.
 *
 * Lifetime management remains entirely the caller's responsibility.
 * The arena stores a no-op shared_ptr so live_cast returns a valid
 * shared_ptr without affecting the object's actual lifetime.
 *
 * @tparam T   Type of the object.
 * @param  key Null-terminated string used to locate the object from the JIT.
 * @param  ptr Raw pointer to the existing object.
 * @return true on success, false if @p key is already registered or the
 *         directory is full.
 */
template <typename T>
bool expose_live(const char* key, T* ptr) noexcept
{
    return internal::live_arena_expose(key, std::shared_ptr<void>(ptr, [](void*) { }));
}

/**
 * @brief Exposes @p obj under the first free key of the form "prefix_N".
 *
 * N starts at 0 and advances past keys already in the arena, so every call
 * site sharing a prefix, such as the overloads of one Creator factory, draws
 * from one sequence and none of them collide.
 *
 * @tparam T      Type of the object.
 * @param  prefix Key prefix.
 * @param  obj    shared_ptr to the existing object.
 * @return true on success, false if the directory is full.
 */
template <typename T>
bool expose_live_indexed(std::string_view prefix, const std::shared_ptr<T>& obj) noexcept
{
    if (!obj || internal::live_arena_count() >= internal::LIVE_ARENA_MAX_ENTRIES) {
        return false;
    }

    char key[internal::LIVE_ARENA_KEY_MAX];
    for (uint32_t index = 0; index < internal::LIVE_ARENA_MAX_ENTRIES; ++index) {
        internal::live_format_key(key, prefix, index);
        if (internal::live_arena_expose(key, std::static_pointer_cast<void>(obj))) {
            return true;
        }
    }
    return false;
}

/**
 * @brief Internal implementation for live_cast. Resolves through the export
 *        table so JIT'd code can reach arena globals across DLL boundaries.
 *
 * @param  key Null-terminated arena key.
 * @return Raw pointer to the registered object, or nullptr.
 */
MAYAFLUX_ARENA_API void* live_cast_impl(const char* key) noexcept;

/**
 * @brief Retrieves a live-arena object by key as a shared_ptr<T>.
 *
 * The returned shared_ptr does not own the object. The arena, or the original
 * expose_live caller, manages its lifetime.
 *
 * @tparam T   Expected type of the registered object.
 * @param  key Null-terminated string used at make_live or expose_live time.
 * @return shared_ptr<T>, or nullptr if the key is not found.
 */
template <typename T>
std::shared_ptr<T> live_cast(const char* key) noexcept
{
    void* ptr = live_cast_impl(key);
    if (!ptr) {
        return nullptr;
    }
    return std::shared_ptr<T>(static_cast<T*>(ptr), [](T*) { });
}

/**
 * @brief Dumps all live arena entries to stderr.
 *
 * Prints each occupied entry's index, key, and offset, followed by
 * the total entry count and bump pointer value. Intended for diagnostic
 * use during development; output goes to stderr unconditionally.
 */
MAYAFLUX_ARENA_API void live_arena_dump() noexcept;

} // namespace MayaFlux
