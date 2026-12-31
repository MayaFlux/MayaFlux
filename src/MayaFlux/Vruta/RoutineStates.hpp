#pragma once

#include "MayaFlux/Transitive/Memory/Identity.hpp"
#include "MayaFlux/Transitive/Memory/Persist.hpp"
#include "MayaFlux/Transitive/Reflect/Describe.hpp"

namespace MayaFlux {

struct AccessorTree;

template <Reflect::Described S>
[[nodiscard]] AccessorTree members(const std::shared_ptr<S>& object);

}

namespace MayaFlux::Vruta {

/**
 * @class RoutineStates
 * @brief The structs one coroutine keeps its state in, one of each type.
 *
 * Reached through set_state() and get_state() of a promise, a Routine or an Event. MayaFlux::state()
 * is the one struct of a type for the whole program, and this is the one for a single coroutine.
 *
 * Keeping a struct with MF_DESCRIBE needs Transitive/Facet/Accessor.hpp, which MayaFlux.hpp includes.
 */
class MAYAFLUX_API RoutineStates {
public:
    /** @brief Keep a struct, or assign it to the one of its type, which stays where it is. */
    template <typename T>
        requires std::is_class_v<T>
    T& set(T value)
    {
        if (T* held = get<T>()) {
            *held = std::move(value);
            return *held;
        }

        MayaFlux::internal::DescribeState describe = nullptr;
        if constexpr (Reflect::Described<T>) {
            describe = [](const std::shared_ptr<void>& object, void* tree) {
                *static_cast<AccessorTree*>(tree) = members(std::static_pointer_cast<T>(object));
            };
        }
        auto made = std::make_shared<T>(std::move(value));
        T& kept = *made;
        m_held.push_back({ .type = type_of<T>(), .object = std::move(made), .describe = describe });
        return kept;
    }

    /** @brief The struct of a type, or null when there is none. */
    template <typename T>
        requires std::is_class_v<T>
    [[nodiscard]] T* get() const
    {
        const auto held = std::ranges::find(m_held, type_of<T>(), &MayaFlux::internal::HeldState::type);
        return held == m_held.end() ? nullptr : static_cast<T*>(held->object.get());
    }

    /** @brief The members of each struct with MF_DESCRIBE, in the order they were first set. */
    [[nodiscard]] std::vector<AccessorTree> described() const;

private:
    template <typename T>
    [[nodiscard]] static const void* type_of()
    {
        static const void* const type = MayaFlux::internal::canonical_identity(typeid(T));
        return type;
    }

    std::vector<MayaFlux::internal::HeldState> m_held;
};

} // namespace MayaFlux::Vruta
