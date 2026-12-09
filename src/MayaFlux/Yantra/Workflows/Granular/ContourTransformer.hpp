#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Yantra/Sorters/RegionSelector.hpp"
#include "MayaFlux/Yantra/Transformers/Transformer.hpp"

/**
 * @file ContourTransformer.hpp
 * @brief Gestures of a sound moved to where an arrangement of its grains puts them.
 */

namespace MayaFlux::Yantra::Granular {

/**
 * @enum ContourQuantity
 * @brief How a ContourStep moves the sound.
 */
enum class ContourQuantity : uint8_t {
    PITCHED, ///< As the step's PitchedMove says, each window keeping its level
    DYNAMICS, ///< By a factor, a curve on each sample's magnitude that keeps the level, and a factor again
    PROJECTIONS ///< By Kinesis::Discrete::exponential_tilt of each window's power onto rows
};

/**
 * @enum PitchedMove
 * @brief How a PITCHED step applies its ratio.
 */
enum class PitchedMove : uint8_t {
    PERIODS, ///< Periods overlap added at the new spacing; resonances stay where they are
    RESAMPLED_WINDOWS, ///< Each window read at the ratio where it was; resonances move with the period
    SCALED_BINS, ///< Every bin carried to its frequency times the ratio; resonances move with the partials
    PERIODIC_SHARE ///< What repeats at the period raised or lowered against the rest, their summed energy kept; a sound becomes only as clean as its periodic part, which keeps what of the rest falls on the harmonic bins
};

/**
 * @struct ContourStep
 * @brief One move of a ContourTransformer, made on what the steps before it left.
 *
 * PITCHED and DYNAMICS match measures: any analyzers and methods together, read
 * on the grains and on the moved sound alike, and compared as standard scores by
 * their weights. PROJECTIONS matches its rows exactly and reads no measures.
 */
struct ContourStep {
    /** How the sound is moved. */
    Reflect::EnumByte<ContourQuantity> quantity { ContourQuantity::DYNAMICS };
    /** PITCHED and DYNAMICS: what is matched. Only by, the method of by and weight are read. */
    std::vector<RegionMeasure> measures { RegionMeasure {} };
    /** 0 leaves the sound, 1 matches the grains, above 1 goes past them, below 0 goes the other way. */
    double amount { 1.0 };
    /** Window of the measures and moves, in samples. */
    uint32_t window_size { 1024 };
    /** Distance between windows in samples, at most the window. */
    uint32_t hop_size { 256 };
    /** PITCHED and DYNAMICS: moves tried in each round of the search, odd so that no move is one of them. */
    uint32_t candidates { 9 };
    /** PITCHED: how the ratio is applied. */
    Reflect::EnumByte<PitchedMove> pitched_move { PitchedMove::RESAMPLED_WINDOWS };
    /** PITCHED: greatest move either way, in octaves. */
    double most_octaves { 2.0 };
    /** PERIODIC_SHARE: greatest factor, either way, on the odds of a window's repeating energy against the rest. */
    double most_share { 1000.0 };
    /** PERIODS and PERIODIC_SHARE: SwiftF0 weights the periods are heard with; empty hears them by autocorrelation. */
    std::string pitch_weights;
    /** PERIODS and PERIODIC_SHARE by autocorrelation: lowest repetition searched, in Hz. */
    double low_frequency { 60.0 };
    /** PERIODS and PERIODIC_SHARE by autocorrelation: highest repetition searched, in Hz. */
    double high_frequency { 1000.0 };
    /** PERIODS and PERIODIC_SHARE: strength, or SwiftF0 confidence, below which a stretch has no period and keeps its own. */
    double confidence_threshold { 0.5 };
    /** DYNAMICS: greatest factor, its inverse the least, over all of the step's factors together. */
    double most_factor { 8.0 };
    /** DYNAMICS: greatest exponent of the curve on magnitudes, its inverse the least. */
    double most_curve { 4.0 };
    /** PROJECTIONS: rows of window_size / 2 + 1 weights, row major; empty takes SpectralAnalyzer's total, first moment and one row per band. */
    std::vector<double> rows;
    /** PROJECTIONS with no rows: band edges as fractions of Nyquist, as SpectralAnalyzerConfig has them. */
    std::vector<double> band_edges { 0.0, 0.25, 0.5, 1.0 };
    /** PROJECTIONS: rows after the first are matched as shares of the first, which is held, so each window keeps its own amount of it. */
    bool as_ratios { true };
    /** PROJECTIONS: greatest change a window takes, as relative entropy in nats from its own power spectrum. */
    double most_tilt { 8.0 };
};

MF_DESCRIBE(ContourStep)

/**
 * @struct ContourTransformerConfig
 * @brief Settings of ContourTransformer, stored whole in the operation's facets.
 */
struct ContourTransformerConfig : TransformerConfig {
    /** With no steps, the family of the one step made, with Granular's defaults for it; a grammar selects it by this. */
    Reflect::EnumByte<ContourQuantity> operation { ContourQuantity::DYNAMICS };
    /** The moves, made in order; operation is not read while there are any. */
    std::vector<ContourStep> steps;
    /** Channel measured; every channel is moved alike. */
    uint32_t channel { 0 };
};

MF_DESCRIBE(ContourTransformerConfig)

/**
 * @brief What a ContourTransformer with these settings answers for grains covering these regions, in their order.
 * @throws std::runtime_error When the container is not a sound, the channel is not in it, a measure gives no windows, or the pitch cannot be heard.
 */
[[nodiscard]] MAYAFLUX_API DataIO contour_sound(std::span<const Kakshya::Region> regions,
    const std::shared_ptr<Kakshya::SignalSourceContainer>& container, const ContourTransformerConfig& config);

namespace detail {
    /** @throws std::invalid_argument For a step whose settings cannot move: see ContourStep. */
    MAYAFLUX_API void check_contour(const ContourTransformerConfig& config);
}

namespace Forms {

    /**
     * @class ContourTransformer
     * @brief Moves a sound's gestures to where an arrangement of its grains puts them.
     *
     * The input is grains in the order they are arranged, a group of regions or a
     * list of segments read over the spans they cover, with the container they lie
     * in, as RegionSelector answers it. Use it as ContourTransformer for a group and
     * SegmentContourTransformer for segments. Each step measures the
     * sound, gathers what it measured over the grains in their order and lays it end
     * to end (Kinesis::Discrete::gather_intervals), and moves the sound so that, from
     * its start, it measures what the grains did: the samples stay where they are and
     * the gestures move. Windows past the grains' summed length are left.
     *
     * PITCHED and DYNAMICS search their move for every window at once: each round
     * applies the same offset to every window's move, measures the moved sound with
     * the step's own analyzers, and keeps for each window the move that came nearest,
     * refined between its neighbours; a second round searches finer around it. Of
     * moves that come as near, the least is kept. Measures that need a graphics
     * device (SPECTRAL, WAVEFORM) need one here too. PROJECTIONS solves each window
     * in closed form.
     *
     * Grains with no container fail the transformer's validation and are passed
     * through untransformed, with a warning. The answer is the moved channels.
     *
     * It is not in make_default_registry(): Granular::add_operations() adds it to a registry, or
     * registry.add<Granular::ContourTransformer>() (and SegmentContourTransformer), for Voiced through
     * VoicedOptions::operations. Once added, a grammar resolves it by a
     * ContourQuantity, which makes one step of that family with Granular's
     * defaults: DYNAMICS matches RMS, PITCHED matches the crossing rate through
     * resampled windows, PROJECTIONS matches SpectralAnalyzer's rows as shares.
     *
     * @code
     * ContourStep pitched;
     * pitched.quantity = ContourQuantity::PITCHED;
     * pitched.pitched_move = PitchedMove::RESAMPLED_WINDOWS;
     * pitched.measures = { { .by = MeasuredBy::ENERGY, .energy = EnergyMethod::ZERO_CROSSING },
     *     { .by = MeasuredBy::STATISTICS, .statistics = StatisticalMethod::SKEWNESS, .weight = 0.5 } };
     * ContourStep dynamics;
     * dynamics.measures.push_back({ .by = MeasuredBy::STATISTICS, .statistics = StatisticalMethod::KURTOSIS });
     * ContourTransformerConfig config;
     * config.steps = { pitched, dynamics };
     * const auto moved = ContourTransformer(config).apply_operation(RegionSelector(order).apply_operation(RegionGroupIO { pieces, stream }));
     * @endcode
     */
    template <RegionCarrier Carrier>
    class ContourTransformer : public Transformer<Carrier, std::vector<Kakshya::DataVariant>> {
    public:
        using supports = Supports<ContourTransformerConfig>;
        using input_type = typename Transformer<Carrier, std::vector<Kakshya::DataVariant>>::input_type;
        using output_type = typename Transformer<Carrier, std::vector<Kakshya::DataVariant>>::output_type;

        /**
         * @brief Construct from its settings.
         * @throws std::invalid_argument For a step whose settings cannot move: see ContourStep.
         */
        explicit ContourTransformer(ContourTransformerConfig config = {})
        {
            detail::check_contour(config);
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
        /** @throws std::runtime_error As contour_sound does. */
        output_type transform_implementation(input_type& input) override
        {
            return with_covered(input.data, [&](std::span<const Kakshya::Region> regions) {
                return contour_sound(regions, input.get_container(), this->template config<ContourTransformerConfig>());
            });
        }
    };

}

/** @brief Moves a sound's gestures to where an arrangement of the regions of a group puts them. */
using ContourTransformer = Forms::ContourTransformer<Kakshya::RegionGroup>;

/** @brief Moves a sound's gestures to where an arrangement of segments puts them. */
using SegmentContourTransformer = Forms::ContourTransformer<std::vector<Kakshya::RegionSegment>>;

} // namespace MayaFlux::Yantra::Granular

#include "ContourTransformer.describe.hpp"
