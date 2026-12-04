#pragma once

#include <any>
#include <cmath>
#include "Access.hpp"
#include "ControlValue.hpp"
#include "Facets.hpp"

#include "MayaFlux/Transitive/Reflect/DescribedBinding.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Transitive/Reflect/TextCodec.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

#include <typeindex>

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

    /** @brief Whether T is a std::optional. */
    template <typename T>
    struct IsOptional : std::false_type { };

    template <typename T>
    struct IsOptional<std::optional<T>> : std::true_type { };

    /** TextCodec reaches every enum, but only compiles for one whose enumerators can be listed. */
    template <typename T>
    [[nodiscard]] consteval bool decodable() noexcept
    {
        if constexpr (std::is_enum_v<T>) {
            return Reflect::is_enum_listable<T>;
        } else if constexpr (IsOptional<T>::value) {
            return decodable<typename T::value_type>();
        } else {
            return Reflect::TextDecodable<T>;
        }
    }

} // namespace detail

/**
 * @brief A value as text: a number, `true` or `false`, a string, an enumerator
 *        name, or space separated components or elements of a sequence of
 *        numbers. Any other type gives its short type name.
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
            const auto name = Reflect::enum_to_string(value);
            if (!name.empty())
                return std::string(name);
        }
        return std::format("{}", static_cast<long long>(value));
    } else if constexpr (Reflect::EnumStorage<T>) {
        return value_text(static_cast<Reflect::enum_value_t<T>>(value));
    } else if constexpr (detail::IsOptional<T>::value) {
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
        if constexpr (std::is_arithmetic_v<std::ranges::range_value_t<const T>>) {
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
 * of an enum whose enumerators can be listed carries its ControlType there.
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

    /** @brief A number in this accessor's type. Empty when that type is neither a number nor an enum. */
    [[nodiscard]] std::any from_number(double value) const
    {
        return m_writable && m_from_number ? m_from_number(value) : std::any {};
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
            if constexpr (Reflect::is_enum_listable<T>)
                out.facets.set(control_type_of<T>());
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
    std::shared_ptr<const void> m_access;
    std::function<std::shared_ptr<const void>()> m_strip;
    std::function<std::string()> m_text;
    std::function<std::any(std::string_view)> m_decode;
    std::function<std::optional<double>()> m_number;
    std::function<std::any(double)> m_from_number;
    std::function<bool(const std::any&)> m_assign;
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

namespace detail {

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

    /** The object an element of a container is, or points to. */
    template <typename Owner, typename Element>
    [[nodiscard]] auto element_object(const std::shared_ptr<Owner>& owner, Element& element)
    {
        if constexpr (DescribedPointee<std::remove_cv_t<Element>>::value) {
            return element;
        } else {
            return std::shared_ptr<Element>(owner, &element);
        }
    }

    using Visited = std::vector<const void*>;

    template <typename S>
    [[nodiscard]] AccessorTree tree_of(const Locate<S>& locate, std::string name, Visited visited);

    /** The subtree a member makes: a struct, a pointer to one, or a container or optional of them. */
    template <typename Held>
    [[nodiscard]] AccessorTree branch_of(const Locate<Held>& locate, std::string name, const Visited& visited)
    {
        if constexpr (Reflect::Described<Held>) {
            return tree_of<Held>(locate, std::move(name), visited);

        } else if constexpr (DescribedPointee<Held>::value) {
            using Object = typename Held::element_type;
            const auto pointed = [locate]() -> std::shared_ptr<Object> {
                const auto holder = locate();
                return holder ? *holder : nullptr;
            };
            AccessorTree tree;
            const auto now = pointed();
            const bool seen = now && std::ranges::find(visited, static_cast<const void*>(now.get())) != visited.end();
            if (now && !seen)
                tree = tree_of<Object>(pointed, name, visited);
            tree.name = name;
            tree.stale = [pointed, was = static_cast<const void*>(now.get())] { return pointed().get() != was; };
            tree.remake = [locate, name, visited] { return branch_of<Held>(locate, name, visited); };
            return tree;

        } else if constexpr (DescribedSequence<Held>) {
            using Element = std::remove_reference_t<std::ranges::range_reference_t<Held>>;
            using Object = element_object_t<Element>;
            AccessorTree tree { .name = name };
            const auto holder = locate();
            const size_t count = holder ? std::ranges::size(*holder) : 0;
            for (size_t i = 0; i < count; ++i) {
                const Locate<Object> element = [locate, i]() -> std::shared_ptr<Object> {
                    const auto held = locate();
                    if (!held || i >= std::ranges::size(*held))
                        return nullptr;
                    return element_object(held, (*held)[i]);
                };
                tree.trees.push_back(tree_of<Object>(element, std::format("[{}]", i), visited));
            }
            tree.stale = [locate, count] {
                const auto held = locate();
                return (held ? std::ranges::size(*held) : 0) != count;
            };
            tree.remake = [locate, name, visited] { return branch_of<Held>(locate, name, visited); };
            return tree;

        } else if constexpr (DescribedMap<Held>) {
            using Key = typename Held::key_type;
            using Mapped = typename Held::mapped_type;
            using Object = element_object_t<Mapped>;
            AccessorTree tree { .name = name };
            std::vector<Key> keys;
            if (const auto held = locate()) {
                for (const auto& [key, mapped] : *held)
                    keys.push_back(key);
            }
            for (const auto& key : keys) {
                const Locate<Object> element = [locate, key]() -> std::shared_ptr<Object> {
                    const auto held = locate();
                    if (!held)
                        return nullptr;
                    const auto found = held->find(key);
                    return found == held->end() ? nullptr : element_object(held, found->second);
                };
                tree.trees.push_back(tree_of<Object>(element, value_text(key), visited));
            }
            tree.stale = [locate, keys] {
                const auto held = locate();
                if (!held)
                    return !keys.empty();
                return held->size() != keys.size()
                    || std::ranges::any_of(keys, [&](const Key& key) { return held->find(key) == held->end(); });
            };
            tree.remake = [locate, name, visited] { return branch_of<Held>(locate, name, visited); };
            return tree;

        } else {
            using Object = typename Held::value_type;
            const Locate<Object> inside = [locate]() -> std::shared_ptr<Object> {
                const auto held = locate();
                return held && *held ? std::shared_ptr<Object>(held, &**held) : nullptr;
            };
            const bool engaged = inside() != nullptr;
            AccessorTree tree;
            if (engaged)
                tree = tree_of<Object>(inside, name, visited);
            tree.name = name;
            tree.stale = [inside, engaged] { return (inside() != nullptr) != engaged; };
            tree.remake = [locate, name, visited] { return branch_of<Held>(locate, name, visited); };
            return tree;
        }
    }

    /** Whether a member opens into a subtree and is not read as one value. */
    template <typename Held>
    concept Branching = Reflect::Described<Held> || DescribedPointee<Held>::value || DescribedSequence<Held>
        || DescribedMap<Held> || (IsOptional<Held>::value && requires { requires Reflect::Described<typename Held::value_type>; });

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
    using Declared = std::remove_reference_t<decltype(std::declval<S&>().*Member)>;
    using Held = std::remove_const_t<Declared>;
    std::string name(Reflect::member_name<Member, S>());

    Accessor out;
    if constexpr (std::copy_constructible<Held>) {
        std::function<void(const Held&)> write;
        if constexpr (!std::is_const_v<Declared> && std::is_copy_assignable_v<Held>) {
            write = [locate](const Held& value) {
                if (const auto held = locate())
                    (*held).*Member = value;
            };
        }
        out = detail::held_accessor<Held>(
            [locate]() -> std::optional<Held> {
                const auto held = locate();
                return held ? std::optional<Held>((*held).*Member) : std::nullopt;
            },
            std::move(write), std::move(name));
    } else {
        out.name = std::move(name);
        out.type = typeid(Held);
    }
    out.key = FacetMember<Member>::id();
    return out;
}

/** @brief A data member of a described struct, held weakly: once it is gone nothing is read or written. */
template <auto Member, Reflect::Described S>
[[nodiscard]] Accessor member(const std::shared_ptr<S>& object)
{
    return member_at<Member, S>([weak = std::weak_ptr<S>(object)] { return weak.lock(); });
}

namespace detail {

    template <typename S>
    [[nodiscard]] AccessorTree tree_of(const Locate<S>& locate, std::string name, Visited visited)
    {
        AccessorTree tree { .name = std::move(name) };
        const auto now = locate();
        if (!now)
            return tree;
        visited.push_back(now.get());

        std::apply(
            [&](const auto&... entry) {
                (
                    [&](const auto& described) {
                        constexpr auto pointer = std::remove_cvref_t<decltype(described)>::pointer;
                        using Held = std::remove_cvref_t<decltype(std::declval<S&>().*pointer)>;
                        if constexpr (Branching<Held>) {
                            const Locate<Held> inner = [locate]() -> std::shared_ptr<Held> {
                                const auto held = locate();
                                if (!held)
                                    return nullptr;
                                auto* member_of = &((*held).*pointer);
                                return std::shared_ptr<Held>(held, const_cast<Held*>(member_of));
                            };
                            auto branch = branch_of<Held>(inner, std::string(described.name), visited);
                            branch.key = FacetMember<pointer>::id();
                            tree.trees.push_back(std::move(branch));
                        } else {
                            tree.add(member_at<pointer, S>(locate));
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
    return detail::tree_of<S>([weak = std::weak_ptr<S>(object)] { return weak.lock(); },
        std::string(Reflect::short_type_name<S>()), {});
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
