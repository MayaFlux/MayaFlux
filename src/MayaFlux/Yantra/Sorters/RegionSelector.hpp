#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "Sorter.hpp"
#include "SortingHelper.hpp"

#include "MayaFlux/Yantra/Analyzers/EnergyAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/SpectralAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/StatisticalAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/WaveformAnalyzer.hpp"

/**
 * @file RegionSelector.hpp
 * @brief Regions ordered, kept, ranked by likeness or gathered by what they measure.
 */

namespace MayaFlux::Yantra {

/**
 * @enum SelectionMethod
 * @brief What a RegionSelector does with the values it measured.
 *
 * Measures are compared as standard scores, each value less the mean of its measure
 * over the group, over the standard deviation, so measures in different units weigh
 * as their weights say.
 */
enum class SelectionMethod : uint8_t {
    ORDER, ///< By the weighted sum of the scores, ascending; a DESCENDING measure counts against
    WITHIN, ///< Keep the regions whose every value lies in [low, high], in their order
    NEAREST, ///< By weighted distance to the targets, nearest first
    CLUSTER ///< Into clusters of alike regions by k-means over the weighted scores, each cluster's regions together
};

/**
 * @enum MeasuredBy
 * @brief The analyzer a RegionMeasure is read from.
 */
enum class MeasuredBy : uint8_t {
    ENERGY,
    STATISTICS,
    SPECTRAL,
    WAVEFORM
};

/**
 * @struct RegionMeasure
 * @brief One value measured on every region, and how a selection uses it.
 *
 * by names the analyzer; of the four method fields only that analyzer's is read.
 */
struct RegionMeasure {
    Reflect::EnumByte<MeasuredBy> by { MeasuredBy::ENERGY };
    Reflect::EnumByte<EnergyMethod> energy { EnergyMethod::RMS };
    Reflect::EnumByte<StatisticalMethod> statistics { StatisticalMethod::MEAN };
    Reflect::EnumByte<SpectralMethod> spectral { SpectralMethod::CENTROID };
    Reflect::EnumByte<WaveformMethod> waveform { WaveformMethod::LEVEL };
    /** ORDER, NEAREST and CLUSTER: how much it counts, above 0. */
    double weight { 1.0 };
    /** ORDER: ascending counts the value for, descending against. */
    SortingDirection direction { SortingDirection::ASCENDING };
    /** WITHIN: least value kept, in the measure's own units. */
    double low { -std::numeric_limits<double>::infinity() };
    /** WITHIN: greatest value kept. */
    double high { std::numeric_limits<double>::infinity() };
    /** NEAREST: the value wanted, in the measure's own units. */
    double target { 0.0 };
};

MF_DESCRIBE(RegionMeasure)

/**
 * @brief The values of a measure per window of samples, as its analyzer gives them.
 *
 * Window i starts at i * hop. Only by and the method of by are read. sample_rate
 * reaches WAVEFORM measures alone, when it is above 0; otherwise they run at the
 * analyzer's own. Model-backed analyzers, whose weights fix their rate, are never run here.
 * SPECTRAL and WAVEFORM measures need a graphics device. ENERGY measures run on
 * GpuEnergyAnalyzer when it can run the settings and its fitness is above the
 * CPU analyzer's neutral 1, as a grammar would choose, and on EnergyAnalyzer otherwise.
 *
 * @return One value per window; empty when the analyzer gives none or fails.
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> measure_windows(const RegionMeasure& measure,
    const std::vector<double>& samples, uint32_t window, uint32_t hop, double sample_rate = 0.0);

/**
 * @struct RegionSelectorConfig
 * @brief Settings of RegionSelector, stored whole in the operation's facets.
 */
struct RegionSelectorConfig : SorterConfig {
    /** What is done with the values. */
    Reflect::EnumByte<SelectionMethod> method { SelectionMethod::ORDER };
    /** The values measured on each region, at least one. */
    std::vector<RegionMeasure> measures { RegionMeasure {} };
    /** Window of every measure in samples; a power of two up to 2048 when a measure is SPECTRAL. */
    uint32_t window_size { 1024 };
    /** Distance between windows in samples, at most the window. */
    uint32_t hop_size { 256 };
    /** Channel of the container measured. */
    uint32_t channel { 0 };
    /** CLUSTER: clusters wanted; fewer are made when fewer regions differ. */
    uint32_t clusters { 4 };
};

MF_DESCRIBE(RegionSelectorConfig)

/**
 * @struct RegionSelection
 * @brief Record of one RegionSelector run, on the answer's facets.
 */
struct RegionSelection {
    /** Settings the selection was made under. */
    RegionSelectorConfig config;
    /** For each region of the answer, in its order: the sum ORDER sorted by or the distance NEAREST did. Empty otherwise. */
    std::vector<double> score;
    /** CLUSTER: the cluster of each region of the answer, numbered in the order the clusters first appear. */
    std::vector<uint32_t> cluster;
};

MF_DESCRIBE(RegionSelection)

/**
 * @class RegionSelector
 * @brief Orders, keeps, ranks or gathers the regions of a group by values measured on them.
 *
 * Each measure runs its analyzer once over a channel of the container that comes
 * with the group, and a region's value is the mean of the analyzer's windows over
 * the region's span, each weighted by how much of it the region covers; a window
 * counts from its start to the next one's. Nothing is written onto the regions:
 * the answer is the group, reordered or thinned, with a RegionSelection record.
 *
 * Unlike RegionKeySorter, which reads values a producer put on each region, the
 * values here come from the samples the regions cover.
 *
 * @code
 * RegionSelectorConfig config;
 * config.method = SelectionMethod::NEAREST;
 * config.measures = { { .by = MeasuredBy::SPECTRAL, .spectral = SpectralMethod::CENTROID, .target = 40.0 } };
 * RegionSelector selector(config);
 * const auto brightest_first = selector.apply_operation(RegionGroupIO { candidates, stream });
 * @endcode
 */
class RegionSelector : public Sorter<Kakshya::RegionGroup, Kakshya::RegionGroup> {
public:
    using supports = Supports<RegionSelectorConfig>;
    using records = Supports<RegionSelection>;

    /**
     * @brief Construct a region selector from its settings.
     * @throws std::invalid_argument For no measures, a weight that is not positive, a hop of 0 or above the window,
     *         or a SPECTRAL measure on a window that is not a power of two up to 2048.
     */
    MAYAFLUX_API explicit RegionSelector(RegionSelectorConfig config = {});

    [[nodiscard]] ConfigRefs configs() const override
    {
        return stored_configs(supports {});
    }

    [[nodiscard]] SortingType get_sorting_type() const override
    {
        return SortingType::ALGORITHMIC;
    }

    /**
     * @brief Every region's value of every measure, as the selection reads them.
     * @return One row per region of the group, one column per measure, in their orders.
     * @throws std::runtime_error When the channel is not in the container or is shorter than the window.
     */
    [[nodiscard]] MAYAFLUX_API static Eigen::MatrixXd measure(const Kakshya::RegionGroup& group,
        const std::shared_ptr<Kakshya::SignalSourceContainer>& container, const RegionSelectorConfig& config);

protected:
    /** @throws std::runtime_error When the group comes without a container. */
    MAYAFLUX_API Datum<Kakshya::RegionGroup> sort_implementation(const Datum<Kakshya::RegionGroup>& input) override;
};

} // namespace MayaFlux::Yantra

#include "RegionSelector.describe.hpp"
