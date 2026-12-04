#pragma once

#include "Bridge.hpp"

#include "MayaFlux/Transitive/Facet/Accessor.hpp"

/**
 * @file Mirrored.hpp
 * @brief An AccessorTree kept live in Bridge states, with or without anything drawn.
 */

namespace MayaFlux::Portal::Forma {

/**
 * @class Mirrored
 * @brief A tree whose values are Bridge states, made by Bridge::mirror().
 *
 * Once a frame it takes the tree's snapshots, so a host is read once however
 * many of its members are used, and remakes any subtree whose shape changed.
 * A value is made when first asked for and kept in step as Bridge::mirror()
 * does, so Bridge::feed and Bridge::deliver apply to it:
 *
 * @code
 * auto physics_state = bridge().mirror(controls(physics));
 * const auto drag = physics_state->value<double>(FacetMember<&PhysicsControls::drag>::id());
 * bridge().feed(drag, [lfo](const double& now) { return now * lfo->get_last_output(); });
 * @endcode
 *
 * It lasts while held, or until close().
 */
class MAYAFLUX_API Mirrored : public std::enable_shared_from_this<Mirrored> {
public:
    /** @brief Told of a subtree after it was remade in place, or of the root. */
    using Reshaped = std::function<void(AccessorTree&)>;

    Mirrored(const Mirrored&) = delete;
    Mirrored& operator=(const Mirrored&) = delete;
    Mirrored(Mirrored&&) = delete;
    Mirrored& operator=(Mirrored&&) = delete;
    ~Mirrored();

    /** @brief The mirrored tree. An accessor with no key was given its address here as one. */
    [[nodiscard]] AccessorTree& tree() noexcept { return m_tree; }

    /**
     * @brief The live value of an accessor in tree(), made when first asked for.
     * @return Null when @p accessor is not in the tree, is not of T, or this is closed.
     */
    template <typename T>
    [[nodiscard]] std::shared_ptr<MappedState<T>> value(const Accessor& accessor)
    {
        const Access<T>* access = accessor.as<T>();
        if (!access || !holds(accessor))
            return nullptr;

        if (const auto found = m_values.find(&accessor); found != m_values.end())
            return std::static_pointer_cast<MappedState<T>>(found->second.state);

        auto state = std::make_shared<MappedState<T>>();
        state->write(T {});
        m_bridge->attach(state);
        m_bridge->mirror(state, *access);

        auto pending = std::make_shared<std::optional<T>>();
        m_bridge->feed(state, [pending](const T&) { return std::exchange(*pending, std::nullopt); });

        m_values.emplace(&accessor,
            Value {
                .state = state,
                .ref = { state->layer, state->id },
                .offer = [pending](const std::any& entered) {
                    const T* typed = std::any_cast<T>(&entered);
                    if (typed)
                        *pending = *typed;
                    return typed != nullptr;
                },
            });
        return state;
    }

    /**
     * @brief Take a value given by hand, in the accessor's own type.
     *
     * With a live value() it goes in ahead of every stage fed to that value, so
     * they see it and may reshape it. Without one it is written directly.
     * Accessor::decode() and Accessor::from_number() give such a value.
     *
     * @return False when it is empty or of another type, or the accessor is read
     *         only or not in the tree.
     */
    bool enter(const Accessor& accessor, const std::any& value);

    /** @brief value() of the first accessor in tree() with this key. */
    template <typename T>
    [[nodiscard]] std::shared_ptr<MappedState<T>> value(const void* key)
    {
        const Accessor* found = m_tree.find(key);
        return found ? value<T>(*found) : nullptr;
    }

    /** @brief Call @p fn after a subtree is remade. Values of its old accessors are gone by then. */
    void on_reshape(Reshaped fn) { m_reshaped = std::move(fn); }

    /** @brief Take snapshots and follow shape changes now, as the frame does. */
    void update();

    /** @brief Unbind every value and drop the snapshots. Safe to call again. */
    void close();

    [[nodiscard]] bool closed() const noexcept { return m_closed; }

private:
    friend class Bridge;

    struct Value {
        std::shared_ptr<void> state;
        ElementRef ref;
        std::function<bool(const std::any&)> offer;
    };

    Mirrored(Bridge& bridge, AccessorTree tree);

    void follow(AccessorTree& tree);
    [[nodiscard]] bool holds(const Accessor& accessor) const;

    Bridge* m_bridge;
    std::weak_ptr<void> m_alive;
    AccessorTree m_tree;
    std::unordered_map<const Accessor*, Value> m_values;
    Reshaped m_reshaped;
    ElementRef m_tick;
    bool m_closed {};
};

} // namespace MayaFlux::Portal::Forma
