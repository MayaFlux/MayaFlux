#pragma once

#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Transitive/Facet/Accessor.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

#if (defined(MAYAFLUX_COMPILER_CLANG) || defined(MAYAFLUX_COMPILER_GCC)) && !defined(MAYAFLUX_PLATFORM_WINDOWS)
#include <cxxabi.h>
#endif

/**
 * @file Rows.hpp
 * @brief Values and actions of a tree on an object held weakly.
 */

namespace MayaFlux::Portal::Forma::internal {

/** @brief What a row holds for a read that gives a V: V, or what an optional V holds. */
template <typename V>
struct RowValue {
    using type = V;
};

template <typename V>
struct RowValue<std::optional<V>> {
    using type = V;
};

/**
 * @brief A row for an object that is a @p T, read from it each time. Nothing for another object.
 * @param read Given a T&. It may return an optional, empty when there is nothing to show now.
 * @return Whether there is a row.
 */
template <typename T, typename Base, typename Read>
bool add_row(AccessorTree& tree, const std::shared_ptr<Base>& object, std::string name, Read read)
{
    const auto typed = std::dynamic_pointer_cast<T>(object);
    if (!typed)
        return false;
    using Value = typename RowValue<std::remove_cvref_t<std::invoke_result_t<Read&, T&>>>::type;
    tree.add(accessor<Value>(
        [weak = std::weak_ptr<T>(typed), read = std::move(read)]() -> std::optional<Value> {
            const auto held = weak.lock();
            return held ? std::optional<Value>(read(*held)) : std::nullopt;
        },
        {}, std::move(name)));
    return true;
}

/** @brief @p type, with a number from the second of a type on. */
inline std::string numbered(std::map<std::string, size_t>& seen, const std::string& type)
{
    const size_t number = ++seen[type];
    return number == 1 ? type : std::format("{} ({})", type, number);
}

/** @brief The name of a type without its namespaces and arguments, as Reflect::short_dynamic_type_name() has that of an object. */
inline std::string name_of(const std::type_index& type)
{
    std::string full = type.name();
#if (defined(MAYAFLUX_COMPILER_CLANG) || defined(MAYAFLUX_COMPILER_GCC)) && !defined(MAYAFLUX_PLATFORM_WINDOWS)
    int status {};
    if (char* readable = abi::__cxa_demangle(type.name(), nullptr, nullptr, &status)) {
        full = readable;
        std::free(readable);
    }
#endif
    const auto name = Reflect::unqualified(std::string_view(full).substr(0, full.find('<')));
    return std::string(name.substr(name.rfind(' ') + 1));
}

/**
 * @brief One state read once a frame for all the rows of a tree.
 *
 * Give follow() to the tree, and the rows a copy of the shared pointer.
 */
template <typename State>
class Snapshot {
public:
    explicit Snapshot(std::function<std::optional<State>()> read)
        : m_read(std::move(read))
    {
    }

    /** @brief The state of this frame, or one read now where no view refreshes the tree. */
    [[nodiscard]] std::optional<State> now() const { return m_held ? m_held : m_read(); }

    static void follow(AccessorTree& tree, const std::shared_ptr<Snapshot>& snapshot)
    {
        tree.sources.push_back({ .refresh = [snapshot] { snapshot->m_held = snapshot->m_read(); },
            .release = [snapshot] { snapshot->m_held.reset(); } });
    }

private:
    std::function<std::optional<State>()> m_read;
    std::optional<State> m_held;
};

/** @brief A row of what @p say makes of a state. Empty once there is none. */
template <typename State, typename Say>
void add_said(AccessorTree& tree, const std::shared_ptr<Snapshot<State>>& snapshot, std::string name, Say say)
{
    using Value = std::remove_cvref_t<std::invoke_result_t<Say&, const State&>>;
    tree.add(accessor<Value>(
        [snapshot, say]() -> std::optional<Value> {
            const auto now = snapshot->now();
            return now ? std::optional<Value>(say(*now)) : std::nullopt;
        },
        {}, std::move(name)));
}

/** @brief A value as it was each time a view looked and it had moved on. The newest 256. */
class Seen {
public:
    /** @param at What says whether it moved on, such as a count of steps. */
    const std::vector<double>& note(uint64_t at, double value)
    {
        if (m_values.empty() || at != m_at) {
            m_at = at;
            if (m_values.size() == k_kept)
                m_values.erase(m_values.begin());
            m_values.push_back(value);
        }
        return m_values;
    }

private:
    static constexpr size_t k_kept = 256;

    uint64_t m_at {};
    std::vector<double> m_values;
};

/** @brief What opens a window on something, while it is there. */
template <typename Source>
AccessorAction opening(const std::shared_ptr<Source>& source)
{
    const std::weak_ptr<Source> weak = source;
    return {
        .name = "open",
        .invoke = [weak] {
            if (const auto held = weak.lock())
                inspect(held); },
        .enabled = [weak] { return !weak.expired(); },
    };
}

} // namespace MayaFlux::Portal::Forma::internal
