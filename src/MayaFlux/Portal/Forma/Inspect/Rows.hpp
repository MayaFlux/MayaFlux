#pragma once

#include "MayaFlux/Transitive/Facet/Accessor.hpp"

/**
 * @file Rows.hpp
 * @brief Values of a tree read from an object held weakly.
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

} // namespace MayaFlux::Portal::Forma::internal
