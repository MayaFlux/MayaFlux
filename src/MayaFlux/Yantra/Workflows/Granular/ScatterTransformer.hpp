#pragma once

#include "MayaFlux/Kinesis/Discrete/Taper.hpp"
#include "MayaFlux/Kinesis/Stochastic/Stochastic.hpp"
#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Yantra/Sorters/RegionSelector.hpp"
#include "MayaFlux/Yantra/Transformers/Transformer.hpp"

/**
 * @file ScatterTransformer.hpp
 * @brief Grains in their order scattered through time and across outputs, then sounded.
 */

namespace MayaFlux::Yantra::Granular {

/**
 * @enum ScatterQuantity
 * @brief What a ScatterStep moves in the table of grains, by the value it gives each row.
 */
enum class ScatterQuantity : uint8_t {
    SPACED, ///< When each row starts: the value is the seconds from the row before it, the first row starting at 0
    SPLICED, ///< Each row's start moved, within the value in seconds either way, to where its grain best continues what the rows before it laid
    SPREAD, ///< Where each row sounds: the value is a place round the outputs, 0 to 1 once round, equal power between neighbours
    TRAILED, ///< Each row sounding again after itself, echoes times, fainter by decay each time: the value is the seconds between them. A grain that connects to others (connected_to) is sounded again as those grains in turn, round and round, and one that connects to none as itself
    SHAPED, ///< Each row's envelope: the value, 0 to 1, is where the envelope's middle falls in the row, from a sharp attack to a swell
    WEIGHED ///< Each row's own weight: the value is the weight, 1 for the grain as it is and 0 for none of it, below 0 taken as 0; a TRAILED step after it lowers the echoes from it
};

/**
 * @brief The key under which a grain keeps its own value for a quantity, in the units the quantity's step gives.
 *
 * A grain is a region of a group or a segment, and set(own_value(quantity), x) on
 * it makes a step of that quantity give every row made from the grain x in place
 * of what its field and map give, whatever the step and however often the grains
 * are reordered, repeated or copied, so a value set by hand outlasts every run. A
 * value that is not finite is not one. The same key orders grains by their own
 * values: SortKey { .feature = own_value(quantity) }.
 *
 * @throws std::out_of_range For a quantity that is not one of the enumerators.
 */
[[nodiscard]] MAYAFLUX_API const Facet<double>& own_value(ScatterQuantity quantity);

/**
 * @enum ScatterField
 * @brief A number from 0 to 1 for each row, which a ScatterMap turns into the step's value.
 *
 * Fields read the table as the steps before left it. Where a field divides by a
 * spread that is 0, as rows of one length or one row alone, it is 0.
 */
enum class ScatterField : uint8_t {
    TURN, ///< The row's turn among the values, so PALETTE takes them in turn round and round
    ROW, ///< The row's place in the table, 0 for the first, 1 for the last
    PLACE, ///< Where its grain lies in the sound, 0 at the start, 1 at the end
    DURATION, ///< Its grain's length, 0 for the shortest, 1 for the longest
    DISPLACEMENT, ///< How far its grain lies in the sound from the grain of the row before, as a share of the furthest such jump
    NOVELTY, ///< How far its grain measures from the grain of the row before, as a share of the furthest such step
    PERCENTILE, ///< Its grain's rank by the measures among the rows, 0 for the least, 1 for the most
    RECURRENCE, ///< How many rows before it read the same stretch of the sound, as a share of the most any row has
    DRAWN, ///< Drawn by draw, seeded, so a seed repeats it
    START, ///< Its start, as a share of the latest
    GAP ///< The time to the next row's start, as a share of the widest; the last row takes the one before it
};

/**
 * @enum ScatterMap
 * @brief How a ScatterStep turns its field into its value.
 */
enum class ScatterMap : uint8_t {
    LINEAR, ///< low at 0 to high at 1; low above high turns it round
    EXPONENTIAL, ///< low at 0 to high at 1 by equal ratios, for spacings and delays; both above 0
    PALETTE ///< One of values, the field cut into as many equal parts, the first at 0
};

/**
 * @struct ScatterStep
 * @brief One move of a ScatterTransformer, made on the table the steps before it left.
 *
 * A row whose grain has its own value for the step's quantity (own_value) takes
 * that value, and the step's field, map and the settings they read give the
 * rest.
 */
struct ScatterStep {
    /** What is moved. */
    Reflect::EnumByte<ScatterQuantity> quantity { ScatterQuantity::SPACED };
    /** What each row's value comes from. */
    Reflect::EnumByte<ScatterField> field { ScatterField::TURN };
    /** How the field becomes the value. */
    Reflect::EnumByte<ScatterMap> map { ScatterMap::PALETTE };
    /** PALETTE: the values; TURN: how many turns there are. */
    std::vector<double> values { 0.025 };
    /** LINEAR and EXPONENTIAL: the value at 0. */
    double low { 0.0 };
    /** LINEAR and EXPONENTIAL: the value at 1. */
    double high { 1.0 };
    /** NOVELTY and PERCENTILE: what the grains are measured by. Only by, the method of by, weight and direction are read. */
    std::vector<RegionMeasure> measures;
    /** DRAWN: how the field is drawn. */
    Reflect::EnumByte<Kinesis::Stochastic::Algorithm> draw { Kinesis::Stochastic::Algorithm::UNIFORM };
    /** DRAWN: seed of the draws. */
    uint64_t seed { 0 };
    /** TRAILED: echoes each row gains. */
    uint32_t echoes { 3 };
    /** TRAILED: each echo's weight over the one before it, 0 to 1. */
    double decay { 0.5 };
};

MF_DESCRIBE(ScatterStep)

/**
 * @struct ScatterTransformerConfig
 * @brief Settings of ScatterTransformer, stored whole in the operation's facets.
 */
struct ScatterTransformerConfig : TransformerConfig {
    /** With no steps, the family of the one step made, with Granular's defaults for it; a grammar selects it by this. */
    Reflect::EnumByte<ScatterQuantity> operation { ScatterQuantity::SPACED };
    /** The moves, made in order; operation is not read while there are any. */
    std::vector<ScatterStep> steps;
    /** Channels of the answer; 0 for the sound's. Output n sounds the sound's channel n, round its channels. */
    uint32_t outputs { 0 };
    /** Every row's envelope before a SHAPED step: weights over its own length, as Kinesis::Discrete::overlap_add_intervals reads them. */
    std::vector<double> shape { Kinesis::Discrete::hann(33) };
    /** NOVELTY and PERCENTILE: window of the measures in samples. */
    uint32_t window_size { 1024 };
    /** NOVELTY and PERCENTILE: distance between windows in samples, at most the window. */
    uint32_t hop_size { 256 };
    /** NOVELTY, PERCENTILE and SPLICED: channel of the sound read. */
    uint32_t channel { 0 };
    /**
     * Samples in each spectral frame, a power of two from 64 to 2048, or 0. With a size, each grain is a run of
     * spectral frames, a quarter of a frame apart, laid at its row's start, and the answer is their inverse transform,
     * overlap added in the spectral domain: grains laid over one another are averaged by their window energy, weighted
     * by their rows, and not summed, so the level does not rise with how many overlap. 0 sounds the grains' samples.
     */
    uint32_t frame_size { 0 };
};

MF_DESCRIBE(ScatterTransformerConfig)

/**
 * @struct GrainScatter
 * @brief The table of a scatter, one row per grain sounded, on the answer's facets.
 *
 * Before any step there is a row for each grain of the group that has a place in
 * the sound, in the group's order, laid end to end, at level 1 on every output,
 * under the config's shape. Columns are kept in the table's order.
 */
struct GrainScatter {
    /** Settings it was made under. */
    ScatterTransformerConfig config;
    /** Each row's grain, by its index in the group given; a TRAILED echo is its row's grain, or a grain that grain connects to. */
    std::vector<size_t> grain;
    /** Each row's first frame in the answer. */
    std::vector<uint64_t> start;
    /** Each row's own weight; echoes fall by the decay. */
    std::vector<double> weight;
    /** Each row's level on each output. */
    std::vector<std::vector<double>> levels;
    /** Each row's envelope, weights over its own length. */
    std::vector<std::vector<double>> shape;
};

MF_DESCRIBE(GrainScatter)

/**
 * @brief The table a ScatterTransformer with these settings makes of grains covering these regions, without sounding it.
 * @throws std::invalid_argument For settings ScatterTransformer refuses.
 * @throws std::runtime_error When there is no sound, or the channel read is not in it.
 */
[[nodiscard]] MAYAFLUX_API GrainScatter scatter_table(std::span<const Kakshya::Region> regions,
    const std::shared_ptr<Kakshya::SignalSourceContainer>& container, const ScatterTransformerConfig& config);

/**
 * @brief What a ScatterTransformer with these settings answers for grains covering these regions.
 * @throws std::runtime_error As scatter_table does.
 */
[[nodiscard]] MAYAFLUX_API DataIO scatter_sound(std::span<const Kakshya::Region> regions,
    const std::shared_ptr<Kakshya::SignalSourceContainer>& container, const ScatterTransformerConfig& config);

namespace detail {
    /** @throws std::invalid_argument For settings a ScatterTransformer refuses. */
    MAYAFLUX_API void check_scatter(const ScatterTransformerConfig& config);
}

namespace Forms {

    /**
     * @class ScatterTransformer
     * @brief Scatters grains in their order through time and across outputs, and sounds them.
     *
     * The input is grains in the order they come, a group of regions or a list of
     * segments read over the spans they cover, with the sound they lie in, as
     * GrainSorter or RegionSelector answers it. Use it as ScatterTransformer for a
     * group and SegmentScatterTransformer for segments. Each step gives every row of a
     * GrainScatter a value, from a ScatterField through a ScatterMap, and moves one
     * thing by it. The answer sums the rows into each output with
     * Kinesis::Discrete::overlap_add_intervals, each row under its own shape, weight and
     * level there, and carries the table, and under laid_from() where each row
     * lies in the answer and the stretch of the sound it was read from, so a viewer
     * shows the grains as regions. scattered() makes the table without sounding it.
     *
     * Before any step the grains are joined end to end: a SPLICED step within 0 s
     * keeps them so, and one of a few milliseconds lets each settle where it continues
     * best. One SPACED step of one value is a fixed hop; values taken in turn stagger;
     * a DRAWN field with an EXPONENTIAL draw is a cloud of independent onsets. Couplings come from fields that read
     * the table: a SHAPED step by GAP gives crowded grains sharp attacks, a SPREAD
     * step by START sweeps the outputs over time.
     *
     * It is not in make_default_registry(): Granular::add_operations() adds it, or registry.add<Granular::ScatterTransformer>()
     * (and SegmentScatterTransformer),
     * and a grammar then resolves it by a ScatterQuantity, with Granular's defaults:
     * SPACED a grain every 25 ms, SPLICED within 10 ms, SPREAD once round the outputs
     * over the rows, TRAILED three echoes 125 ms apart, each half the last,
     * SHAPED from a swell for the quietest grain by RMS to a sharp attack for the loudest, and
     * WEIGHED every grain at 1.
     *
     * @code
     * ScatterStep cloud;
     * cloud.field = ScatterField::DRAWN;
     * cloud.draw = Kinesis::Stochastic::Algorithm::EXPONENTIAL;
     * cloud.map = ScatterMap::EXPONENTIAL;
     * cloud.low = 0.002;
     * cloud.high = 0.08;
     * ScatterStep wander;
     * wander.quantity = ScatterQuantity::SPREAD;
     * wander.field = ScatterField::DRAWN;
     * wander.draw = Kinesis::Stochastic::Algorithm::BROWNIAN;
     * wander.map = ScatterMap::LINEAR;
     * ScatterStep crowded;
     * crowded.quantity = ScatterQuantity::SHAPED;
     * crowded.field = ScatterField::GAP;
     * crowded.map = ScatterMap::LINEAR;
     * ScatterTransformerConfig config;
     * config.outputs = 2;
     * config.steps = { cloud, wander, crowded };
     * const auto sounded = ScatterTransformer(config).apply_operation(GrainSorter(order).apply_operation(RegionGroupIO { pieces, stream }));
     * @endcode
     */
    template <RegionCarrier Carrier>
    class ScatterTransformer : public Transformer<Carrier, std::vector<Kakshya::DataVariant>> {
    public:
        using supports = Supports<ScatterTransformerConfig>;
        using records = Supports<GrainScatter>;
        using input_type = typename Transformer<Carrier, std::vector<Kakshya::DataVariant>>::input_type;
        using output_type = typename Transformer<Carrier, std::vector<Kakshya::DataVariant>>::output_type;

        /**
         * @brief Construct from its settings.
         * @throws std::invalid_argument For a hop of 0 or above the window, or a step with a PALETTE or TURN and no
         *         values, an EXPONENTIAL map whose ends are not both above 0, NOVELTY or PERCENTILE with no measures,
         *         a measure whose weight is not positive, or a decay outside 0 to 1.
         */
        explicit ScatterTransformer(ScatterTransformerConfig config = {})
        {
            detail::check_scatter(config);
            this->set_config(std::move(config));
        }

        [[nodiscard]] ConfigRefs configs() const override
        {
            return this->stored_configs(supports {});
        }

        [[nodiscard]] TransformationType get_transformation_type() const override
        {
            return TransformationType::GRANULAR;
        }

    protected:
        /** @throws std::runtime_error As scattered() does. */
        output_type transform_implementation(input_type& input) override
        {
            return with_covered(input.data, [&](std::span<const Kakshya::Region> regions) {
                return scatter_sound(regions, input.get_container(), this->template config<ScatterTransformerConfig>());
            });
        }
    };

}

/** @brief Scatters the regions of a group through time and across outputs, and sounds them. */
using ScatterTransformer = Forms::ScatterTransformer<Kakshya::RegionGroup>;

/** @brief Scatters segments through time and across outputs, and sounds the spans they cover. */
using SegmentScatterTransformer = Forms::ScatterTransformer<std::vector<Kakshya::RegionSegment>>;

/**
 * @brief The table a ScatterTransformer with these settings makes of these grains, without sounding it.
 * @throws std::invalid_argument For settings ScatterTransformer refuses.
 * @throws std::runtime_error When the grains come without a sound, or the channel read is not in it.
 */
template <RegionCarrier Carrier>
[[nodiscard]] GrainScatter scattered(const Datum<Carrier>& grains, const ScatterTransformerConfig& config)
{
    return with_covered(grains.data, [&](std::span<const Kakshya::Region> regions) {
        return scatter_table(regions, grains.get_container(), config);
    });
}

} // namespace MayaFlux::Yantra::Granular

#include "ScatterTransformer.describe.hpp"
