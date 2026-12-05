#pragma once

#include "Region.hpp"

namespace MayaFlux::Kakshya {

/**
 * @struct RegionGroup
 * @brief Organizes related signal regions into a categorized collection.
 *
 * RegionGroups provide a way to categorize and organize related regions within
 * signal data based on algorithmic or analytical criteria. Each group has a name
 * and can contain multiple Regions, as well as typed group-level values that
 * apply to the entire collection.
 *
 * Common DSP-specific applications include:
 * - Grouping frequency-domain features (e.g., "formants", "resonances", "harmonics")
 * - Categorizing time-domain events (e.g., "transients", "steady_states", "decays")
 * - Organizing analysis results (e.g., "zero_crossings", "spectral_centroids")
 * - Defining processing boundaries (e.g., "convolution_segments", "filter_regions")
 * - Storing algorithmic detection results (e.g., "noise_gates", "compression_thresholds")
 *
 * This data-driven approach enables sophisticated signal processing workflows
 * where algorithms can operate on categorized signal segments without requiring
 * predefined musical or content-specific structures.
 */
struct MAYAFLUX_API RegionGroup {
    /** @brief Descriptive name of the group */
    std::string name;

    /** @brief Collection of regions belonging to this group */
    std::vector<Region> regions;

    /** @brief Returns a typed group attribute, or nullptr when absent. */
    template <typename T>
    [[nodiscard]] const T* get(const Facet<T>& key) const
    {
        return m_facets.get(key);
    }

    /** @brief Stores a typed group attribute under its Facet key. */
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

    RegionState state = RegionState::IDLE;
    RegionTransition transition_type = RegionTransition::IMMEDIATE;
    RegionSelectionPattern region_selection_pattern = RegionSelectionPattern::SEQUENTIAL;
    double transition_duration_ms = 0.0;

    size_t current_region_index = 0;
    std::vector<size_t> active_indices;

    // Optional processing callbacks
    std::function<void(const Region&)> on_region_start;
    std::function<void(const Region&)> on_region_end;
    std::function<void(const Region&, const Region&)> on_transition;

    RegionGroup() = default;

    /**
     * @brief Construct a region group.
     * @param group_name Name of the group.
     * @param regions Regions to include.
     */
    RegionGroup(std::string group_name,
        std::vector<Region> regions = {})
        : name(std::move(group_name))
        , regions(std::move(regions))
    {
    }

    void add_region(const Region& region)
    {
        regions.push_back(region);
    }

    /**
     * @brief Insert a region at a specific index.
     * @param index Position to insert at.
     * @param region The Region to insert.
     */
    void insert_region(size_t index, const Region& region)
    {
        if (index >= regions.size()) {
            regions.push_back(region);
        } else {
            regions.insert(regions.begin() + index, region);
        }
    }

    /**
     * @brief Remove a region by index.
     * @param index Index of the region to remove.
     */
    void remove_region(size_t index)
    {
        if (index < regions.size()) {
            regions.erase(regions.begin() + index);
            if (current_region_index >= regions.size() && !regions.empty()) {
                current_region_index = regions.size() - 1;
            }
        }
    }

    /**
     * @brief Remove all regions from the group.
     */
    void clear_regions()
    {
        regions.clear();
        current_region_index = 0;
        active_indices.clear();
    }

    /**
     * @brief Sort region by a specific dimension.
     * @param dimension_index The dimension to sort by.
     */
    void sort_by_dimension(size_t dimension_index)
    {
        std::ranges::sort(regions,
            [dimension_index](const Region& a, const Region& b) {
                if (dimension_index < a.start_coordinates.size() && dimension_index < b.start_coordinates.size()) {
                    return a.start_coordinates[dimension_index] < b.start_coordinates[dimension_index];
                }
                return false;
            });
    }

    /**
     * @brief Sort regions by a typed attribute.
     *
     * Regions that carry the attribute come first, ordered by its value. Regions
     * without it keep their relative order after them.
     * @tparam T Attribute type.
     * @param key The Facet key of the attribute.
     */
    template <typename T>
        requires std::totally_ordered<T>
    void sort(const Facet<T>& key)
    {
        std::ranges::stable_sort(regions,
            [&key](const Region& a, const Region& b) {
                const T* a_val = a.get(key);
                const T* b_val = b.get(key);
                if (a_val && b_val)
                    return *a_val < *b_val;
                return a_val != nullptr && b_val == nullptr;
            });
    }

    /**
     * @brief Find all regions with a given label.
     * @param label The label to search for.
     * @return Vector of matching Regions.
     */
    std::vector<Region> find_regions_with_label(const std::string& label) const
    {
        std::vector<Region> result;
        for (const auto& region : regions) {
            if (region.label == label) {
                result.push_back(region);
            }
        }
        return result;
    }

    /**
     * @brief Get the bounding region that contains all regions in the group.
     * @return Region representing the bounding box.
     */
    Region get_bounding_region() const
    {
        if (regions.empty())
            return Region {};

        auto first = regions[0];
        std::vector<uint64_t> min_coords = first.start_coordinates;
        std::vector<uint64_t> max_coords = first.end_coordinates;

        for (const auto& region : regions) {
            for (size_t i = 0; i < min_coords.size(); i++) {
                if (i < region.start_coordinates.size()) {
                    min_coords[i] = std::min<size_t>(min_coords[i], region.start_coordinates[i]);
                    max_coords[i] = std::max<size_t>(max_coords[i], region.end_coordinates[i]);
                }
            }
        }

        Region bounds(min_coords, max_coords);
        bounds.label = name;
        return bounds;
    }

    /**
     * @brief Find all regions whose typed attribute equals a value.
     * @tparam T Attribute type.
     * @param key The Facet key of the attribute.
     * @param value Value to match.
     * @return Vector of matching Regions.
     */
    template <typename T>
    std::vector<Region> find_regions(const Facet<T>& key, const T& value) const
    {
        std::vector<Region> result;
        std::ranges::copy_if(regions, std::back_inserter(result),
            [&key, &value](const Region& region) {
                const T* attr = region.get(key);
                return attr && *attr == value;
            });
        return result;
    }

    /**
     * @brief Find all regions containing the given coordinates.
     * @param coordinates N-dimensional coordinates.
     * @return Vector of matching Regions.
     */
    std::vector<Region> find_regions_containing_coordinates(const std::vector<uint64_t>& coordinates) const
    {
        std::vector<Region> result;
        for (const auto& region : regions) {
            if (region.contains(coordinates)) {
                result.push_back(region);
            }
        }
        return result;
    }

private:
    friend struct OrganizedRegion;
    Facets m_facets;
};

}
