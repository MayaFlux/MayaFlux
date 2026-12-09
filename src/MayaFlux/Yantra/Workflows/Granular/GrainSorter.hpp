#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Yantra/Sorters/RegionSelector.hpp"

/**
 * @file GrainSorter.hpp
 * @brief Grains put in a sequence: walked, shuffled, followed, interleaved, repeated, mirrored or thinned.
 */

namespace MayaFlux::Yantra::Granular {

/**
 * @enum GrainOrder
 * @brief How a GrainSorter makes its sequence.
 */
enum class GrainOrder : uint8_t {
    WALK, ///< count draws by RegionSequencer: SEQUENTIAL, ROUND_ROBIN, RANDOM, or WEIGHTED by the measures
    SHUFFLE, ///< Every grain once, in an order drawn uniformly among all orders
    LIKENESS, ///< From the first grain, each next one the nearest to the last in measure space: a path of alike grains
    FOLLOW, ///< From the sound's start, each next grain the one that measures nearest the stretch it would cover
    INTERLEAVE, ///< The clusters RegionSelector CLUSTER gave, one grain from each in turn
    REPEAT, ///< Each grain repeats times, or between 1 and repeats as the measures score it
    MIRROR, ///< The sequence, then back again without repeating the turn
    THIN, ///< Every stride-th grain, each then kept with probability keep
    LINKED ///< From the first grain, each next grain drawn among the grains the last connects to (connected_to); a grain with none ends it
};

/**
 * @struct GrainSorterConfig
 * @brief Settings of GrainSorter, stored whole in the operation's facets.
 *
 * Measures are read as RegionSelector reads them, over each grain's span of the
 * container that comes with the group, and compared as standard scores by their
 * weights; a DESCENDING measure counts against. Only by, the method of by, weight
 * and direction are read.
 */
struct GrainSorterConfig : SorterConfig {
    /** How the sequence is made; a grammar selects it by this. */
    Reflect::EnumByte<GrainOrder> method { GrainOrder::WALK };
    /** LIKENESS, FOLLOW, WEIGHTED walks and REPEAT by score: what the grains are measured by. */
    std::vector<RegionMeasure> measures;
    /** WALK: the RegionSequencer pattern drawn by. */
    Reflect::EnumByte<Kakshya::RegionSelectionPattern> pattern { Kakshya::RegionSelectionPattern::RANDOM };
    /** WALK, LIKENESS and LINKED: grains in the answer; 0 for as many as the group holds. LINKED gives fewer where a grain connects to none. */
    uint32_t count { 0 };
    /** REPEAT: times each grain comes, or the most when measures score it. */
    uint32_t repeats { 2 };
    /** THIN: every stride-th grain is a candidate; 1 makes every grain one. */
    uint32_t stride { 2 };
    /** THIN: probability each candidate is kept. */
    double keep { 1.0 };
    /** LIKENESS: a grain may come again, though never twice in a row. */
    bool revisit { false };
    /** WALK, SHUFFLE, THIN and LINKED: seed of their draws, so a seed repeats a sequence. */
    uint64_t seed { 0 };
    /** Window of the measures in samples. */
    uint32_t window_size { 1024 };
    /** Distance between measure windows in samples, at most the window. */
    uint32_t hop_size { 256 };
    /** Channel of the container measured. */
    uint32_t channel { 0 };
};

MF_DESCRIBE(GrainSorterConfig)

/**
 * @struct GrainSequence
 * @brief Record of one GrainSorter run, on the answer's facets.
 */
struct GrainSequence {
    /** Settings the sequence was made under. */
    GrainSorterConfig config;
    /** For each grain of the answer, in its order, its index in the group given. */
    std::vector<size_t> taken;
};

MF_DESCRIBE(GrainSequence)

/**
 * @brief The sequence a GrainSorter with these settings makes of these grains, as indices into them.
 * @param regions The regions the grains cover, in the container's coordinates.
 * @param container The container they lie in; read only when the order measures.
 * @param clusters The record of a RegionSelector CLUSTER the grains came from, read by INTERLEAVE; may be null otherwise.
 * @throws std::runtime_error When measures are read and there is no container, or INTERLEAVE finds no clusters for every grain.
 */
[[nodiscard]] MAYAFLUX_API std::vector<size_t> grain_sequence(std::span<const Kakshya::Region> regions,
    const std::shared_ptr<Kakshya::SignalSourceContainer>& container, const RegionSelection* clusters, const GrainSorterConfig& config);

namespace detail {
    /** @throws std::invalid_argument For settings a GrainSorter refuses. */
    MAYAFLUX_API void check_sequence(const GrainSorterConfig& config);
}

namespace Forms {

    /**
     * @class GrainSorter
     * @brief Puts grains in a sequence, with repeats and gaps, for a realizer to lay out.
     *
     * The answer is the grains copied whole in the order made, a grain as many
     * times as the order takes it, with the container they came with. A grain is a
     * region of a group, or a segment read over the span it covers; a segment's own
     * values and cache travel with each copy. Sorters chain into one another, so a
     * walk then a repeat then a thin is three of them in a grammar or pipeline, and
     * ContourTransformer or ScatterTransformer lays the result out. Use it as
     * GrainSorter for a group and SegmentGrainSorter for segments. LINKED reads the connections the grains keep
     * under connected_to(), which GrainView makes in its space, and needs no measures or container.
     *
     * It is not in make_default_registry(): Granular::add_operations() adds it, or registry.add<Granular::GrainSorter>()
     * (and SegmentGrainSorter), and a grammar then resolves it by a GrainOrder.
     *
     * @code
     * GrainSorterConfig path;
     * path.method = GrainOrder::LIKENESS;
     * path.measures = { { .by = MeasuredBy::ENERGY, .energy = EnergyMethod::ZERO_CROSSING } };
     * const auto alike = GrainSorter(path).apply_operation(RegionGroupIO { pieces, stream });
     * @endcode
     */
    template <RegionCarrier Carrier>
    class GrainSorter : public Sorter<Carrier, Carrier> {
    public:
        using supports = Supports<GrainSorterConfig>;
        using records = Supports<GrainSequence>;

        /**
         * @brief Construct from its settings.
         * @throws std::invalid_argument For a stride or repeats of 0, a keep outside 0 to 1, a weight that is not
         *         positive, a hop of 0 or above the window, a WALK pattern other than SEQUENTIAL, ROUND_ROBIN, RANDOM
         *         or WEIGHTED, or LIKENESS, FOLLOW or a WEIGHTED walk with no measures.
         */
        explicit GrainSorter(GrainSorterConfig config = {})
        {
            detail::check_sequence(config);
            this->set_config(std::move(config));
        }

        [[nodiscard]] ConfigRefs configs() const override
        {
            return this->stored_configs(supports {});
        }

        [[nodiscard]] SortingType get_sorting_type() const override
        {
            return SortingType::PATTERN_BASED;
        }

    protected:
        /**
         * @throws std::runtime_error When measures are read and the grains come without their container, or
         *         INTERLEAVE finds no clusters for every grain.
         */
        Datum<Carrier> sort_implementation(const Datum<Carrier>& input) override
        {
            const auto& cfg = this->template config<GrainSorterConfig>();
            GrainSequence record { .config = cfg };
            record.taken = with_covered(input.data, [&](std::span<const Kakshya::Region> regions) {
                return grain_sequence(regions, input.get_container(), input.facets.template get<RegionSelection>(), cfg);
            });
            auto out = reordered_by(input, std::span<const size_t>(record.taken));
            out.facets.set(std::move(record));
            return out;
        }
    };

}

/** @brief Puts the regions of a group in a sequence, with repeats and gaps. */
using GrainSorter = Forms::GrainSorter<Kakshya::RegionGroup>;

/** @brief Puts segments in a sequence, with repeats and gaps, each copied whole. */
using SegmentGrainSorter = Forms::GrainSorter<std::vector<Kakshya::RegionSegment>>;

} // namespace MayaFlux::Yantra::Granular

#include "GrainSorter.describe.hpp"
