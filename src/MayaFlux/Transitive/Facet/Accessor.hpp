#pragma once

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

/** @brief The two functions of an accessor of T. */
template <typename T>
struct Access {
    /** @brief The value, or nothing when there is none to read. */
    std::function<std::optional<T>()> read;

    /** @brief Take a value. Empty when read only. */
    std::function<void(const T&)> write;
};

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
 *        name, or space separated components. Any other type gives its short
 *        type name.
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
 * and facets carry whatever a consumer of one kind wants to attach.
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
    bool parse(std::string_view source) const { return m_writable && m_parse && m_parse(source); }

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

        if (access->write) {
            if constexpr (detail::decodable<T>() && std::default_initializable<T>) {
                out.m_parse = [write = access->write](std::string_view source) {
                    T value {};
                    Reflect::TextError reason = Reflect::TextError::Invalid;
                    if (!Reflect::TextCodec<T>::decode(source, value, reason))
                        return false;
                    write(value);
                    return true;
                };
            }
            out.m_strip = [read = access->read]() -> std::shared_ptr<const void> {
                return std::make_shared<Access<T>>(Access<T> { .read = read, .write = {} });
            };
        }
        return out;
    }

    /** @brief Replace how text() and parse() read this value, such as for numbers that name something. */
    void set_codec(std::function<std::string()> text, std::function<bool(std::string_view)> parse)
    {
        m_text = std::move(text);
        m_parse = std::move(parse);
    }

private:
    std::shared_ptr<const void> m_access;
    std::function<std::shared_ptr<const void>()> m_strip;
    std::function<std::string()> m_text;
    std::function<bool(std::string_view)> m_parse;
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
 * @struct AccessorTree
 * @brief Accessors under a name, and further trees of them.
 */
struct AccessorTree {
    std::string name;

    /** @brief For the tree of a member struct, FacetMember<&S::m>::id() of that member. Otherwise null. */
    const void* key {};

    std::vector<Accessor> values;
    std::vector<AccessorTree> trees;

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

namespace detail {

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
 * @brief A data member of a described struct.
 *
 * The object is held weakly: once it is gone nothing is read or written. A
 * std::optional member reads as an optional of an optional, an EnumByte as its
 * enum. A const member, or one that cannot be assigned, is read only, and one
 * that cannot be copied has a name and no value.
 *
 * @tparam Member Pointer to the member, such as `&PitchAnalyzerConfig::refine`.
 */
template <auto Member, Reflect::Described S>
[[nodiscard]] Accessor member(const std::shared_ptr<S>& object)
{
    using Declared = std::remove_reference_t<decltype(std::declval<S&>().*Member)>;
    using Held = std::remove_const_t<Declared>;
    std::string name(Reflect::member_name<Member, S>());

    Accessor out;
    if constexpr (std::copy_constructible<Held>) {
        const std::weak_ptr<S> weak = object;
        std::function<void(const Held&)> write;
        if constexpr (!std::is_const_v<Declared> && std::is_copy_assignable_v<Held>) {
            write = [weak](const Held& value) {
                if (const auto held = weak.lock())
                    (*held).*Member = value;
            };
        }
        out = detail::held_accessor<Held>(
            [weak]() -> std::optional<Held> {
                const auto held = weak.lock();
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

/**
 * @brief Every member of a described struct, a described member struct as a tree of its own.
 *
 * No member is left out. The object is held weakly, as by member().
 */
template <Reflect::Described S>
[[nodiscard]] AccessorTree members(const std::shared_ptr<S>& object)
{
    AccessorTree tree { .name = std::string(Reflect::short_type_name<S>()) };
    if (!object)
        return tree;

    std::apply(
        [&](const auto&... entry) {
            (
                [&](const auto& described) {
                    constexpr auto pointer = std::remove_cvref_t<decltype(described)>::pointer;
                    using Held = std::remove_cvref_t<decltype((*object).*pointer)>;
                    if constexpr (Reflect::Described<Held>) {
                        auto nested = members(std::shared_ptr<Held>(object, &((*object).*pointer)));
                        nested.name = std::string(described.name);
                        nested.key = FacetMember<pointer>::id();
                        tree.trees.push_back(std::move(nested));
                    } else {
                        tree.add(member<pointer>(object));
                    }
                }(entry),
                ...);
        },
        Reflect::Generated::Description<S>::members());
    return tree;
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
