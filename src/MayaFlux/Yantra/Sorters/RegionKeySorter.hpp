#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "BitonicSorter.hpp"
#include "Sorter.hpp"

#include "MayaFlux/Yantra/Data/RegionCarrier.hpp"

/**
 * @file RegionKeySorter.hpp
 * @brief Orders region groups by a weighted score of their feature facets.
 */

namespace MayaFlux::Yantra {

/**
 * @struct RegionKeySorterConfig
 * @brief Settings of RegionKeySorter, stored whole in the operation's facets.
 *
 * The keys are the terms of the score. The GPU threshold selects the dispatch path.
 */
struct RegionKeySorterConfig : SorterConfig {
    /** Terms of the weighted sort score. Weights are validated on construction. */
    std::vector<SortKey> keys;

    /** Region count at or above which the GPU path is used. 0 keeps the sort on the CPU. */
    uint32_t gpu_sort_threshold { 0 };
};

MF_DESCRIBE(RegionKeySorterConfig)

namespace Forms {

    /**
     * @class RegionKeySorter
     * @brief Orders regions or segments by a weighted score of values set on each of them.
     *
     * Each element's score is weighted_sort_score over the configured keys: a
     * region's own values, or a segment's own values (not its source region's).
     * Elements are ordered by ascending score and copied whole. A DESCENDING key
     * negates its term, so direction lives in the keys. Empty keys leave the
     * order unchanged. An element that lacks any key's feature is a hard error.
     *
     * The GPU path orders the scores with BitonicSorter over order keys. It returns
     * the same permutation as the CPU path: ascending, with equal scores in input
     * order and NaN last. Use it as RegionKeySorter for a group of regions and
     * SegmentKeySorter for a list of segments.
     */
    template <RegionCarrier Carrier>
    class RegionKeySorter : public Sorter<Carrier, Carrier> {
    public:
        using supports = Supports<RegionKeySorterConfig>;

        /**
         * @brief Construct a key sorter from its settings.
         * @param config Keys and GPU threshold. Key weights are validated.
         */
        explicit RegionKeySorter(RegionKeySorterConfig config = {})
        {
            validate_sort_keys(config.keys);
            this->set_config(std::move(config));
        }

        /**
         * @brief The stored settings, or defaults when none were set.
         */
        [[nodiscard]] ConfigRefs configs() const override
        {
            return this->stored_configs(supports {});
        }

        [[nodiscard]] SortingType get_sorting_type() const override
        {
            return SortingType::ALGORITHMIC;
        }

    protected:
        Datum<Carrier> sort_implementation(const Datum<Carrier>& input) override
        {
            const auto& cfg = this->template config<RegionKeySorterConfig>();
            const auto n = carrier_size(input.data);
            if (n == 0 || cfg.keys.empty()) {
                return input;
            }

            std::vector<double> scores(n);
            for (size_t i = 0; i < n; ++i) {
                std::optional<double> score;
                if constexpr (std::same_as<Carrier, Kakshya::RegionGroup>) {
                    score = weighted_sort_score(input.data.regions[i], cfg.keys);
                } else {
                    score = weighted_sort_score(input.data[i], cfg.keys);
                }
                if (!score) {
                    error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix, std::source_location::current(), "RegionKeySorter: an element lacks a sort key feature");
                }
                scores[i] = *score;
            }

            std::vector<size_t> order(n);
            if (cfg.gpu_sort_threshold > 0 && n >= cfg.gpu_sort_threshold) {
                StandardSorterConfig ordering;
                ordering.direction = SortingDirection::ASCENDING;
                order = BitonicSorter<>(ordering).order(scores);
            } else {
                std::iota(order.begin(), order.end(), size_t { 0 });
                std::ranges::stable_sort(order, [&](size_t a, size_t b) { return scores[a] < scores[b]; });
            }
            return reordered_by(input, std::span<const size_t>(order));
        }
    };

}

/** @brief Orders the regions of a group by a weighted score of values set on each. */
using RegionKeySorter = Forms::RegionKeySorter<Kakshya::RegionGroup>;

/** @brief Orders segments by a weighted score of values set on each segment. */
using SegmentKeySorter = Forms::RegionKeySorter<std::vector<Kakshya::RegionSegment>>;

} // namespace MayaFlux::Yantra
#include "RegionKeySorter.describe.hpp"
