#pragma once

#include "Accessor.hpp"
#include "ControlSnapshot.hpp"
#include "ControlValue.hpp"
#include "ControlValueStore.hpp"
#include "ControlValueText.hpp"

/**
 * @file AccessorSources.hpp
 * @brief Accessors over control hosts, control stores and operation configs.
 *
 * Each holds what it reaches weakly.
 */

namespace MayaFlux {

/**
 * @concept ControlHost
 * @brief Anything with a Controls struct, get() and set(const Controls&), as networks, operators and entities have.
 */
template <typename H>
concept ControlHost = requires(H& host, const H& view, const typename H::Controls& incoming) {
    view.get();
    host.set(incoming);
};

namespace detail {

    /** @brief Whether S is a ControlSnapshot, and of what. */
    template <typename S>
    struct IsControlSnapshot : std::false_type { };

    template <typename T>
    struct IsControlSnapshot<ControlSnapshot<T>> : std::true_type {
        using value_type = T;
    };

    /** @brief The value type of control<Member, T>: T, or what a ControlSnapshot holds when T is left out. */
    template <typename Slot, typename T>
    struct SlotValueType {
        using type = T;
    };

    template <typename Held>
    struct SlotValueType<ControlSnapshot<Held>, void> {
        using type = Held;
    };

    template <typename T, typename Slot>
    [[nodiscard]] std::optional<T> slot_value(const Slot& slot)
    {
        if constexpr (std::same_as<T, Slot>) {
            return slot;
        } else if constexpr (IsControlSnapshot<Slot>::value) {
            const auto held = slot.value();
            return held ? std::optional<T>(T(*held)) : std::nullopt;
        } else {
            if (!slot.has_value() || slot.width() != Slot(T {}).width())
                return std::nullopt;
            return slot.template value<T>();
        }
    }

    template <typename Slot>
    [[nodiscard]] bool bound_to_source(const Slot& slot)
    {
        if constexpr (requires { slot.sourced(); }) {
            return slot.sourced();
        } else {
            return false;
        }
    }

    /** The controls of one host, copied once and read by every accessor of it. */
    template <typename Host>
    struct HostSnapshot {
        std::weak_ptr<Host> host;
        std::optional<typename Host::Controls> held;

        /** Call visit with the snapshot, or with a fresh copy while none is held. False once the host is gone. */
        template <typename Visit>
        bool with(Visit&& visit)
        {
            if (held) {
                if (host.expired())
                    return false;
                visit(*held);
                return true;
            }
            const auto locked = host.lock();
            if (!locked)
                return false;
            auto now = locked->get();
            visit(now);
            return true;
        }

        void take()
        {
            if (const auto locked = host.lock())
                held = locked->get();
            else
                held.reset();
        }
    };

    template <typename Host>
    [[nodiscard]] std::shared_ptr<HostSnapshot<Host>> snapshot_of(const std::shared_ptr<Host>& host)
    {
        auto made = std::make_shared<HostSnapshot<Host>>();
        made->host = host;
        return made;
    }

    /** An accessor of one slot of a host, reached by a projection of its Controls. */
    template <typename V, typename Host, typename Project>
    [[nodiscard]] Accessor host_slot(const std::shared_ptr<HostSnapshot<Host>>& snapshot, Project project, std::string name)
    {
        using Controls = typename Host::Controls;
        using Slot = std::remove_cvref_t<decltype(project(std::declval<Controls&>()))>;

        return Accessor::make<V>(
            [snapshot, project]() -> std::optional<V> {
                std::optional<V> out;
                snapshot->with([&](Controls& controls) { out = slot_value<V>(project(controls)); });
                return out;
            },
            [snapshot, project](const V& value) {
                const auto held = snapshot->host.lock();
                if (!held)
                    return;

                Controls incoming;
                if constexpr (std::same_as<V, Slot>) {
                    project(incoming) = value;
                } else {
                    bool bound = false;
                    snapshot->with([&](Controls& controls) { bound = bound_to_source(project(controls)); });
                    if (bound)
                        return;
                    project(incoming) = Slot(value);
                }
                held->set(incoming);
            },
            std::move(name));
    }

    /**
     * An accessor of a numeric slot whose value type nothing declares, typed by
     * what the slot holds now.
     */
    template <typename Slot>
    [[nodiscard]] Accessor untyped_slot(std::function<std::optional<Slot>()> read,
        std::function<void(const Slot&)> write, std::string name)
    {
        const auto now = read();
        const ControlType* type = now ? now->type() : nullptr;
        const size_t width = now ? now->width() : 0;

        const auto typed = [&]<typename T>(std::type_identity<T>) {
            return Accessor::make<T>(
                [read]() -> std::optional<T> {
                    const auto slot = read();
                    return slot ? slot_value<T>(*slot) : std::nullopt;
                },
                [read, write](const T& value) {
                    const auto slot = read();
                    if (slot && !bound_to_source(*slot))
                        write(Slot(value));
                },
                name);
        };

        if (type && type->id == std::type_index(typeid(bool)))
            return typed(std::type_identity<bool> {});

        switch (width) {
        case 1:
            break;
        case 2:
            return typed(std::type_identity<glm::vec2> {});
        case 3:
            return typed(std::type_identity<glm::vec3> {});
        case 4:
            return typed(std::type_identity<glm::vec4> {});
        default:
            return Accessor::make<std::string>(
                [read]() -> std::optional<std::string> {
                    const auto slot = read();
                    return slot && slot->has_value() ? std::optional(Reflect::control_text(*slot)) : std::nullopt;
                },
                {}, std::move(name));
        }

        Accessor out = typed(std::type_identity<double> {});
        if (!type || !type->enumeration || type->names.empty())
            return out;

        const ControlType facts = *type;
        out.facets.set(facts);
        const auto write_number = out.as<double>()->write;
        out.set_codec(
            [read_number = out.as<double>()->read, facts] {
                const auto value = read_number();
                if (!value)
                    return std::string {};
                for (size_t i = 0; i < facts.values.size(); ++i) {
                    if (facts.values[i] == *value)
                        return std::string(facts.names[i]);
                }
                return value_text(*value);
            },
            [write_number, facts](std::string_view source) {
                for (size_t i = 0; i < facts.names.size(); ++i) {
                    if (facts.names[i] == source) {
                        write_number(facts.values[i]);
                        return true;
                    }
                }
                double number {};
                Reflect::TextError reason = Reflect::TextError::Invalid;
                if (!Reflect::TextCodec<double>::decode(source, number, reason))
                    return false;
                write_number(number);
                return true;
            });
        return out;
    }

    template <typename Struct, typename Host, typename Project>
    void add_slots(AccessorTree& tree, const std::shared_ptr<HostSnapshot<Host>>& snapshot, const Project& project)
    {
        std::apply(
            [&](const auto&... entry) {
                (
                    [&](const auto& described) {
                        constexpr auto pointer = std::remove_cvref_t<decltype(described)>::pointer;
                        using Value = std::remove_cvref_t<decltype(std::declval<Struct&>().*pointer)>;
                        using Controls = typename Host::Controls;
                        const auto deeper = [project](Controls& controls) -> Value& { return project(controls).*pointer; };
                        std::string name(described.name);

                        if constexpr (IsControlSnapshot<Value>::value) {
                            tree.add(host_slot<typename IsControlSnapshot<Value>::value_type>(snapshot, deeper, std::move(name)))
                                .key
                                = FacetMember<pointer>::id();
                        } else if constexpr (NumericControlSlot<Value>) {
                            tree.add(untyped_slot<Value>(
                                        [snapshot, deeper]() -> std::optional<Value> {
                                            std::optional<Value> out;
                                            snapshot->with([&](Controls& controls) { out = deeper(controls); });
                                            return out;
                                        },
                                        [snapshot, deeper](const Value& slot) {
                                            if (const auto held = snapshot->host.lock()) {
                                                Controls incoming;
                                                deeper(incoming) = slot;
                                                held->set(incoming);
                                            }
                                        },
                                        std::move(name)))
                                .key
                                = FacetMember<pointer>::id();
                        } else if constexpr (Reflect::Described<Value>) {
                            AccessorTree nested { .name = std::move(name), .key = FacetMember<pointer>::id() };
                            add_slots<Value>(nested, snapshot, deeper);
                            tree.trees.push_back(std::move(nested));
                        } else {
                            tree.add(host_slot<Value>(snapshot, deeper, std::move(name))).key = FacetMember<pointer>::id();
                        }
                    }(entry),
                    ...);
            },
            Reflect::Generated::Description<Struct>::members());
    }

} // namespace detail

/**
 * @brief One member of a host's controls.
 *
 * Reads get() and writes a struct with only this member set, as control_reader
 * and control_writer do. A ControlSnapshot member carries its type. A numeric
 * slot is given the type to use, and reads nothing while it holds another
 * width. Naming the slot type itself, such as Control, reaches the whole slot,
 * so a node or network source can be assigned; a value type never overwrites a
 * bound source.
 *
 * @tparam Member Pointer to a member of Host::Controls.
 * @tparam T Value type, required unless the member is a ControlSnapshot.
 */
template <auto Member, typename T = void, ControlHost Host>
[[nodiscard]] Accessor control(const std::shared_ptr<Host>& host)
{
    using Controls = typename Host::Controls;
    using Slot = std::remove_cvref_t<decltype(std::declval<Controls&>().*Member)>;
    using V = typename detail::SlotValueType<Slot, T>::type;

    Accessor out = detail::host_slot<V>(
        detail::snapshot_of(host), [](Controls& controls) -> Slot& { return controls.*Member; },
        std::string(Reflect::member_name<Member, Controls>()));
    out.key = FacetMember<Member>::id();
    return out;
}

/**
 * @brief Every member of a host's controls, a described member struct as a tree of its own.
 *
 * The accessors share one snapshot of the host, so after AccessorTree::refresh()
 * all of them read from a single get().
 * A numeric slot is typed by what it holds now: bool, number, enum (a double
 * with a ControlType in its facets, written as text by enumerator name) or a
 * vector. An empty slot, or one holding a box, is read only text.
 */
template <ControlHost Host>
[[nodiscard]] AccessorTree controls(const std::shared_ptr<Host>& host)
{
    using Controls = typename Host::Controls;
    AccessorTree tree { .name = std::string(Reflect::short_type_name<Controls>()) };
    if (!host)
        return tree;

    const auto snapshot = detail::snapshot_of(host);
    detail::add_slots<Controls>(tree, snapshot, [](Controls& all) -> Controls& { return all; });
    tree.sources.push_back({ .refresh = [snapshot] { snapshot->take(); },
        .release = [snapshot] { snapshot->held.reset(); } });
    return tree;
}

/**
 * @brief Every slot of a control store, under the names the store gives them.
 */
template <NumericControlSlot Slot>
[[nodiscard]] AccessorTree stored(const std::shared_ptr<ControlValueStore<Slot>>& store, std::string name)
{
    AccessorTree tree { .name = std::move(name) };
    if (!store)
        return tree;

    const std::weak_ptr<ControlValueStore<Slot>> weak = store;
    store->for_each([&](std::string_view slot_name, const Slot&) {
        const std::string held_name(slot_name);
        tree.add(detail::untyped_slot<Slot>(
            [weak, held_name]() -> std::optional<Slot> {
                const auto held = weak.lock();
                const Slot* slot = held ? held->find(held_name) : nullptr;
                return slot ? std::optional<Slot>(*slot) : std::nullopt;
            },
            [weak, held_name](const Slot& value) {
                if (const auto held = weak.lock())
                    held->set_named(held_name, value);
            },
            held_name));
    });
    return tree;
}

/**
 * @brief The configs an operation supports, a tree for each described one.
 *
 * Reads config<C>() and writes a copy with one member changed through
 * set_config.
 *
 * @tparam Op A class with `using supports = Supports<...>`.
 */
template <typename Op>
    requires requires { typename Op::supports; }
[[nodiscard]] AccessorTree config(const std::shared_ptr<Op>& operation)
{
    AccessorTree tree { .name = std::string(Reflect::short_type_name<Op>()) };
    if (!operation)
        return tree;

    const std::weak_ptr<Op> weak = operation;
    Op::supports::each([&]<typename C>() {
        if constexpr (Reflect::Described<C>) {
            AccessorTree settings { .name = std::string(Reflect::short_type_name<C>()) };
            std::apply(
                [&](const auto&... entry) {
                    (
                        [&](const auto& described) {
                            constexpr auto pointer = std::remove_cvref_t<decltype(described)>::pointer;
                            using Held = std::remove_cvref_t<decltype(std::declval<C&>().*pointer)>;
                            if constexpr (std::copy_constructible<Held> && std::is_copy_assignable_v<Held>) {
                                settings.add(detail::held_accessor<Held>(
                                                [weak]() -> std::optional<Held> {
                                                    const auto held = weak.lock();
                                                    return held ? std::optional<Held>(held->template config<C>().*pointer)
                                                                : std::nullopt;
                                                },
                                                [weak](const Held& value) {
                                                    if (const auto held = weak.lock()) {
                                                        C changed = held->template config<C>();
                                                        changed.*pointer = value;
                                                        held->set_config(std::move(changed));
                                                    }
                                                },
                                                std::string(described.name)))
                                    .key
                                    = FacetMember<pointer>::id();
                            }
                        }(entry),
                        ...);
                },
                Reflect::Generated::Description<C>::members());
            tree.trees.push_back(std::move(settings));
        }
    });
    return tree;
}

} // namespace MayaFlux
