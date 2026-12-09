#pragma once

#include "Region.hpp"

namespace MayaFlux::Kakshya {

/**
 * @struct RegionCache
 * @brief Stores cached data for a region, with metadata for cache management.
 */
struct MAYAFLUX_API RegionCache {
    Facets payload; ///< Cached data, one typed entry per container element type
    Region source_region; ///< Region this cache corresponds to
    std::chrono::steady_clock::time_point load_time; ///< When cache was loaded
    size_t access_count = 0; ///< Number of times accessed
    bool is_dirty = false; ///< Whether cache is dirty

    /** @brief Returns the cached entry under @p key, or nullptr when absent. */
    template <typename T>
    [[nodiscard]] const T* get(const Facet<T>& key) const
    {
        return payload.get(key);
    }

    /** @brief Stores a cached entry under @p key, replacing any previous one. */
    template <typename T>
    void set(const Facet<T>& key, std::type_identity_t<T> value)
    {
        payload.set(key, std::move(value));
    }

    /** @brief Whether no entry is cached. */
    [[nodiscard]] bool empty() const
    {
        return payload.empty();
    }

    void mark_accessed()
    {
        access_count++;
    }

    void mark_dirty()
    {
        is_dirty = true;
    }

    std::chrono::duration<double> age() const
    {
        return std::chrono::steady_clock::now() - load_time;
    }
};

/**
 * @brief Key for a cached DataVariant vector, one variant per channel.
 */
MAYAFLUX_API const Facet<std::vector<DataVariant>>& variant_cache();

/**
 * @struct RegionSegment
 * @brief A span inside a region, with values of its own and a cache of what it covers.
 *
 * The segment covers offset_in_region from the start of source_region and
 * segment_size along each axis; covered() gives that span in the container's
 * coordinates. An axis without an offset or a size takes the source region's
 * whole extent. The segment's own values are separate from its source
 * region's, so several segments of one region carry values of their own.
 *
 * The cache holds what the segment covers in its container's element type:
 * variant_cache() for signal containers, tensor_cache() for TensorContainer,
 * composite_cache() for CompositeContainer. A container serves a cached segment
 * from it instead of reading its own data.
 */
struct MAYAFLUX_API RegionSegment {
    Region source_region; ///< Region the segment lies in
    std::vector<uint64_t> offset_in_region; ///< Start of the segment from the start of source_region, per axis
    std::vector<uint64_t> segment_size; ///< Extent of the segment per axis
    RegionCache cache; ///< What the segment covers, in its container's element type
    bool is_cached = false; ///< Whether the cache holds what the segment covers

    /** @brief Returns a typed segment value, or nullptr when absent. */
    template <typename T>
    [[nodiscard]] const T* get(const Facet<T>& key) const
    {
        return m_facets.get(key);
    }

    /** @brief Stores a typed segment value under its Facet key. */
    template <typename T>
    void set(const Facet<T>& key, std::type_identity_t<T> value)
    {
        m_facets.set(key, std::move(value));
    }

    /** @brief Stores a struct under its type identity. */
    template <typename T>
    void set(T value)
    {
        m_facets.set(std::move(value));
    }

    /** @brief Returns the struct stored under its type, or nullptr. */
    template <typename T>
    [[nodiscard]] const T* get() const
    {
        return m_facets.get<T>();
    }

    /** @brief Every value of the segment's own, apart from its source region's. */
    [[nodiscard]] const Facets& values() const noexcept
    {
        return m_facets;
    }

    RegionSegment() = default;

    /**
     * @brief A segment covering the whole of a region.
     * @param region The source region.
     */
    explicit RegionSegment(const Region& region)
        : source_region(region)
        , offset_in_region(region.start_coordinates.size(), 0)
        , segment_size(region.start_coordinates.size())
    {
        for (size_t i = 0; i < segment_size.size(); ++i) {
            segment_size[i] = region.get_span(i);
        }
    }

    /**
     * @brief A segment covering size from offset inside a region.
     * @param region The source region.
     * @param offset Start of the segment from the start of the region, per axis.
     * @param size Extent of the segment per axis.
     */
    RegionSegment(Region region, std::vector<uint64_t> offset, std::vector<uint64_t> size)
        : source_region(std::move(region))
        , offset_in_region(std::move(offset))
        , segment_size(std::move(size))
    {
    }

    /**
     * @brief The span the segment covers, in the container's coordinates.
     *
     * Each axis starts at the source region's start plus the offset and runs for
     * the size; an axis with no offset starts with the source region, and one
     * with no size or a size of 0 ends with it. The span may reach past the
     * source region; lies_inside() says whether it does not.
     */
    [[nodiscard]] Region covered() const
    {
        Region out = source_region;
        for (size_t i = 0; i < out.start_coordinates.size() && i < out.end_coordinates.size(); ++i) {
            if (i < offset_in_region.size()) {
                out.start_coordinates[i] += offset_in_region[i];
            }
            if (i < segment_size.size() && segment_size[i] > 0) {
                out.end_coordinates[i] = out.start_coordinates[i] + segment_size[i] - 1;
            }
        }
        return out;
    }

    /** @brief Whether the span the segment covers lies inside its source region. */
    [[nodiscard]] bool lies_inside() const
    {
        const Region span = covered();
        for (size_t i = 0; i < span.start_coordinates.size() && i < span.end_coordinates.size(); ++i) {
            if (span.start_coordinates[i] > span.end_coordinates[i]
                || span.start_coordinates[i] < source_region.start_coordinates[i]
                || span.end_coordinates[i] > source_region.end_coordinates[i]) {
                return false;
            }
        }
        return true;
    }

    /** @brief The number of elements the segment covers: the product of its sizes. */
    [[nodiscard]] uint64_t get_total_elements() const
    {
        uint64_t total = 1;
        for (auto s : segment_size) {
            total *= s;
        }
        return total;
    }

    /**
     * @brief Whether a position, in the container's coordinates, lies in the span the segment covers.
     * @param pos A position of the same rank as the segment's offsets.
     */
    [[nodiscard]] bool contains_position(const std::vector<uint64_t>& pos) const
    {
        if (pos.size() != offset_in_region.size() || pos.size() > source_region.start_coordinates.size()) {
            return false;
        }
        const Region span = covered();
        for (size_t i = 0; i < pos.size(); ++i) {
            if (pos[i] < span.start_coordinates[i] || pos[i] > span.end_coordinates[i]) {
                return false;
            }
        }
        return true;
    }

    /** @brief Seconds since the cache was filled, or -1 when nothing is cached. */
    [[nodiscard]] double get_cache_age_seconds() const
    {
        if (!is_cached)
            return -1.0;
        return cache.age().count();
    }

    /**
     * @brief Cache what the segment covers as one variant per channel, under variant_cache().
     * @param data The cached data.
     */
    void mark_cached(const std::vector<DataVariant>& data)
    {
        mark_cached(variant_cache(), data);
    }

    /**
     * @brief Cache what the segment covers under a typed key, such as tensor_cache() or composite_cache().
     * @param key Key naming the cached element type.
     * @param value The cached data.
     */
    template <typename T>
    void mark_cached(const Facet<T>& key, std::type_identity_t<T> value)
    {
        cache.set(key, std::move(value));
        cache.source_region = source_region;
        is_cached = true;
        cache.load_time = std::chrono::steady_clock::now();
        cache.is_dirty = false;
    }

    /** @brief Drop everything cached. */
    void clear_cache()
    {
        cache.payload.clear();
        is_cached = false;
    }

private:
    Facets m_facets;
};

} // namespace MayaFlux::Kakshya
