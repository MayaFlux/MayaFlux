#pragma once

#include "LiveArena.hpp"

namespace MayaFlux {

namespace internal {
    /**
     * @brief Hand one reference to the persistent store, which the arena library owns.
     *
     * Every store() and make_persistent() call lands here, so the storage is only
     * ever grown by the library that holds it, whichever module made the object.
     */
    MAYAFLUX_ARENA_API void retain_persistent(std::shared_ptr<void> obj);

    /** @brief Writes the AccessorTree of a described state object into the one @p tree points to. */
    using DescribeState = void (*)(const std::shared_ptr<void>& object, void* tree);

    /** @brief One object state() keeps. describe is null for a type that is not described. */
    struct HeldState {
        const void* type {};
        std::shared_ptr<void> object;
        DescribeState describe {};
    };

    /** @brief The state object of a type, by its canonical_identity, or null. Lock free. */
    [[nodiscard]] MAYAFLUX_ARENA_API std::shared_ptr<void> find_state(const void* type) noexcept;

    /** @brief Keep @p made unless its type already has an object. @return The one that is kept. */
    [[nodiscard]] MAYAFLUX_ARENA_API std::shared_ptr<void> hold_state(HeldState made);

    /** @brief Every object state() keeps, in the order they were made. */
    [[nodiscard]] MAYAFLUX_ARENA_API std::vector<HeldState> held_states();

    /** @brief Every object the persistent store holds, in the order they were stored, once for each time. */
    [[nodiscard]] MAYAFLUX_ARENA_API std::vector<std::shared_ptr<void>> held_objects();

    /**
     * @brief Release these objects, stored or kept by state(), and no others.
     *
     * Stored ones go first, then states, newest first in each. An object stored more often than it
     * is listed keeps its earlier references. One that is not held is ignored.
     */
    MAYAFLUX_ARENA_API void release_held(std::span<const std::shared_ptr<void>> objects);

    /**
     * @brief Release every reference the persistent store holds, then every state object, newest first in each.
     *
     * Destructors run here, so call it while the code that made the objects,
     * including JIT code, is still loaded.
     */
    MAYAFLUX_ARENA_API void cleanup_persistent_store();

} // namespace MayaFlux::internal

/**
 * @brief Transfer ownership of an existing object to the persistent store for process lifetime.
 * @tparam T Any type managed by shared_ptr.
 * @param obj Object to retain.
 * @return The same shared_ptr, allowing inline chaining.
 */
template <typename T>
std::shared_ptr<T> store(std::shared_ptr<T> obj)
{
    internal::retain_persistent(obj);
    return obj;
}

/**
 * @brief Transfer ownership of an existing object to the persistent store and
 *        expose it to the live arena under @p key.
 *
 * The persistent store retains the object for process lifetime. The live arena
 * entry allows JIT'd code to reach the object via live_cast<T>(key).
 * No-op on the arena side when live exposure is disabled. The object is retained
 * but not exposed if the key is empty, taken, longer than the arena holds, or has
 * a null character in it.
 *
 * @tparam T   Any type managed by shared_ptr.
 * @param  key Arena key used to locate the object from JIT'd code.
 * @param  obj Object to retain and expose.
 * @return The same shared_ptr, allowing inline chaining.
 */
template <typename T>
std::shared_ptr<T> store(std::string_view key, std::shared_ptr<T> obj)
{
    if (!key.empty() && !std::memchr(key.data(), '\0', key.size())) {
        MF_LIVE_EXPOSE(std::string(key).c_str(), obj);
    }
    internal::retain_persistent(obj);
    return obj;
}

/**
 * @brief Transfer ownership of a value to the persistent store for process lifetime.
 * @tparam T Any movable type.
 * @param obj Value to store. Moved into a shared_ptr internally.
 */
template <typename T>
void store(T obj)
{
    internal::retain_persistent(std::make_shared<T>(std::move(obj)));
}

/**
 * @brief Construct a T in place, retain it for process lifetime, and return a shared handle.
 * @tparam T Type to construct.
 * @tparam Args Constructor argument types.
 * @param args Forwarded to std::make_shared<T>.
 * @return Shared pointer to the newly constructed object.
 */
template <typename T, typename... Args>
std::shared_ptr<T> make_persistent_shared(Args&&... args)
{
    auto obj = store(std::make_shared<T>(std::forward<Args>(args)...));
    MF_LIVE_EXPOSE_AUTO(obj);
    return obj;
}

/**
 * @brief Construct a T in place, retain it for process lifetime, and return a direct reference.
 * @tparam T Type to construct.
 * @tparam Args Constructor argument types.
 * @param args Forwarded to std::make_shared<T>.
 * @return Reference to the newly constructed object. Lifetime is the process lifetime.
 */
template <typename T, typename... Args>
T& make_persistent(Args&&... args)
{
    return *make_persistent_shared<T>(std::forward<Args>(args)...);
}

/**
 * @brief Store a value in the persistent store and return a reference to it.
 * @tparam T Deduced from the argument.
 * @param val Value to store. Moved into a shared_ptr internally.
 * @return Reference to the stored object. Lifetime is the process lifetime.
 */
template <typename T>
std::decay_t<T>& make_persistent(T&& val)
{
    auto ptr = std::make_shared<std::decay_t<T>>(std::forward<T>(val));
    auto& ref = *ptr;
    internal::retain_persistent(std::move(ptr));
    return ref;
}

} // namespace MayaFlux
