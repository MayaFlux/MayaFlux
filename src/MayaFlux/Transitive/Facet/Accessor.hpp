#pragma once

#include "Access.hpp"
#include "ControlSnapshot.hpp"
#include "ControlValue.hpp"
#include "ControlValueStore.hpp"
#include "ControlValueText.hpp"
#include "Facets.hpp"

#include "MayaFlux/Transitive/Reflect/DescribedBinding.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Transitive/Reflect/TextCodec.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

/**
 * @file Accessor.hpp
 * @brief A named, typed read and write of a value, from any source.
 *
 * Nothing here knows about drawing. A view, a document, a saved state or live
 * code reads and writes through the same Accessor. Sources are free functions,
 * so one written elsewhere stands beside these. For control hosts, control
 * stores and operations see AccessorSources.hpp.
 */

namespace MayaFlux {

namespace detail {

    /** TextCodec reaches every enum, but only compiles for one whose enumerators can be listed. */
    template <typename T>
    [[nodiscard]] consteval bool decodable() noexcept
    {
        if constexpr (std::is_enum_v<T>) {
            return Reflect::is_enum_listable<T>;
        } else if constexpr (Reflect::is_optional_v<T>) {
            return decodable<typename T::value_type>();
        } else {
            return Reflect::TextDecodable<T>;
        }
    }

    /** Whether lines_of() reads T: numbers or enumerators, pairs of numbers or ranges of numbers. */
    template <typename T>
    [[nodiscard]] consteval bool listable() noexcept
    {
        if constexpr (ArithmeticRange<T> || Reflect::EnumSequence<T>) {
            return true;
        } else if constexpr (std::ranges::input_range<const T>) {
            using Element = std::ranges::range_value_t<const T>;
            return ArithmeticRange<Element> || requires(const Element& element) {
                requires ArithmeticData<std::remove_cvref_t<decltype(element.first)>>;
                requires ArithmeticData<std::remove_cvref_t<decltype(element.second)>>;
            };
        } else {
            return false;
        }
    }

    template <typename T>
    [[nodiscard]] std::vector<std::vector<double>> lines_of(const T& value)
    {
        std::vector<std::vector<double>> out;
        const auto append = [](std::vector<double>& line, const auto& from) {
            for (const auto element : from)
                line.push_back(static_cast<double>(element));
        };
        if constexpr (ArithmeticRange<T> || Reflect::EnumSequence<T>) {
            append(out.emplace_back(), value);
        } else if constexpr (ArithmeticRange<std::ranges::range_value_t<const T>>) {
            for (const auto& inner : value)
                append(out.emplace_back(), inner);
        } else {
            out.resize(2);
            for (const auto& element : value) {
                out[0].push_back(static_cast<double>(element.first));
                out[1].push_back(static_cast<double>(element.second));
            }
        }
        return out;
    }

} // namespace detail

/**
 * @brief A value as text: a number, `true` or `false`, a string, an enumerator
 *        name, the names of the flags set, or space separated components or
 *        elements of a sequence of numbers or enumerators. Any other type gives
 *        its short type name.
 */
template <typename T>
[[nodiscard]] std::string value_text(const T& value)
{
    if constexpr (std::same_as<T, bool>) {
        return value ? "true" : "false";
    } else if constexpr (std::is_arithmetic_v<T>) {
        return std::format("{}", value);
    } else if constexpr (std::convertible_to<const T&, std::string_view>) {
        return std::string(std::string_view(value));
    } else if constexpr (std::is_enum_v<T>) {
        if constexpr (Reflect::is_enum_listable<T>) {
            if constexpr (Reflect::FlagSet<T>) {
                static constexpr auto choices = Reflect::enum_choices<T>();
                std::string out;
                for (size_t i = 0; i < choices.second; ++i) {
                    if (!has_flag(value, choices.first[i]))
                        continue;
                    if (!out.empty())
                        out += ' ';
                    out += Reflect::enum_to_string(choices.first[i]);
                }
                return out;
            }
            const auto name = Reflect::enum_to_string(value);
            if (!name.empty())
                return std::string(name);
        }
        return std::format("{}", static_cast<long long>(value));
    } else if constexpr (Reflect::EnumStorage<T>) {
        return value_text(static_cast<Reflect::enum_value_t<T>>(value));
    } else if constexpr (Reflect::is_optional_v<T>) {
        return value ? value_text(*value) : std::string {};
    } else if constexpr (GlmVectorType<T>) {
        std::string out;
        for (glm::length_t i = 0; i < value.length(); ++i) {
            if (i)
                out += ' ';
            out += std::format("{}", value[i]);
        }
        return out;
    } else if constexpr (std::ranges::input_range<const T>) {
        using Element = std::ranges::range_value_t<const T>;
        if constexpr (std::is_arithmetic_v<Element> || std::is_enum_v<Element>) {
            std::string out;
            for (const auto element : value) {
                if (!out.empty())
                    out += ' ';
                out += value_text(element);
            }
            return out;
        } else {
            return std::string(Reflect::short_type_name<T>());
        }
    } else {
        return std::string(Reflect::short_type_name<T>());
    }
}

/**
 * @class Accessor
 * @brief One value reached through typed functions, with a name and a key.
 *
 * The type is fixed when made; as() returns the functions only for that type.
 * The key identifies what is reached, FacetMember<&S::m>::id() for a member,
 * and facets carry whatever a consumer of one kind wants to attach. An accessor
 * of an enum whose enumerators can be listed, or of a vector of one, carries
 * its ControlType there.
 */
class Accessor {
public:
    std::string name;
    std::type_index type { typeid(void) };
    const void* key {};
    Facets facets;

    Accessor() = default;

    /** @brief The functions, or null when this is not an accessor of T. */
    template <typename T>
    [[nodiscard]] const Access<T>* as() const noexcept
    {
        return type == std::type_index(typeid(T)) ? static_cast<const Access<T>*>(m_access.get()) : nullptr;
    }

    [[nodiscard]] bool writable() const noexcept { return m_writable; }

    /** @brief The current value as value_text() gives it, empty when there is none to read. */
    [[nodiscard]] std::string text() const { return m_text ? m_text() : std::string {}; }

    /**
     * @brief Decode text and write it.
     * @return False, writing nothing, when read only, when the type cannot be decoded or the text is not it.
     */
    bool parse(std::string_view source) const { return assign(decode(source)); }

    /** @brief Whether text can be decoded into this value and written. */
    [[nodiscard]] bool parsable() const noexcept { return m_writable && static_cast<bool>(m_decode); }

    /** @brief The value the text means, in this accessor's type. Empty when parse() would refuse it. */
    [[nodiscard]] std::any decode(std::string_view source) const
    {
        return parsable() ? m_decode(source) : std::any {};
    }

    /** @brief The current value of a number or an enum as a number, matching ControlType::values. */
    [[nodiscard]] std::optional<double> number() const { return m_number ? m_number() : std::nullopt; }

    /** @brief Whether numbers() reads this value: a sequence of numbers, of pairs of them or of sequences of them, or a vector of an enum. */
    [[nodiscard]] bool listed() const noexcept { return static_cast<bool>(m_numbers); }

    /**
     * @brief The current value of a list as lines of numbers.
     *
     * A sequence of numbers, or a vector of an enum, is one line, a sequence of pairs is a line of firsts
     * and a line of seconds, and a sequence of sequences is a line for each.
     * Nothing when listed() is false or there is nothing to read.
     */
    [[nodiscard]] std::optional<std::vector<std::vector<double>>> numbers() const
    {
        return m_numbers ? m_numbers() : std::nullopt;
    }

    /** @brief A number in this accessor's type. Empty when that type is neither a number nor an enum. */
    [[nodiscard]] std::any from_number(double value) const
    {
        return m_writable && m_from_number ? m_from_number(value) : std::any {};
    }

    /**
     * @brief Which of ControlType::names are chosen, as indices, for a flag enum or a vector of an enum.
     * @return Nothing for any other type, or when there is nothing to read.
     */
    [[nodiscard]] std::optional<std::vector<size_t>> chosen() const
    {
        return m_chosen ? m_chosen() : std::nullopt;
    }

    /**
     * @brief The value choosing these means, in this accessor's type.
     *
     * A vector keeps the order given. Empty for any other type, a read only
     * accessor or an index outside the names.
     */
    [[nodiscard]] std::any from_chosen(std::span<const size_t> indices) const
    {
        return m_writable && m_from_chosen ? m_from_chosen(indices) : std::any {};
    }

    /**
     * @brief Write a value held in this accessor's type, as decode() and from_number() give it.
     * @return False, writing nothing, when read only, empty or of another type.
     */
    bool assign(const std::any& value) const { return m_writable && m_assign && m_assign(value); }

    /** @brief Remove the write. */
    Accessor& read_only()
    {
        if (m_writable && m_strip) {
            m_access = m_strip();
            m_writable = false;
        }
        return *this;
    }

    /**
     * @brief An accessor from its functions.
     * @param read Returns the value or nothing.
     * @param write Takes a value; empty for a read only one.
     * @param name What to call it.
     */
    template <typename T>
    [[nodiscard]] static Accessor make(std::function<std::optional<T>()> read,
        std::function<void(const T&)> write, std::string name)
    {
        Accessor out;
        out.name = std::move(name);
        out.type = typeid(T);
        out.m_writable = static_cast<bool>(write);

        auto access = std::make_shared<Access<T>>(Access<T> { .read = std::move(read), .write = std::move(write) });
        out.m_access = access;

        if (access->read) {
            out.m_text = [read = access->read] {
                const auto value = read();
                return value ? value_text(*value) : std::string {};
            };
        }

        if constexpr ((std::is_arithmetic_v<T> && !std::same_as<T, bool>) || std::is_enum_v<T>) {
            if (access->read) {
                out.m_number = [read = access->read]() -> std::optional<double> {
                    const auto value = read();
                    return value ? std::optional(static_cast<double>(*value)) : std::nullopt;
                };
            }
            out.m_from_number = [](double value) -> std::any {
                if (!std::isfinite(value) && !std::is_floating_point_v<T>)
                    return {};
                return static_cast<T>(value);
            };
        }

        if constexpr (detail::listable<T>()) {
            if (access->read) {
                out.m_numbers = [read = access->read]() -> std::optional<std::vector<std::vector<double>>> {
                    const auto value = read();
                    return value ? std::optional(detail::lines_of(*value)) : std::nullopt;
                };
            }
        }

        if (access->write) {
            if constexpr (std::copy_constructible<T>) {
                out.m_assign = [write = access->write](const std::any& value) {
                    const T* typed = std::any_cast<T>(&value);
                    if (typed)
                        write(*typed);
                    return typed != nullptr;
                };
            }
            if constexpr (detail::decodable<T>() && std::default_initializable<T> && std::copy_constructible<T>) {
                out.m_decode = [](std::string_view source) -> std::any {
                    T value {};
                    Reflect::TextError reason = Reflect::TextError::Invalid;
                    if (!Reflect::TextCodec<T>::decode(source, value, reason))
                        return {};
                    return value;
                };
            }
            out.m_strip = [read = access->read]() -> std::shared_ptr<const void> {
                return std::make_shared<Access<T>>(Access<T> { .read = read, .write = {} });
            };
        }
        if constexpr (std::is_enum_v<T>) {
            if constexpr (Reflect::is_enum_listable<T>) {
                out.facets.set(control_type_of<T>());
                if constexpr (Reflect::FlagSet<T>)
                    out.offer_flags<T>(access->read);
            }
        } else if constexpr (Reflect::EnumSequence<T>) {
            out.facets.set(control_type_of<T>());
            out.offer_sequence<T>(access->read);
        }
        return out;
    }

    /** @brief Replace how text() and decode() read this value, such as for numbers that name something. */
    void set_codec(std::function<std::string()> text, std::function<std::any(std::string_view)> decode)
    {
        m_text = std::move(text);
        m_decode = std::move(decode);
    }

private:
    template <typename T>
    void offer_flags(const std::function<std::optional<T>()>& read)
    {
        static constexpr auto choices = Reflect::enum_choices<T>();

        if (read) {
            m_chosen = [read]() -> std::optional<std::vector<size_t>> {
                const auto value = read();
                if (!value)
                    return std::nullopt;
                std::vector<size_t> indices;
                for (size_t i = 0; i < choices.second; ++i) {
                    if (has_flag(*value, choices.first[i]))
                        indices.push_back(i);
                }
                return indices;
            };
        }
        m_from_chosen = [](std::span<const size_t> indices) -> std::any {
            T bits {};
            for (const size_t index : indices) {
                if (index >= choices.second)
                    return {};
                bits |= choices.first[index];
            }
            return bits;
        };
    }

    template <typename T>
    void offer_sequence(const std::function<std::optional<T>()>& read)
    {
        using E = typename Reflect::SequencedEnum<T>::type;
        static constexpr auto choices = Reflect::enum_choices<E>();

        if (read) {
            m_chosen = [read]() -> std::optional<std::vector<size_t>> {
                const auto value = read();
                if (!value)
                    return std::nullopt;
                std::vector<size_t> indices;
                for (const E element : *value) {
                    for (size_t i = 0; i < choices.second; ++i) {
                        if (choices.first[i] == element) {
                            indices.push_back(i);
                            break;
                        }
                    }
                }
                return indices;
            };
        }
        m_from_chosen = [](std::span<const size_t> indices) -> std::any {
            T value;
            for (const size_t index : indices) {
                if (index >= choices.second)
                    return {};
                value.push_back(choices.first[index]);
            }
            return value;
        };
    }

    std::shared_ptr<const void> m_access;
    std::function<std::shared_ptr<const void>()> m_strip;
    std::function<std::string()> m_text;
    std::function<std::any(std::string_view)> m_decode;
    std::function<std::optional<double>()> m_number;
    std::function<std::optional<std::vector<std::vector<double>>>()> m_numbers;
    std::function<std::any(double)> m_from_number;
    std::function<bool(const std::any&)> m_assign;
    std::function<std::optional<std::vector<size_t>>()> m_chosen;
    std::function<std::any(std::span<const size_t>)> m_from_chosen;
    bool m_writable {};
};

/** @brief Accessor::make. */
template <typename T>
[[nodiscard]] Accessor accessor(std::function<std::optional<T>()> read,
    std::function<void(const T&)> write, std::string name)
{
    return Accessor::make<T>(std::move(read), std::move(write), std::move(name));
}

/**
 * @struct AccessorAction
 * @brief Something to do, beside the values of a tree: a name, a key and a call.
 */
struct AccessorAction {
    std::string name;

    /** @brief FacetMember<&S::method>::id() for a method, otherwise whatever the maker chose. */
    const void* key {};

    std::function<void()> invoke;

    /** @brief Whether it can be done now. Always, when empty. */
    std::function<bool()> enabled;

    Facets facets;

    [[nodiscard]] bool ready() const { return invoke && (!enabled || enabled()); }

    /** @return False, doing nothing, when not ready. */
    bool run() const
    {
        if (!ready())
            return false;
        invoke();
        return true;
    }
};

/**
 * @brief A method of an object that takes nothing, held weakly.
 *
 * Default arguments are not part of a member pointer: for a method that has
 * them, or takes any, fill an AccessorAction with a lambda.
 *
 * @tparam Method Such as `&Earshot::start`.
 */
template <auto Method, typename S>
    requires std::is_member_function_pointer_v<decltype(Method)> && std::invocable<decltype(Method), S&>
[[nodiscard]] AccessorAction action(const std::shared_ptr<S>& object, std::string name)
{
    const std::weak_ptr<S> weak = object;
    return {
        .name = std::move(name),
        .key = FacetMember<Method>::id(),
        .invoke = [weak] {
            if (const auto held = weak.lock())
                std::invoke(Method, *held); },
        .enabled = [weak] { return !weak.expired(); },
    };
}

/**
 * @struct AccessorSource
 * @brief A snapshot several accessors read from, so one read of their owner serves them all.
 */
struct AccessorSource {
    /** @brief Take a snapshot now. Reads answer from it until the next one. */
    std::function<void()> refresh;

    /** @brief Drop the snapshot, so reads go to the owner again. */
    std::function<void()> release;
};

/**
 * @struct AccessorTree
 * @brief Accessors under a name, and further trees of them.
 *
 * A tree of a container or of an optional object has the shape its source had
 * when made. stale() says that shape has changed and remake() makes the tree
 * again; both are empty for a tree whose shape cannot change.
 */
struct AccessorTree {
    std::string name;

    /** @brief For the tree of a member struct, FacetMember<&S::m>::id() of that member. Otherwise null. */
    const void* key {};

    std::vector<Accessor> values;
    std::vector<AccessorTree> trees;

    std::vector<AccessorAction> actions;

    /** @brief Snapshots the accessors here read from. */
    std::vector<AccessorSource> sources;

    std::function<bool()> stale;
    std::function<AccessorTree()> remake;

    /**
     * @brief Take every snapshot here and below.
     *
     * Once called, reads answer from the snapshot until it is called again or
     * release() drops it, so call it where reading starts, such as once a frame.
     */
    void refresh() const
    {
        for (const auto& source : sources) {
            if (source.refresh)
                source.refresh();
        }
        for (const auto& tree : trees)
            tree.refresh();
    }

    /** @brief Drop every snapshot here and below. */
    void release() const
    {
        for (const auto& source : sources) {
            if (source.release)
                source.release();
        }
        for (const auto& tree : trees)
            tree.release();
    }

    /** @return The accessor added. Invalid after the next add. */
    Accessor& add(Accessor value) { return values.emplace_back(std::move(value)); }

    /** @return The action added. Invalid after the next add. */
    AccessorAction& add(AccessorAction value) { return actions.emplace_back(std::move(value)); }

    /** @brief The first action with this key here or below, or null. */
    [[nodiscard]] AccessorAction* find_action(const void* of) noexcept
    {
        for (auto& action : actions) {
            if (action.key == of)
                return &action;
        }
        for (auto& tree : trees) {
            if (auto* found = tree.find_action(of))
                return found;
        }
        return nullptr;
    }

    /**
     * @brief The first tree with this key here or below, or null.
     *
     * Two members of one struct type hold accessors with equal keys. Find the
     * member's tree first, then the accessor inside it.
     */
    [[nodiscard]] AccessorTree* subtree(const void* of) noexcept
    {
        if (!of)
            return nullptr;
        for (auto& tree : trees) {
            if (tree.key == of)
                return &tree;
            if (auto* found = tree.subtree(of))
                return found;
        }
        return nullptr;
    }

    /** @brief The first accessor with this key here or below, or null. */
    [[nodiscard]] Accessor* find(const void* of) noexcept
    {
        for (auto& value : values) {
            if (value.key == of)
                return &value;
        }
        for (auto& tree : trees) {
            if (auto* found = tree.find(of))
                return found;
        }
        return nullptr;
    }
};

/**
 * @brief Finds an object again each time it is wanted, or returns null once it is not there.
 */
template <typename S>
using Locate = std::function<std::shared_ptr<S>()>;

/**
 * @struct Reach
 * @brief How a value is looked at and changed, wherever it is held.
 *
 * Each calls the function given with the value, or not at all once it is not
 * there. A change may be made on the value itself or on a copy written back.
 */
template <typename S>
struct Reach {
    std::function<void(const std::function<void(const S&)>&)> see;

    /** @brief Empty when the value cannot be changed. */
    std::function<void(const std::function<void(S&)>&)> change;
};

namespace detail {

    template <typename S>
    [[nodiscard]] Reach<S> reach_of(Locate<S> locate)
    {
        return {
            .see = [locate](const std::function<void(const S&)>& fn) {
                if (const auto held = locate())
                    fn(*held); },
            .change = [locate](const std::function<void(S&)>& fn) {
                if (const auto held = locate())
                    fn(*held); },
        };
    }

    /** Part of a value, found by @p get, which gives a pointer into it or null. */
    template <typename Inner, bool Writable, typename S, typename Get>
    [[nodiscard]] Reach<Inner> within(const Reach<S>& outer, Get get)
    {
        Reach<Inner> out {
            .see = [outer, get](const std::function<void(const Inner&)>& fn) {
                outer.see([&](const S& value) {
                    if (const Inner* inner = get(value))
                        fn(*inner);
                });
            },
        };
        if constexpr (Writable) {
            if (outer.change) {
                out.change = [outer, get](const std::function<void(Inner&)>& fn) {
                    outer.change([&](S& value) {
                        if (Inner* inner = get(value))
                            fn(*inner);
                    });
                };
            }
        }
        return out;
    }

    /** @brief Whether T is a shared_ptr to a described struct. */
    template <typename T>
    struct DescribedPointee : std::false_type { };

    template <typename T>
        requires Reflect::Described<T>
    struct DescribedPointee<std::shared_ptr<T>> : std::true_type { };

    /** @brief Whether a container of T opens into a tree for each element. */
    template <typename T>
    struct DescribedElement
        : std::bool_constant<Reflect::Described<T> || DescribedPointee<T>::value> { };

    template <typename T>
    concept DescribedSequence = std::ranges::random_access_range<T>
        && DescribedElement<std::ranges::range_value_t<T>>::value;

    /** An element made fresh for a list: one made by default, or a new object of what it points to. */
    template <typename Element>
    [[nodiscard]] Element fresh()
    {
        if constexpr (DescribedPointee<Element>::value) {
            return std::make_shared<typename Element::element_type>();
        } else {
            return Element {};
        }
    }

    /** Whether a list of T can take a fresh element at its end and lose one at any place. */
    template <typename T>
    concept Growable = requires(T& held) {
        held.push_back(fresh<std::ranges::range_value_t<T>>());
        held.erase(held.begin());
        { held.size() } -> std::convertible_to<size_t>;
    } && std::default_initializable<std::ranges::range_value_t<T>>
        && (!DescribedPointee<std::ranges::range_value_t<T>>::value
            || std::default_initializable<typename std::ranges::range_value_t<T>::element_type>);

    template <typename T>
    concept DescribedMap = requires {
        typename T::key_type;
        typename T::mapped_type;
    } && DescribedElement<typename T::mapped_type>::value;

    /** The described type an element of a container is, or points to. */
    template <typename T>
    struct ElementObject {
        using type = T;
    };

    template <typename T>
    struct ElementObject<std::shared_ptr<T>> {
        using type = T;
    };

    template <typename T>
    using element_object_t = typename ElementObject<std::remove_cv_t<T>>::type;

    /** The object behind a shared_ptr found through a reach, as a reach of its own. */
    template <typename Pointer>
    [[nodiscard]] auto pointee_of(const Reach<Pointer>& holder)
    {
        using Object = typename Pointer::element_type;
        return Locate<Object>([holder]() -> std::shared_ptr<Object> {
            std::shared_ptr<Object> out;
            holder.see([&](const Pointer& held) { out = held; });
            return out;
        });
    }

    /** An element of a container: itself, or what it points to. */
    template <typename Element>
    [[nodiscard]] Reach<element_object_t<Element>> opened(Reach<Element> element)
    {
        if constexpr (DescribedPointee<Element>::value) {
            return reach_of<element_object_t<Element>>(pointee_of(element));
        } else {
            return element;
        }
    }

    using Visited = std::vector<const void*>;

    template <typename S>
    [[nodiscard]] AccessorTree tree_of(const Reach<S>& reach, std::string name, Visited visited);

    /** The subtree a member makes: a struct, a pointer to one, or a container or optional of them. */
    template <typename Held>
    [[nodiscard]] AccessorTree branch_of(const Reach<Held>& reach, std::string name, const Visited& visited)
    {
        if constexpr (Reflect::Described<Held>) {
            return tree_of<Held>(reach, std::move(name), visited);

        } else if constexpr (DescribedPointee<Held>::value) {
            using Object = typename Held::element_type;
            const Locate<Object> pointed = pointee_of(reach);
            AccessorTree tree;
            const auto now = pointed();
            const bool seen = now && std::ranges::find(visited, static_cast<const void*>(now.get())) != visited.end();
            if (now && !seen)
                tree = tree_of<Object>(reach_of<Object>(pointed), name, visited);
            tree.name = name;
            tree.stale = [pointed, was = static_cast<const void*>(now.get())] { return pointed().get() != was; };
            tree.remake = [reach, name, visited] { return branch_of<Held>(reach, name, visited); };
            return tree;

        } else if constexpr (DescribedSequence<Held>) {
            using Reference = std::remove_reference_t<std::ranges::range_reference_t<Held>>;
            using Element = std::remove_const_t<Reference>;
            AccessorTree tree { .name = name };
            const auto count_of = [reach] {
                size_t count = 0;
                reach.see([&](const Held& held) { count = std::ranges::size(held); });
                return count;
            };
            const size_t count = count_of();
            for (size_t i = 0; i < count; ++i) {
                auto element = within<Element, !std::is_const_v<Reference>>(reach, [i](auto& held) {
                    return i < std::ranges::size(held) ? &held[i] : nullptr;
                });
                tree.trees.push_back(tree_of(opened(std::move(element)), std::format("[{}]", i), visited));
            }
            if constexpr (!std::is_const_v<Reference> && Growable<Held>) {
                if (reach.change) {
                    tree.actions.push_back(AccessorAction { .name = "add", .invoke = [reach] {
                        reach.change([](Held& held) { held.push_back(fresh<Element>()); });
                    } });
                    for (size_t i = 0; i < count; ++i) {
                        tree.trees[i].actions.push_back(AccessorAction { .name = "remove", .invoke = [reach, i] {
                            reach.change([i](Held& held) {
                                if (i < held.size()) {
                                    held.erase(held.begin() + static_cast<std::ptrdiff_t>(i));
                                }
                            });
                        } });
                    }
                }
            }
            tree.stale = [count_of, count] { return count_of() != count; };
            tree.remake = [reach, name, visited] { return branch_of<Held>(reach, name, visited); };
            return tree;

        } else if constexpr (DescribedMap<Held>) {
            using Key = typename Held::key_type;
            using Mapped = typename Held::mapped_type;
            AccessorTree tree { .name = name };
            std::vector<Key> keys;
            reach.see([&](const Held& held) {
                for (const auto& [key, mapped] : held)
                    keys.push_back(key);
            });
            for (const auto& key : keys) {
                auto element = within<Mapped, true>(reach, [key](auto& held) {
                    const auto found = held.find(key);
                    return found == held.end() ? nullptr : &found->second;
                });
                tree.trees.push_back(tree_of(opened(std::move(element)), value_text(key), visited));
            }
            tree.stale = [reach, keys] {
                bool changed = !keys.empty();
                reach.see([&](const Held& held) {
                    changed = held.size() != keys.size()
                        || std::ranges::any_of(keys, [&](const Key& key) { return held.find(key) == held.end(); });
                });
                return changed;
            };
            tree.remake = [reach, name, visited] { return branch_of<Held>(reach, name, visited); };
            return tree;

        } else {
            using Object = typename Held::value_type;
            const Reach<Object> inside = within<Object, true>(reach, [](auto& held) {
                return held ? &*held : nullptr;
            });
            const auto engaged_now = [inside] {
                bool engaged = false;
                inside.see([&](const Object&) { engaged = true; });
                return engaged;
            };
            const bool engaged = engaged_now();
            AccessorTree tree;
            if (engaged)
                tree = tree_of<Object>(inside, name, visited);
            tree.name = name;
            tree.stale = [engaged_now, engaged] { return engaged_now() != engaged; };
            tree.remake = [reach, name, visited] { return branch_of<Held>(reach, name, visited); };
            return tree;
        }
    }

    /** Whether a member opens into a subtree and is not read as one value. */
    template <typename Held>
    concept Branching = Reflect::Described<Held> || DescribedPointee<Held>::value || DescribedSequence<Held>
        || DescribedMap<Held> || (Reflect::is_optional_v<Held> && requires { requires Reflect::Described<typename Held::value_type>; });

    /** An accessor of what a member of type Held reads as: an EnumByte as its enum. */
    template <typename Held>
    [[nodiscard]] Accessor held_accessor(std::function<std::optional<Held>()> read,
        std::function<void(const Held&)> write, std::string name)
    {
        if constexpr (Reflect::EnumStorage<Held>) {
            using E = Reflect::enum_value_t<Held>;
            std::function<void(const E&)> typed;
            if (write)
                typed = [write = std::move(write)](const E& value) { write(Held(value)); };
            return Accessor::make<E>(
                [read = std::move(read)]() -> std::optional<E> {
                    const auto held = read();
                    return held ? std::optional<E>(static_cast<E>(*held)) : std::nullopt;
                },
                std::move(typed), std::move(name));
        } else {
            return Accessor::make<Held>(std::move(read), std::move(write), std::move(name));
        }
    }

} // namespace detail

namespace detail {

    /** @brief Whether S is a ControlSnapshot, and of what. */
    template <typename S>
    struct IsControlSnapshot : std::false_type { };

    template <typename T>
    struct IsControlSnapshot<ControlSnapshot<T>> : std::true_type {
        using value_type = T;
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

    /**
     * An accessor of a numeric slot whose value type nothing declares, typed by
     * what the slot holds now. Read only without a @p write.
     */
    template <typename Slot>
    [[nodiscard]] Accessor untyped_slot(std::function<std::optional<Slot>()> read,
        std::function<void(const Slot&)> write, std::string name)
    {
        const auto now = read();
        const ControlType* type = now ? now->type() : nullptr;
        const size_t width = now ? now->width() : 0;

        const auto typed = [&]<typename T>(std::type_identity<T>) {
            std::function<void(const T&)> put;
            if (write) {
                put = [read, write](const T& value) {
                    const auto slot = read();
                    if (slot && !bound_to_source(*slot))
                        write(Slot(value));
                };
            }
            return Accessor::make<T>(
                [read]() -> std::optional<T> {
                    const auto slot = read();
                    return slot ? slot_value<T>(*slot) : std::nullopt;
                },
                std::move(put), name);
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
            [facts](std::string_view source) -> std::any {
                for (size_t i = 0; i < facts.names.size(); ++i) {
                    if (facts.names[i] == source)
                        return facts.values[i];
                }
                double number {};
                Reflect::TextError reason = Reflect::TextError::Invalid;
                if (!Reflect::TextCodec<double>::decode(source, number, reason))
                    return {};
                return number;
            });
        return out;
    }

    template <auto Member, Reflect::Described S>
    [[nodiscard]] Accessor member_in(const Reach<S>& reach)
    {
        using Declared = std::remove_reference_t<decltype(std::declval<S&>().*Member)>;
        using Held = std::remove_const_t<Declared>;
        std::string name(Reflect::member_name<Member, S>());

        Accessor out;
        if constexpr (std::copy_constructible<Held>) {
            std::function<void(const Held&)> write;
            if constexpr (!std::is_const_v<Declared> && std::is_copy_assignable_v<Held>) {
                if (reach.change) {
                    write = [change = reach.change](const Held& value) {
                        change([&](S& held) { held.*Member = value; });
                    };
                }
            }
            const auto read = [see = reach.see]() -> std::optional<Held> {
                std::optional<Held> result;
                see([&](const S& held) { result.emplace(held.*Member); });
                return result;
            };
            if constexpr (NumericControlSlot<Held>) {
                if (write) {
                    write = [change = reach.change](const Held& value) {
                        change([&](S& held) { (held.*Member).assign(value); });
                    };
                }
                out = untyped_slot<Held>(
                    [read] {
                        auto slot = read();
                        if (slot) {
                            slot->refresh();
                        }
                        return slot;
                    },
                    std::move(write), std::move(name));
            } else {
                out = held_accessor<Held>(read, std::move(write), std::move(name));
            }
        } else {
            out.name = std::move(name);
            out.type = typeid(Held);
        }
        out.key = FacetMember<Member>::id();
        return out;
    }

} // namespace detail

/**
 * @brief A data member of a described struct found through @p locate.
 *
 * A std::optional member reads as an optional of an optional, an EnumByte as its
 * enum. A const member, or one that cannot be assigned, is read only, and one
 * that cannot be copied has a name and no value.
 *
 * @tparam Member Pointer to the member, such as `&PitchAnalyzerConfig::refine`.
 */
template <auto Member, Reflect::Described S>
[[nodiscard]] Accessor member_at(const Locate<S>& locate)
{
    return detail::member_in<Member, S>(detail::reach_of<S>(locate));
}

/** @brief A data member of a described struct, held weakly: once it is gone nothing is read or written. */
template <auto Member, Reflect::Described S>
[[nodiscard]] Accessor member(const std::shared_ptr<S>& object)
{
    return member_at<Member, S>([weak = std::weak_ptr<S>(object)] { return weak.lock(); });
}

namespace detail {

    template <typename S>
    [[nodiscard]] AccessorTree tree_of(const Reach<S>& reach, std::string name, Visited visited)
    {
        AccessorTree tree { .name = std::move(name) };
        const void* at = nullptr;
        reach.see([&](const S& value) { at = &value; });
        if (!at)
            return tree;
        visited.push_back(at);

        std::apply(
            [&](const auto&... entry) {
                (
                    [&](const auto& described) {
                        constexpr auto pointer = std::remove_cvref_t<decltype(described)>::pointer;
                        using Declared = std::remove_reference_t<decltype(std::declval<S&>().*pointer)>;
                        using Held = std::remove_cv_t<Declared>;
                        if constexpr (Branching<Held>) {
                            const Reach<Held> inner = within<Held, !std::is_const_v<Declared>>(
                                reach, [pointer](auto& value) { return &(value.*pointer); });
                            auto branch = branch_of<Held>(inner, std::string(described.name), visited);
                            branch.key = FacetMember<pointer>::id();
                            tree.trees.push_back(std::move(branch));
                        } else {
                            tree.add(member_in<pointer, S>(reach));
                        }
                    }(entry),
                    ...);
            },
            Reflect::Generated::Description<S>::members());
        return tree;
    }

} // namespace detail

/**
 * @brief Every member of a described struct.
 *
 * A member that is a described struct, a pointer to one, or a sequence, map or
 * optional of them becomes a tree of its own, elements named by index or key.
 * No member is left out. The object is held weakly, and everything below it is
 * found again through it, so a container that grows or reallocates stays safe.
 */
template <Reflect::Described S>
[[nodiscard]] AccessorTree members(const std::shared_ptr<S>& object)
{
    const std::weak_ptr<S> weak = object;
    return detail::tree_of<S>(detail::reach_of<S>([weak] { return weak.lock(); }),
        std::string(Reflect::short_type_name<S>()), {});
}

/**
 * @brief Every member of a described struct found through @p locate each time.
 *
 * As members() of a shared_ptr, for whoever decides how long the object lives: a
 * locator holding it keeps it for as long as the tree.
 */
template <Reflect::Described S>
[[nodiscard]] AccessorTree members_at(const Locate<S>& locate)
{
    return detail::tree_of<S>(detail::reach_of<S>(locate), std::string(Reflect::short_type_name<S>()), {});
}

/**
 * @brief Every member of a described value reached by a read and a write.
 *
 * For a value that has no address of its own to hold: each read takes a copy,
 * and each change writes a whole copy back with one thing different.
 */
template <Reflect::Described S>
    requires std::copy_constructible<S>
[[nodiscard]] AccessorTree members(Access<S> access, std::string name)
{
    Reach<S> reach {
        .see = [read = access.read](const std::function<void(const S&)>& fn) {
            if (!read)
                return;
            if (const auto value = read())
                fn(*value);
        },
    };
    if (access.read && access.write) {
        reach.change = [read = access.read, write = access.write](const std::function<void(S&)>& fn) {
            if (auto value = read()) {
                fn(*value);
                write(*value);
            }
        };
    }
    return detail::tree_of<S>(reach, std::move(name), {});
}

/**
 * @brief The entry a Facet key addresses in a bag, which may not be there yet.
 *
 * The bag is held weakly. The key is the Facet's own identity.
 */
template <typename T>
[[nodiscard]] Accessor facet(const std::shared_ptr<Facets>& bag, const Facet<T>& key, std::string name)
{
    const std::weak_ptr<Facets> weak = bag;
    Accessor out = Accessor::make<T>(
        [weak, key]() -> std::optional<T> {
            const auto held = weak.lock();
            if (!held || !held->has(key))
                return std::nullopt;
            if constexpr (requires { { held->get(key) } -> std::convertible_to<const T*>; }) {
                return *held->get(key);
            } else {
                return held->get(key);
            }
        },
        [weak, key](const T& value) {
            if (const auto held = weak.lock())
                held->set(key, value);
        },
        std::move(name));
    out.key = key.id();
    return out;
}

} // namespace MayaFlux
