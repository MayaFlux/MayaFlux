#pragma once

#include "DataIO.hpp"

#include "MayaFlux/Kakshya/Region/RegionGroup.hpp"
#include "MayaFlux/Kakshya/Region/RegionSegment.hpp"

/**
 * @file RegionCarrier.hpp
 * @brief The two carriers of spans of a container that region operations take: a group of regions, or a list of segments.
 */

namespace MayaFlux::Yantra {

/**
 * @concept RegionCarrier
 * @brief A group of regions, or a list of segments, each element one span of the container on its datum.
 *
 * Operations with a form for each carrier read every element as the region it
 * covers: a group's region, or a segment's RegionSegment::covered(). They copy
 * elements whole, so the values an element carries, and a segment's cache,
 * travel with it.
 */
template <typename Carrier>
concept RegionCarrier = std::same_as<Carrier, Kakshya::RegionGroup>
    || std::same_as<Carrier, std::vector<Kakshya::RegionSegment>>;

/** @brief How many elements a carrier holds. */
template <RegionCarrier Carrier>
[[nodiscard]] size_t carrier_size(const Carrier& carrier)
{
    if constexpr (std::same_as<Carrier, Kakshya::RegionGroup>) {
        return carrier.regions.size();
    } else {
        return carrier.size();
    }
}

/**
 * @brief Calls @p body with the regions a carrier's elements cover, in order, and returns what it returns.
 *
 * A group's own regions are passed as they are; a list of segments passes what
 * each segment covers, carrying the segment's own values and not its source
 * region's, so whatever reads a value off a region reads a grain's own.
 */
template <RegionCarrier Carrier, typename Body>
decltype(auto) with_covered(const Carrier& carrier, Body&& body)
{
    if constexpr (std::same_as<Carrier, Kakshya::RegionGroup>) {
        return std::forward<Body>(body)(std::span<const Kakshya::Region>(carrier.regions));
    } else {
        std::vector<Kakshya::Region> covered;
        covered.reserve(carrier.size());
        for (const auto& segment : carrier) {
            auto region = segment.covered();
            region.replace(segment.values());
            covered.push_back(std::move(region));
        }
        return std::forward<Body>(body)(std::span<const Kakshya::Region>(covered));
    }
}

/**
 * @brief For each of these regions, the indices of the regions it connects to, in the order it keeps them.
 *
 * A region connects to every region whose first and last frame are those of a stretch it keeps under
 * connected_to(). A stretch no region covers is ignored, a region may connect to itself, and regions that
 * cover the same stretch are all connected to. Regions with no frames connect to nothing and are
 * connected to by nothing.
 */
[[nodiscard]] inline std::vector<std::vector<size_t>> grain_connections(std::span<const Kakshya::Region> regions)
{
    std::map<std::pair<uint64_t, uint64_t>, std::vector<size_t>> covering;
    for (size_t i = 0; i < regions.size(); ++i) {
        if (!regions[i].start_coordinates.empty() && !regions[i].end_coordinates.empty()) {
            covering[{ regions[i].start_coordinates[0], regions[i].end_coordinates[0] }].push_back(i);
        }
    }
    std::vector<std::vector<size_t>> out(regions.size());
    for (size_t i = 0; i < regions.size(); ++i) {
        const auto* kept = regions[i].get(connected_to());
        if (kept == nullptr) {
            continue;
        }
        for (const auto& stretch : *kept) {
            if (const auto found = covering.find(stretch); found != covering.end()) {
                out[i].insert(out[i].end(), found->second.begin(), found->second.end());
            }
        }
    }
    return out;
}

/**
 * @brief The datum with its elements copied whole in @p order, an index taken as many times as it appears.
 *
 * Everything else on the datum stays, its container and facets among it. A
 * group starts again at its first region with none active.
 */
template <RegionCarrier Carrier>
[[nodiscard]] Datum<Carrier> reordered_by(const Datum<Carrier>& input, std::span<const size_t> order)
{
    Datum<Carrier> out = input;
    if constexpr (std::same_as<Carrier, Kakshya::RegionGroup>) {
        std::vector<Kakshya::Region> regions;
        regions.reserve(order.size());
        for (const size_t r : order) {
            regions.push_back(input.data.regions[r]);
        }
        out.data.regions = std::move(regions);
        out.data.current_region_index = 0;
        out.data.active_indices.clear();
    } else {
        std::vector<Kakshya::RegionSegment> segments;
        segments.reserve(order.size());
        for (const size_t r : order) {
            segments.push_back(input.data[r]);
        }
        out.data = std::move(segments);
    }
    return out;
}

} // namespace MayaFlux::Yantra
