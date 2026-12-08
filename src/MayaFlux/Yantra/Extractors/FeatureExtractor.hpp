#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "ExtractionHelper.hpp"
#include "MayaFlux/Kinesis/Discrete/Extract.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "Extractor.hpp"

#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"

/**
 * @file FeatureExtractor.hpp
 * @brief Concrete feature extractor using typed, method-selected extraction
 *
 * FeatureExtractor extracts the data around features of a signal. The method is
 * an ExtractionMethod value and every setting lives in FeatureExtractorConfig.
 * The extracted result is carried on the output's facets as FeatureExtraction.
 *
 * Example Usage:
 * ```cpp
 * FeatureExtractorConfig config;
 * config.method = ExtractionMethod::HIGH_ENERGY_DATA;
 * config.energy_threshold = 0.2;
 * auto extractor = std::make_shared<StandardFeatureExtractor>(config);
 *
 * auto high_energy = extractor->extract_data(audio_data);
 *
 * const auto* result = extractor->apply_operation(audio_data).facets.get<FeatureExtraction>();
 * ```
 */

namespace MayaFlux::Yantra {

/**
 * @enum ExtractionMethod
 * @brief Supported extraction methods for FeatureExtractor
 */
enum ExtractionMethod : uint8_t {
    HIGH_ENERGY_DATA, ///< Extract data from high-energy regions
    PEAK_DATA, ///< Extract data around detected peaks
    OUTLIER_DATA, ///< Extract data from statistical outlier regions
    HIGH_SPECTRAL_DATA, ///< Extract data from high spectral energy regions
    ABOVE_MEAN_DATA, ///< Extract data above statistical mean
    OVERLAPPING_WINDOWS, ///< Extract overlapping windowed data
    ZERO_CROSSING_DATA, ///< Extract actual data at zero crossing points
    SILENCE_DATA, ///< Extract actual silent regions
    ONSET_DATA, ///< Extract actual onset/transient regions
    ONSET_PIECES, ///< Cut at each onset into pieces that cover the signal
    QUIET_PIECES ///< Cut at the quietest windows into pieces that cover the signal
};

/**
 * @struct FeatureExtractorConfig
 * @brief Settings of a FeatureExtractor.
 *
 * Settings that belong to one method are prefixed with that method's name, so
 * each keeps its own default. Pass this to the constructor or to set_config.
 */
struct FeatureExtractorConfig : ExtractorConfig {
    /** Analysis window length in samples. */
    uint32_t window_size { 512 };
    /** Distance between successive windows in samples. */
    uint32_t hop_size { 256 };
    /** Feature selection method, as an ExtractionMethod value. */
    Reflect::EnumByte<ExtractionMethod> method { ExtractionMethod::HIGH_ENERGY_DATA };

    /** HIGH_ENERGY_DATA: window energy threshold. */
    double energy_threshold { 0.1 };

    /** PEAK_DATA: amplitude a peak must exceed. */
    double peak_threshold { 0.1 };
    /** PEAK_DATA: minimum distance between peaks in samples. */
    double peak_min_distance { 10.0 };
    /** PEAK_DATA: samples kept around each peak. */
    uint32_t peak_region_size { 256 };

    /** OUTLIER_DATA: standard deviations from the mean. */
    double std_dev_threshold { 2.0 };

    /** HIGH_SPECTRAL_DATA: spectral energy threshold. */
    double spectral_threshold { 0.1 };

    /** ABOVE_MEAN_DATA: multiple of the mean energy. */
    double mean_multiplier { 1.5 };

    /** OVERLAPPING_WINDOWS: overlap ratio in [0, 1). */
    double overlap { 0.5 };

    /** ZERO_CROSSING_DATA: level at which a crossing is detected. */
    double zero_crossing_threshold { 0.0 };
    /** ZERO_CROSSING_DATA: minimum distance between crossings in samples. */
    double zero_crossing_min_distance { 1.0 };
    /** ZERO_CROSSING_DATA: samples kept around each crossing. */
    uint32_t zero_crossing_region_size { 1 };

    /** SILENCE_DATA: amplitude below which a window is silent. */
    double silence_threshold { 0.01 };
    /** SILENCE_DATA: shortest silent run in samples. */
    uint32_t silence_min_duration { 1024 };

    /** ONSET_DATA: normalised spectral flux threshold. */
    double onset_threshold { 0.3 };
    /** ONSET_DATA: samples kept around each onset. */
    uint32_t onset_region_size { 512 };
    /** ONSET_DATA: FFT window length in samples. */
    uint32_t onset_fft_window_size { 1024 };

    /** QUIET_PIECES: least distance between two cuts in samples. */
    uint32_t quiet_min_distance { 4096 };
};

MF_DESCRIBE(FeatureExtractorConfig)

/**
 * @struct FeatureExtraction
 * @brief Record of one FeatureExtractor run, stored on the output's facets.
 */
struct FeatureExtraction {
    /** Settings the extraction was produced under. */
    FeatureExtractorConfig config;
    /** Total samples across all channels in the extracted output. */
    size_t extracted_samples {};
};

MF_DESCRIBE(FeatureExtraction)

/**
 * @class FeatureExtractor
 * @brief Method-selected feature extractor with typed configuration
 *
 * All extraction logic is delegated to ExtractionHelper functions. With a RegionGroup output it gives the ranges its
 * method picks as regions over every channel, in samples of the input, instead of copying them out; with a list of
 * RegionSegment it gives each as a segment of one source region spanning the whole input. ONSET_* settings other than
 * the region size serve ONSET_PIECES too.
 */
template <ComputeData InputType = std::vector<Kakshya::DataVariant>, ComputeData OutputType = std::vector<std::vector<double>>>
class FeatureExtractor : public Extractor<InputType, OutputType> {
    static constexpr bool cuts_spans = std::is_same_v<OutputType, Kakshya::RegionGroup>
        || std::is_same_v<OutputType, std::vector<Kakshya::RegionSegment>>;

public:
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;
    using base_type = Extractor<InputType, OutputType>;
    using supports = Supports<FeatureExtractorConfig>;
    using records = Supports<FeatureExtraction>;

    /**
     * @brief Construct a feature extractor from its settings.
     * @param config Extraction settings, validated before they are stored.
     */
    explicit FeatureExtractor(FeatureExtractorConfig config = {})
    {
        validate_config(config);
        this->set_config(std::move(config));
    }

    /**
     * @brief The stored settings.
     */
    [[nodiscard]] ConfigRefs configs() const override
    {
        return this->stored_configs(supports {});
    }

    /**
     * @brief Get extraction type category
     * @return ExtractionType::FEATURE_GUIDED
     */
    [[nodiscard]] ExtractionType get_extraction_type() const override
    {
        return ExtractionType::FEATURE_GUIDED;
    }

    /**
     * @brief Input validation
     */
    bool validate_extraction_input(const input_type& input) const override
    {
        try {
            if constexpr (RequiresContainer<input_type>) {
                if (!input.get_container())
                    return false;
            }
            auto numeric_data = OperationHelper::extract_numeric_data(input.data);
            if (numeric_data.empty())
                return false;
            for (const auto& span : numeric_data) {
                return Kinesis::Discrete::validate_window_parameters(
                    this->template config<FeatureExtractorConfig>().window_size,
                    this->template config<FeatureExtractorConfig>().hop_size, span.size());
            }
            return true;
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::ComputeMatrix, "Input validation failed: {}", e.what());
            return false;
        }
    }

protected:
    [[nodiscard]] ExtractionScope extraction_scope() const override
    {
        return this->template config<FeatureExtractorConfig>().scope;
    }

    /** @brief Where the measuring steps run; the host unless a subclass says otherwise. */
    [[nodiscard]] virtual const ExtractionMeasures& measures()
    {
        return host_extraction_measures();
    }

    /**
     * @brief Core extraction implementation - delegates to ExtractionHelper
     * @param input Input data
     * @return Extracted data, with the FeatureExtraction record on its facets
     */
    output_type extract_implementation(const input_type& input) override
    {
        try {
            const auto& cfg = this->template config<FeatureExtractorConfig>();
            auto [numeric_data, info] = OperationHelper::extract_structured_double(const_cast<input_type&>(input));
            DataStructureInfo structure_info = info;

            std::vector<std::vector<double>> split;
            if constexpr (cuts_spans
                && std::is_same_v<InputType, std::shared_ptr<Kakshya::SignalSourceContainer>>) {
                if (input.data) {
                    const auto& structure = input.data->get_structure();
                    const auto count = static_cast<size_t>(structure.get_channel_count());
                    if (structure.organization == Kakshya::OrganizationStrategy::INTERLEAVED && count > 1 && numeric_data.size() == 1) {
                        split = Kakshya::deinterleave_channels(std::span<const double>(numeric_data.front()), count);
                    }
                }
            }

            std::vector<std::span<const double>> channels;
            if (!split.empty()) {
                for (const auto& s : split)
                    channels.emplace_back(s.data(), s.size());
            } else {
                channels.reserve(numeric_data.size());
                for (auto& s : numeric_data)
                    channels.emplace_back(s.data(), s.size());
            }

            const auto spans = intervals_of(channels, cfg);

            output_type output;
            FeatureExtraction record;
            record.config = cfg;
            if constexpr (std::is_same_v<OutputType, Kakshya::RegionGroup>) {
                size_t length = 0;
                for (const auto& channel : channels) {
                    length = std::max(length, channel.size());
                }
                const auto last = static_cast<uint32_t>(channels.empty() ? 0 : channels.size() - 1);
                output.data = Kakshya::RegionGroup(std::string(Reflect::enum_to_string(static_cast<ExtractionMethod>(cfg.method))));
                for (const auto& [start, end] : across_channels(spans, static_cast<ExtractionMethod>(cfg.method), length)) {
                    if (end > start) {
                        output.data.add_region(Kakshya::Region::audio_span(start, end - 1, 0, last));
                        record.extracted_samples += end - start;
                    }
                }
            } else if constexpr (std::is_same_v<OutputType, std::vector<Kakshya::RegionSegment>>) {
                size_t length = 0;
                for (const auto& channel : channels) {
                    length = std::max(length, channel.size());
                }
                const auto last = static_cast<uint32_t>(channels.empty() ? 0 : channels.size() - 1);
                if (length > 0) {
                    const auto whole = Kakshya::Region::audio_span(0, length - 1, 0, last);
                    for (const auto& [start, end] : across_channels(spans, static_cast<ExtractionMethod>(cfg.method), length)) {
                        if (end > start) {
                            output.data.emplace_back(whole, std::vector<uint64_t> { start }, std::vector<uint64_t> { end - start });
                            record.extracted_samples += end - start;
                        }
                    }
                }
            } else {
                std::vector<std::vector<double>> extracted_data;
                extracted_data.reserve(channels.size());
                for (size_t i = 0; i < channels.size(); ++i) {
                    extracted_data.push_back(Kinesis::Discrete::slice_intervals(channels[i], spans[i]));
                    record.extracted_samples += extracted_data.back().size();
                }
                output = this->convert_result(extracted_data, structure_info);
            }

            output.facets = input.facets;
            output.facets.set(record);
            if constexpr (cuts_spans
                && std::is_same_v<InputType, std::shared_ptr<Kakshya::SignalSourceContainer>>) {
                if (!output.get_container() && input.data) {
                    output.set_container(input.data);
                }
            }
            return output;
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::ComputeMatrix, "Feature extraction failed: {}", e.what());
            return output_type {};
        }
    }

    /** The ranges the configured method picks, per channel. */
    std::vector<std::vector<std::pair<size_t, size_t>>> intervals_of(
        const std::vector<std::span<const double>>& channels, const FeatureExtractorConfig& cfg)
    {
        const uint32_t window = cfg.window_size;
        const uint32_t hop = cfg.hop_size;
        switch (static_cast<ExtractionMethod>(cfg.method)) {
        case ExtractionMethod::HIGH_ENERGY_DATA:
            return high_energy_intervals(channels, cfg.energy_threshold, window, hop, measures());
        case ExtractionMethod::PEAK_DATA:
            return peak_intervals(channels, cfg.peak_threshold, cfg.peak_min_distance, cfg.peak_region_size);
        case ExtractionMethod::OUTLIER_DATA:
            return outlier_intervals(channels, cfg.std_dev_threshold, window, hop, measures());
        case ExtractionMethod::HIGH_SPECTRAL_DATA:
            return high_spectral_intervals(channels, cfg.spectral_threshold, window, hop, measures());
        case ExtractionMethod::ABOVE_MEAN_DATA:
            return above_mean_intervals(channels, cfg.mean_multiplier, window, hop, measures());
        case ExtractionMethod::OVERLAPPING_WINDOWS:
            return window_intervals(channels, window, cfg.overlap);
        case ExtractionMethod::ZERO_CROSSING_DATA:
            return zero_crossing_intervals(channels, cfg.zero_crossing_threshold, cfg.zero_crossing_min_distance,
                cfg.zero_crossing_region_size);
        case ExtractionMethod::SILENCE_DATA:
            return silence_intervals(channels, cfg.silence_threshold, cfg.silence_min_duration, window, hop, measures());
        case ExtractionMethod::ONSET_DATA:
            return onset_intervals(channels, cfg.onset_threshold, cfg.onset_region_size, cfg.onset_fft_window_size, hop,
                measures());
        case ExtractionMethod::ONSET_PIECES:
            return onset_piece_intervals(channels, cfg.onset_threshold, cfg.onset_fft_window_size, hop, measures());
        case ExtractionMethod::QUIET_PIECES:
            return quiet_piece_intervals(channels, cfg.quiet_min_distance, window, hop, measures());
        }
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "Unknown extraction method");
    }

    /**
     * One list of ranges over every channel: each channel's windows taken from the first, as they are alike, the
     * pieces cut wherever any channel is cut, and any other ranges merged.
     */
    static std::vector<std::pair<size_t, size_t>> across_channels(
        const std::vector<std::vector<std::pair<size_t, size_t>>>& spans, ExtractionMethod method, size_t length)
    {
        if (spans.empty()) {
            return {};
        }
        if (method == ExtractionMethod::OVERLAPPING_WINDOWS) {
            return spans.front();
        }
        if (method == ExtractionMethod::ONSET_PIECES || method == ExtractionMethod::QUIET_PIECES) {
            std::vector<size_t> cuts;
            for (const auto& channel : spans) {
                for (const auto& [start, end] : channel) {
                    cuts.push_back(start);
                }
            }
            return Kinesis::Discrete::spans_between(cuts, length);
        }
        std::vector<std::pair<size_t, size_t>> all;
        for (const auto& channel : spans) {
            all.insert(all.end(), channel.begin(), channel.end());
        }
        return Kinesis::Discrete::merge_intervals(all);
    }

private:
    static void validate_config(const FeatureExtractorConfig& cfg)
    {
        if (cfg.window_size == 0) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix, std::source_location::current(), "Window size must be greater than 0");
        }
        if (cfg.hop_size == 0) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix, std::source_location::current(), "Hop size must be greater than 0");
        }
        if (cfg.hop_size > cfg.window_size) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix, std::source_location::current(), "Hop size should not exceed window size for optimal coverage");
        }
    }
};

/// Standard feature extractor: vector of [DataVariant -> vector<double>]
using StandardFeatureExtractor = FeatureExtractor<std::vector<Kakshya::DataVariant>, std::vector<std::vector<double>>>;

/// Eigen Matrix feature extractor: DataVariant -> Matrixxd
using MatrixFeatureExtractor = FeatureExtractor<std::vector<Kakshya::DataVariant>, Eigen::MatrixXd>;

/// Container feature extractor: SignalContainer -> multi vector<double>
using ContainerFeatureExtractor = FeatureExtractor<std::shared_ptr<Kakshya::SignalSourceContainer>, std::vector<std::vector<double>>>;

/// Region feature extractor: Region -> multi vector<double>
using RegionFeatureExtractor = FeatureExtractor<Kakshya::Region, std::vector<std::vector<double>>>;

/// Regions out: DataVariant -> RegionGroup, the ranges the method picks as regions over every channel
using GroupFeatureExtractor = FeatureExtractor<std::vector<Kakshya::DataVariant>, Kakshya::RegionGroup>;

/// Regions out of a container: SignalContainer -> RegionGroup, in the container's frames, an interleaved one split into its channels first
using ContainerGroupFeatureExtractor = FeatureExtractor<std::shared_ptr<Kakshya::SignalSourceContainer>, Kakshya::RegionGroup>;

/// Segments out of a container: SignalContainer -> segments of the whole container, as ContainerGroupFeatureExtractor cuts it
using ContainerSegmentFeatureExtractor = FeatureExtractor<std::shared_ptr<Kakshya::SignalSourceContainer>, std::vector<Kakshya::RegionSegment>>;

/// Variant feature extractor: DataVariant -> DataVariant
using VariantFeatureExtractor = FeatureExtractor<std::vector<Kakshya::DataVariant>, std::vector<Kakshya::DataVariant>>;

} // namespace MayaFlux::Yantra
#include "FeatureExtractor.describe.hpp"
