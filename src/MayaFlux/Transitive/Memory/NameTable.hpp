#pragma once

#include "FlatMap.hpp"

namespace MayaFlux::Memory {

/**
 * @class NameTable
 * @brief Values by name, for registries whose names come from outside C++, such as a document.
 *
 * Lookup takes any string view. Iteration is in name order.
 *
 * @tparam V Mapped type.
 */
template <typename V>
class NameTable {
public:
    using Map = FlatMap<std::string, V, std::less<>>;
    using const_iterator = typename Map::const_iterator;

    /** @brief Set the value of a name, replacing any it had. */
    void insert_or_assign(const std::string& name, V value) { m_entries.insert_or_assign(name, std::move(value)); }

    /** @brief Drop a name. False when there was none. */
    bool erase(std::string_view name) { return m_entries.erase(name); }

    [[nodiscard]] bool contains(std::string_view name) const { return m_entries.find(name) != m_entries.end(); }

    /** @brief The value of a name, or null. Invalid after the next insert or erase. */
    [[nodiscard]] const V* find(std::string_view name) const
    {
        const auto found = m_entries.find(name);
        return found == m_entries.end() ? nullptr : &found->second;
    }

    /** @brief Names in sorted order. */
    [[nodiscard]] std::vector<std::string> names() const
    {
        std::vector<std::string> result;
        result.reserve(m_entries.size());
        for (const auto& entry : m_entries) {
            result.push_back(entry.first);
        }
        return result;
    }

    [[nodiscard]] const_iterator begin() const noexcept { return m_entries.begin(); }
    [[nodiscard]] const_iterator end() const noexcept { return m_entries.end(); }

    /** @brief Add another table under a name prefix, as FlatMap::merge_prefixed. */
    bool merge(const NameTable& other, std::string_view prefix, std::string& error, bool replace = false)
    {
        return m_entries.merge_prefixed(other.m_entries, prefix, error, replace);
    }

private:
    Map m_entries;
};

} // namespace MayaFlux::Memory
