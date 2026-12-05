#pragma once

#include "RegionSegment.hpp"

namespace MayaFlux::Kakshya {

/**
 * @struct OrganizedRegion
 * @brief A structured audio region with metadata and transition information
 *
 * Represents a higher-level organization of audio segments with associated
 * metadata, enabling complex non-linear audio arrangements and transitions.
 */
struct MAYAFLUX_API OrganizedRegion {
    std::string group_name; ///< Name of the region group
    size_t region_index {}; ///< Index within the group
    std::vector<RegionSegment> segments; ///< Audio segments in this region

    /** @brief Returns a typed value, or nullptr when absent. */
    template <typename T>
    [[nodiscard]] const T* get(const Facet<T>& key) const
    {
        return m_facets.get(key);
    }

    /** @brief Stores a typed value under its Facet key. */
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

    /** @brief Copies typed attributes from a Region or RegionGroup; source values win. */
    template <typename Source>
    void merge(const Source& source)
    {
        m_facets.merge(source.m_facets);
    }

    RegionTransition transition_type = RegionTransition::IMMEDIATE; ///< Transition to next region
    double transition_duration_ms = 0.0; ///< Duration of transition in milliseconds
    RegionSelectionPattern selection_pattern = RegionSelectionPattern::SEQUENTIAL;

    RegionState state = RegionState::IDLE;
    std::vector<uint64_t> current_position; ///< Current read position
    size_t active_segment_index = 0; ///< Currently active segment
    std::vector<size_t> active_segment_indices; ///< Multiple active segments (for overlapping)

    // Playback control
    bool looping_enabled = false;
    std::vector<uint64_t> loop_start; ///< Loop start coordinates
    std::vector<uint64_t> loop_end; ///< Loop end coordinates

    OrganizedRegion() = default;

    OrganizedRegion(std::string name, size_t index)
        : group_name(std::move(name))
        , region_index(index)
    {
    }

    /**
     * @brief Get the total volume (elements) of all segments
     */
    uint64_t get_total_volume() const
    {
        uint64_t total = 0;
        for (const auto& segment : segments) {
            total += segment.get_total_elements();
        }
        return total;
    }

    /**
     * @brief Check if position is within any segment
     */
    bool contains_position(const std::vector<uint64_t>& position) const
    {
        return std::ranges::any_of(segments,
            [&position](const RegionSegment& segment) {
                return segment.contains_position(position);
            });
    }

    /**
     * @brief Get the active segment for current position
     */
    const RegionSegment* get_active_segment() const
    {
        if (active_segment_index < segments.size()) {
            return &segments[active_segment_index];
        }
        return nullptr;
    }

    /**
     * @brief Find segment containing specific position
     */
    std::optional<size_t> find_segment_for_position(const std::vector<uint64_t>& position) const
    {
        for (size_t i = 0; i < segments.size(); ++i) {
            if (segments[i].contains_position(position)) {
                return i;
            }
        }
        return std::nullopt;
    }

private:
    Facets m_facets;
};
}
