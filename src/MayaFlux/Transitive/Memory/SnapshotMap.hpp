#pragma once

#include "FlatMap.hpp"
#include "SnapshotCell.hpp"

#include <bit>

namespace MayaFlux::Memory {

/**
 * @class SnapshotMap
 * @brief Lock-free map whose entries are found, added and removed often, from any thread.
 *
 * Keys are spread over many SnapshotCells and a change copies only the entries that share a cell,
 * so its cost stays near that of a few entries while the map holds hundreds. A SnapshotCell of a
 * FlatMap is smaller and suits a map that rarely changes.
 *
 * put() and take() are one step for their key. for_each() and drain() go cell by cell, so they
 * see no single moment of the whole map, in no particular order.
 *
 * A value removed from the map may be copied by a reader that got to it first, and the map frees
 * its own copy on a later change if one was reading.
 *
 * @tparam K     Key type, ordered by <.
 * @tparam V     Copyable value.
 * @tparam Cells Power of two. Each takes 256 bytes, used or not.
 *
 * @code
 * Memory::SnapshotMap<std::string, int> map;
 *
 * map.put("a", 1);
 * if (const auto value = map.find("a")) { use(*value); }
 * map.take("a");
 * @endcode
 */
template <typename K, typename V, size_t Cells = 256, typename Hash = std::hash<K>>
class SnapshotMap {
    static_assert(Cells >= 2 && std::has_single_bit(Cells), "SnapshotMap cell count must be a power of two");

public:
    /** @brief A copy of the value of @p key, or an empty optional. */
    [[nodiscard]] std::optional<V> find(const K& key) const { return find_in(cell(key), key); }

    /** @brief Set the value of @p key. @return The value it replaced, or an empty optional. */
    std::optional<V> put(const K& key, const V& value)
    {
        std::optional<V> replaced;
        cell(key).update([&](Map& map) {
            replaced.reset();
            if (const auto found = map.find(key); found != map.end()) {
                replaced = found->second;
            }
            map.insert_or_assign(key, value);
        });
        return replaced;
    }

    /** @brief Remove @p key. Of several threads taking one key, one gets the value. */
    std::optional<V> take(const K& key) { return take_from(cell(key), key); }

    /** @brief Remove @p key only while @p accept holds for its value, checked in the same step. */
    template <typename Accept>
        requires std::predicate<Accept&, const V&>
    std::optional<V> take(const K& key, Accept accept)
    {
        std::optional<V> taken;
        cell(key).update([&](Map& map) {
            taken.reset();
            const auto found = map.find(key);
            if (found == map.end() || !accept(found->second)) {
                return false;
            }
            taken = found->second;
            map.erase(key);
            return true;
        });
        return taken;
    }

    /** @brief Call @p visit with each key and value. It may change the map, and may or may not see the change. */
    template <typename Visit>
        requires std::invocable<Visit&, const K&, const V&>
    void for_each(Visit visit) const
    {
        for (const auto& each : m_cells) {
            if (const auto map = each.read()) {
                for (const auto& [key, value] : *map) {
                    visit(key, value);
                }
            }
        }
    }

    /** @brief Remove everything and call @p visit with each key and value removed. */
    template <typename Visit>
        requires std::invocable<Visit&, const K&, const V&>
    void drain(Visit visit)
    {
        for (auto& each : m_cells) {
            Map removed;
            each.update([&removed](Map& map) {
                removed = std::exchange(map, Map {});
                return !removed.empty();
            });
            for (const auto& [key, value] : removed) {
                visit(key, value);
            }
        }
    }

private:
    using Map = FlatMap<K, V>;

    [[nodiscard]] static size_t index(const K& key)
    {
        const uint64_t mixed = static_cast<uint64_t>(Hash {}(key)) * 0x9E3779B97F4A7C15ULL;
        return static_cast<size_t>(mixed >> (64 - std::countr_zero(Cells)));
    }

    [[nodiscard]] SnapshotCell<Map>& cell(const K& key) { return m_cells[index(key)]; }
    [[nodiscard]] const SnapshotCell<Map>& cell(const K& key) const { return m_cells[index(key)]; }

    std::array<SnapshotCell<Map>, Cells> m_cells;
};

} // namespace MayaFlux::Memory
