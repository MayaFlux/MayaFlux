#pragma once

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"

/**
 * @file Located.hpp
 * @brief Where each named part of a view was put, looked up by whatever names it.
 */

namespace MayaFlux::Portal::Forma {

/**
 * @class Located
 * @brief Boxes by key, in the order they were added.
 *
 * A key is any type that can be compared: a string, an enum, an index. The first
 * box added under a key is the one found. The lookup takes any type the key
 * compares equal to, so a string key is found by a string_view.
 *
 * @code
 * Located<std::string> parts;
 * parts.add("close", box);
 * const auto where = parts.at(std::string_view("close"));
 * @endcode
 */
template <typename Key>
class Located {
public:
    void add(Key key, const Kinesis::AABB2D& box) { m_parts.emplace_back(std::move(key), box); }

    /** @brief The box under a key, or nothing. */
    template <typename Q>
    [[nodiscard]] std::optional<Kinesis::AABB2D> at(const Q& key) const
    {
        const auto found = std::ranges::find_if(m_parts, [&key](const auto& part) { return part.first == key; });
        return found == m_parts.end() ? std::nullopt : std::optional<Kinesis::AABB2D>(found->second);
    }

    /** @brief Forget every part whose key @p drop says yes to. */
    template <typename Pred>
    void erase_if(Pred drop)
    {
        std::erase_if(m_parts, [&drop](const auto& part) { return drop(part.first); });
    }

    void clear() { m_parts.clear(); }

    [[nodiscard]] bool empty() const { return m_parts.empty(); }

private:
    std::vector<std::pair<Key, Kinesis::AABB2D>> m_parts;
};

} // namespace MayaFlux::Portal::Forma
