#pragma once

#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Transitive/Facet/Accessor.hpp"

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
