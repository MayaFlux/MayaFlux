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
    THIN ///< Every stride-th grain, each then kept with probability keep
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
    /** WALK and LIKENESS: grains in the answer; 0 for as many as the group holds. */
    uint32_t count { 0 };
    /** REPEAT: times each grain comes, or the most when measures score it. */
    uint32_t repeats { 2 };
    /** THIN: every stride-th grain is a candidate; 1 makes every grain one. */
    uint32_t stride { 2 };
    /** THIN: probability each candidate is kept. */
    double keep { 1.0 };
    /** LIKENESS: a grain may come again, though never twice in a row. */
    bool revisit { false };
    /** WALK, SHUFFLE and THIN: seed of their draws, so a seed repeats a sequence. */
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
 * @class GrainSorter
 * @brief Puts grains in a sequence, with repeats and gaps, for a realizer to lay out.
 *
 * The answer is a group of copies of the grains in the order made, a grain as
 * many times as the order takes it, with the container the group came with.
 * Sorters chain into one another, so a walk then a repeat then a thin is three
 * of them in a grammar or pipeline, and ContourTransformer lays the result out.
 * It is not in make_default_registry(): add it with registry.add<Granular::GrainSorter>(),
 * and a grammar then resolves it by a GrainOrder.
 *
 * @code
 * GrainSorterConfig path;
 * path.method = GrainOrder::LIKENESS;
 * path.measures = { { .by = MeasuredBy::ENERGY, .energy = EnergyMethod::ZERO_CROSSING } };
 * const auto alike = GrainSorter(path).apply_operation(RegionGroupIO { pieces, stream });
 * @endcode
 */
class GrainSorter : public Sorter<Kakshya::RegionGroup, Kakshya::RegionGroup> {
public:
    using supports = Supports<GrainSorterConfig>;
    using records = Supports<GrainSequence>;

    /**
     * @brief Construct from its settings.
     * @throws std::invalid_argument For a stride or repeats of 0, a keep outside 0 to 1, a weight that is not
     *         positive, a hop of 0 or above the window, a WALK pattern other than SEQUENTIAL, ROUND_ROBIN, RANDOM
     *         or WEIGHTED, or LIKENESS, FOLLOW or a WEIGHTED walk with no measures.
     */
    MAYAFLUX_API explicit GrainSorter(GrainSorterConfig config = {});

    [[nodiscard]] ConfigRefs configs() const override
    {
        return stored_configs(supports {});
    }

    [[nodiscard]] SortingType get_sorting_type() const override
    {
        return SortingType::PATTERN_BASED;
    }

protected:
    /**
     * @throws std::runtime_error When measures are read and the group comes without its container, or INTERLEAVE
     *         finds no clusters for every grain.
     */
    MAYAFLUX_API Datum<Kakshya::RegionGroup> sort_implementation(const Datum<Kakshya::RegionGroup>& input) override;
};

} // namespace MayaFlux::Yantra::Granular

#include "GrainSorter.describe.hpp"
