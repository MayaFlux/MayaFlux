#pragma once

#include "Accessor.hpp"

#include "MayaFlux/Transitive/Memory/Persist.hpp"

namespace MayaFlux {

/**
 * @brief The one object of a type that a program keeps its state in.
 *
 * Made the first time it is asked for and found after that, from any function, callback or
 * thread, and from live code that includes the same type. It lasts until End().
 *
 * Any struct will do, one declared inside a function included. An editor, or anything else that
 * lists states through described_states(), finds only a struct described with MF_DESCRIBE.
 *
 * Keep several of a kind as members of one struct. Finding is lock free and making allocates, so
 * ask once before using it on the audio thread. The members are as safe to share between
 * threads as those of any struct.
 *
 * @code
 * struct Stage { float turn = 0; bool follow = false; }& stage = MayaFlux::state<Stage>();
 *
 * on_key_pressed(window, IO::Keys::Space, [&] { stage.follow = !stage.follow; });
 * schedule_metro(0.1, [] { MayaFlux::state<Stage>().turn += 0.02F; });
 * @endcode
 *
 * A member that is a Nodes::Network::Control or a Nexus::Quantity takes a value from any thread
 * through assign() and is read with read(). A Control can be fed by a node as well.
 *
 * @code
 * struct { Control radius = 0.5; }& ring = MayaFlux::state();
 *
 * ring.radius = vega.Sine(0.2F) | Graphics;
 * schedule_metro(0.1, [&] { draw(ring.radius.read()); });
 * @endcode
 *
 * @tparam T A struct or class of your own.
 * @param args Constructor arguments, used only when the object is made. Two threads asking first
 *             may each construct one, and the one that is not kept is destroyed.
 */
template <typename T, typename... Args>
    requires std::is_class_v<T> && std::same_as<T, std::remove_cv_t<T>> && std::constructible_from<T, Args...>
[[nodiscard]] T& state(Args&&... args)
{
    static const void* const type = internal::canonical_identity(typeid(T));

    auto held = internal::find_state(type);
    if (!held) {
        internal::DescribeState describe = nullptr;
        if constexpr (Reflect::Described<T>) {
            describe = [](const std::shared_ptr<void>& object, void* tree) {
                *static_cast<AccessorTree*>(tree) = members(std::static_pointer_cast<T>(object));
            };
        }
        held = internal::hold_state({ .type = type, .object = std::make_shared<T>(std::forward<Args>(args)...), .describe = describe });
    }
    return *static_cast<T*>(held.get());
}

namespace detail {
    /** @brief Becomes a reference to the state of whatever struct it initializes, and never a copy. */
    struct StateOfTarget {
        template <typename T>
            requires std::is_class_v<T> && std::default_initializable<T>
        operator T&() const { return MayaFlux::state<T>(); }

        template <typename T>
            requires std::is_class_v<T>
        operator T() const = delete;
    };
}

/**
 * @brief The state of the struct on the left, which then needs no name.
 *
 * Each such struct in the source is one state, as a static there would be.
 *
 * @code
 * schedule_metro(0.1, [] {
 *     struct { int frame = 0; }& here = MayaFlux::state();
 *     ++here.frame;
 * });
 * @endcode
 */
[[nodiscard]] inline detail::StateOfTarget state()
{
    return {};
}

/**
 * @brief The members of every described state, to show, edit or save, in the order they were made.
 *
 * Each tree holds its object weakly and writes straight into it. A state whose struct is not
 * described with MF_DESCRIBE is not listed.
 */
[[nodiscard]] inline std::vector<AccessorTree> described_states()
{
    std::vector<AccessorTree> trees;
    for (const auto& held : internal::held_states()) {
        if (held.describe) {
            held.describe(held.object, &trees.emplace_back());
        }
    }
    return trees;
}

} // namespace MayaFlux
