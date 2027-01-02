#pragma once

#include "MayaFlux/Kinesis/Discrete/Analysis.hpp"
#include "Extractor.hpp"

#include "MayaFlux/Kinesis/Discrete/Extract.hpp"
#include "MayaFlux/Kinesis/Discrete/IntervalScan.hpp"
#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Yantra/Analyzers/VadAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/WaveformAnalyzer.hpp"
#include "MayaFlux/Yantra/Extractors/IntervalExtractor.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

/**
 * @file SpeechSegmenter.hpp
 * @brief Where speech is in a recording, with optionally how voiced each stretch is and its pitch.
 */

namespace MayaFlux::Yantra {

/**
 * @struct SpeechSettings
 * @brief How speech runs are found and measured.
 *
 * The scan follows Silero's get_speech_timestamps: a run starts at threshold,
 * ends after min_silence without speech, and is widened by padding on both
 * sides. Runs shorter than min_speech are dropped. max_run caps one speech
 * interval in samples, 0 for no cap. All lengths are in samples of the input, and
 * the defaults are for 16 kHz.
 * leave_margin, leave_floor, gap_at_limit, use_longest_gap and emit_on_close
 * are those of IntervalScanSettings.
 *
 * With measure on, each speech interval also gets a voiced fraction and a
 * pitch from the waveform windows whose start lies in it. A window is voiced
 * when its periodicity, divided by the share of pairs its lag can pair, is at
 * least voicing_threshold. The threshold is a starting choice, not a measured
 * one.
 */
struct SpeechSettings {
    /** Speech probability at or above which speech starts. */
    double threshold { 0.5 };
    /** Shortest speech run kept, in samples. */
    uint32_t min_speech { 4000 };
    /** Shortest silence that ends a speech run, in samples. */
    uint32_t min_silence { 1600 };
    /** Samples added on each side of a speech run. */
    uint32_t padding { 480 };
    /** Longest speech interval in samples, 0 for no cap. */
    uint32_t max_run { 0 };
    /** Also measure the voiced fraction and pitch of each speech interval. */
    bool measure { false };
    /** Periodicity at or above which a window is voiced. */
    double voicing_threshold { 0.5 };
    /** How far below threshold a probability must fall to count as silence. */
    double leave_margin { 0.15 };
    /** Lowest probability the leave threshold can reach. */
    double leave_floor { 0.01 };
    /** Silences longer than this are candidates for cutting a capped interval, in samples. */
    uint32_t gap_at_limit { 1568 };
    /** Cut a capped interval at its longest silence instead of the last one. */
    bool use_longest_gap { true };
    /** Pad each interval fully on both sides, even where neighbours then overlap. */
    bool emit_on_close { false };
    /** Also keep the network's recurrent output of every chunk. */
    bool keep_embeddings { false };
};

MF_DESCRIBE(SpeechSettings)

/**
 * @struct SpeechSegmenterConfig
 * @brief Settings of a SpeechSegmenter.
 *
 * Silero runs unless stream is set, which names a model of your own as
 * VadAnalyzerConfig does.
 */
struct SpeechSegmenterConfig : ExtractorConfig {
    /** Silero's weights, or with stream set a .pt2 file. Read when the segmenter is built from its config. */
    std::string weights_path { VadAnalyzerConfig {}.weights_path };
    /** How the .pt2 file at weights_path reads sound, as VadAnalyzerConfig::stream. Nothing for Silero. */
    std::optional<InferenceGraph::Stream> stream;
    /** Sample rate in Hz of the input. Only 16000 is accepted for Silero. An exported model is given what it was trained at. */
    double sample_rate { static_cast<double>(SileroVadModel::sample_rate) };
    /** How speech is found and measured. */
    SpeechSettings speech {};
};

MF_DESCRIBE(SpeechSegmenterConfig)

/**
 * @struct SpeechSegmentation
 * @brief Record of one SpeechSegmenter run, stored on the output's facets.
 *
 * speech holds the speech intervals as half open sample ranges. probabilities
 * holds the network's value for every chunk, chunk i starting at sample
 * i * SileroVadModel::chunk_samples, or i hops of config.stream, and confidence the mean of those over each
 * interval, padding included, weighted by overlap. voiced_fraction
 * and f0 are filled only when the run measured, one entry per interval: the
 * share of its windows that are voiced, and the median frequency in Hz of the
 * voiced ones, 0 when none is.
 */
struct SpeechSegmentation {
    /** Settings the segmentation was produced under. */
    SpeechSegmenterConfig config;
    /** Speech intervals, half open sample ranges. */
    std::vector<std::pair<size_t, size_t>> speech;
    /** Voiced share of each interval's windows, empty unless measured. */
    std::vector<double> voiced_fraction;
    /** Median frequency of each interval's voiced windows, empty unless measured. */
    std::vector<double> f0;
    /** Speech probability of every chunk of the recording. */
    std::vector<float> probabilities;
    /** Mean speech probability over each interval. */
    std::vector<double> confidence;
    /** SileroVadModel::hidden_width values per chunk, kept on request. */
    std::vector<float> embeddings;
};

MF_DESCRIBE(SpeechSegmentation)

/**
 * @struct SpeechPresence
 * @brief How much of a region is speech, stored on the region.
 */
struct SpeechPresence {
    /** Mean speech probability over the region's range. */
    double probability { 0.0 };
};

MF_DESCRIBE(SpeechPresence)

/**
 * @brief The interval scan settings of speech runs, for a recording of the given length.
 *
 * @param chunk Samples each probability stands for.
 */
[[nodiscard]] inline IntervalExtractorConfig speech_scan_settings(
    const SpeechSettings& speech, size_t samples, uint32_t chunk = SileroVadModel::chunk_samples)
{
    IntervalExtractorConfig scan;
    scan.scan.enter_threshold = speech.threshold;
    scan.scan.samples_per_score = chunk;
    scan.scan.min_run = speech.min_speech;
    scan.scan.min_gap = speech.min_silence;
    scan.scan.padding = speech.padding;
    scan.scan.max_run = speech.max_run;
    scan.scan.leave_margin = speech.leave_margin;
    scan.scan.leave_floor = speech.leave_floor;
    scan.scan.gap_at_limit = speech.gap_at_limit;
    scan.scan.use_longest_gap = speech.use_longest_gap;
    scan.scan.emit_on_close = speech.emit_on_close;
    scan.flush = true;
    scan.length = static_cast<uint32_t>(samples);
    return scan;
}

/**
 * @struct SpeechVoicing
 * @brief Voicing of each interval, as SpeechSegmentation holds it.
 */
struct SpeechVoicing {
    /** Voiced share of each interval's windows. */
    std::vector<double> voiced_fraction;
    /** Median frequency of each interval's voiced windows. */
    std::vector<double> f0;
};

/**
 * @brief The waveform analyzer settings the voicing measure uses at the given rate and hop.
 *
 * Unbiased periodicity, so that one voicing threshold serves every pitch.
 */
[[nodiscard]] inline WaveformAnalyzerConfig voicing_analyzer_config(double sample_rate, uint32_t hop = 256)
{
    WaveformAnalyzerConfig settings;
    settings.sample_rate = sample_rate;
    settings.hop_size = hop;
    settings.unbiased_periodicity = true;
    return settings;
}

/**
 * @brief The stretches of a recording where the waveform is voiced.
 * @param analyzer Analyzer built from voicing_analyzer_config with the same hop.
 * @param samples One channel of samples.
 * @param threshold Periodicity at or above which a window is voiced.
 * @param hop Hop of the analyzer. Each voiced window stands for the hop samples around its centre.
 * @return Sorted [start, end) pairs, voiced windows that touch joined.
 */
[[nodiscard]] inline std::vector<std::pair<size_t, size_t>> voiced_intervals(StandardWaveformAnalyzer& analyzer,
    std::span<const double> samples, double threshold, uint32_t hop)
{
    if (samples.size() < WaveformAnalyzerConfig {}.window_size || hop == 0) {
        return {};
    }
    const auto analysis = analyzer.analyze_waveform(
        std::vector<Kakshya::DataVariant> { std::vector<double>(samples.begin(), samples.end()) });
    if (analysis.channels.empty()) {
        return {};
    }
    const auto& waveform = analysis.channels[0];

    std::vector<size_t> cells;
    for (size_t window = 0; window < waveform.periodicity.size() && window < waveform.window_positions.size(); ++window) {
        if (waveform.periodicity[window] >= threshold) {
            const auto& [first, last] = waveform.window_positions[window];
            const size_t centre = (first + last) / 2;
            cells.push_back(centre >= hop / 2 ? centre - hop / 2 : 0);
        }
    }
    return Kinesis::Discrete::merge_intervals(
        Kinesis::Discrete::intervals_from_window_starts(cells, hop, samples.size()));
}

/**
 * @brief Voiced share and median frequency of the waveform windows that start in each interval.
 *
 * The frequency of each voiced window is the whole lag the analyzer found,
 * sharpened with Kinesis::Discrete::refine_fundamental around the window's
 * centre. That does not correct an octave error.
 * @param analyzer Analyzer built from voicing_analyzer_config.
 * @param samples One channel of samples.
 * @param speech Half open sample intervals.
 * @param voicing_threshold Periodicity at or above which a window is voiced.
 * @return One entry per interval; 0 for an interval holding no windows or no voiced window.
 */
[[nodiscard]] inline SpeechVoicing measure_voicing(StandardWaveformAnalyzer& analyzer, std::span<const double> samples,
    const std::vector<std::pair<size_t, size_t>>& speech, double voicing_threshold)
{
    SpeechVoicing voicing;
    voicing.voiced_fraction.assign(speech.size(), 0.0);
    voicing.f0.assign(speech.size(), 0.0);
    if (speech.empty() || samples.size() < WaveformAnalyzerConfig {}.window_size) {
        return voicing;
    }

    const auto analysis = analyzer.analyze_waveform(
        std::vector<Kakshya::DataVariant> { std::vector<double>(samples.begin(), samples.end()) });
    if (analysis.channels.empty()) {
        return voicing;
    }
    const auto& waveform = analysis.channels[0];

    std::vector<size_t> starts;
    starts.reserve(waveform.window_positions.size());
    for (const auto& position : waveform.window_positions) {
        starts.push_back(position.first);
    }
    voicing.voiced_fraction = Kinesis::Discrete::interval_share_above(
        waveform.periodicity, starts, speech, voicing_threshold);

    const double sample_rate = analyzer.config<WaveformAnalyzerConfig>().sample_rate;
    std::vector<double> voiced_frequency;
    std::vector<size_t> voiced_starts;
    for (size_t window = 0; window < starts.size() && window < waveform.periodicity.size(); ++window) {
        if (waveform.periodicity[window] >= voicing_threshold) {
            const auto& [first, last] = waveform.window_positions[window];
            voiced_frequency.push_back(Kinesis::Discrete::refine_fundamental(
                samples, (first + last) / 2, waveform.frequency[window], sample_rate));
            voiced_starts.push_back(starts[window]);
        }
    }
    voicing.f0 = Kinesis::Discrete::interval_median(voiced_frequency, voiced_starts, speech);
    return voicing;
}

/**
 * @class SpeechSegmenter
 * @brief The speech intervals of a whole mono recording.
 *
 * Runs Silero VAD at 16 kHz, or the exported model its config names, over the recording and thresholds its probabilities into
 * speech intervals. With SpeechSettings::measure it also runs a
 * WaveformAnalyzer once over the recording and reports, per interval, the
 * share of voiced windows and their median frequency. Without it no waveform
 * analysis is made.
 *
 * Voiced means periodic in the 70 to 400 Hz band, which a hum or a sung note
 * also is; the speech intervals are what say the sound is speech.
 *
 * OutputType selects the output: Kakshya::RegionGroup (one region per speech
 * interval, the default, each carrying SpeechPresence) or
 * std::vector<Kakshya::DataVariant> (the speech audio, concatenated). The facet SpeechSegmentation is always set. Blocking,
 * one channel, not in the default registry. It must not run on the audio thread.
 */
template <ComputeData InputType = std::vector<Kakshya::DataVariant>, ComputeData OutputType = Kakshya::RegionGroup>
class SpeechSegmenter : public Extractor<InputType, OutputType> {
public:
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;
    using base_type = Extractor<InputType, OutputType>;
    using supports = Supports<SpeechSegmenterConfig>;
    using records = Supports<SpeechSegmentation>;

    static constexpr Target target = targets::vulkan;

    /**
     * @brief Construct from the weights file the config names.
     * @param config Segmentation settings.
     * @throws std::runtime_error When there are no weights at config.weights_path.
     * @throws std::invalid_argument When diagnose refuses the config, or the weights are refused by the network.
     */
    explicit SpeechSegmenter(SpeechSegmenterConfig config = {})
        : m_vad(vad_settings(config))
    {
        if (const std::string reason = diagnose(config); !reason.empty()) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "SpeechSegmenter: {}", reason);
        }
        this->set_config(std::move(config));
    }

    /**
     * @brief Construct from the weights of the speech network.
     * @param vad_weights Tensors of Silero VAD at 16 kHz, as in silero_vad_16k.safetensors.
     * @param config Segmentation settings.
     * @throws std::invalid_argument When diagnose refuses the config, or the weights are refused by the network.
     */
    explicit SpeechSegmenter(Kakshya::TensorSet vad_weights, SpeechSegmenterConfig config = {})
        : m_vad(std::move(vad_weights), vad_settings(config))
    {
        if (const std::string reason = diagnose(config); !reason.empty()) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "SpeechSegmenter: {}", reason);
        }
        this->set_config(std::move(config));
    }

    [[nodiscard]] ConfigRefs configs() const override
    {
        return this->stored_configs(supports {});
    }

    [[nodiscard]] ExtractionType get_extraction_type() const override
    {
        return ExtractionType::PATTERN_BASED;
    }

    /**
     * @brief Why a config cannot be segmented with.
     * @return The reason, empty when usable.
     */
    [[nodiscard]] static std::string diagnose(const SpeechSegmenterConfig& config)
    {
        auto voice = vad_settings(config);
        voice.keep_embeddings = config.speech.keep_embeddings;
        if (auto reason = StandardVadAnalyzer::diagnose(voice); !reason.empty()) {
            return reason;
        }
        if (!std::isfinite(config.speech.voicing_threshold) || config.speech.voicing_threshold <= 0.0) {
            return "voicing_threshold must be finite and greater than 0";
        }
        if (!std::isfinite(config.speech.leave_margin) || !std::isfinite(config.speech.leave_floor)) {
            return "leave_margin and leave_floor must be finite";
        }
        const auto scan = speech_scan_settings(config.speech, 0, chunk_of(config));
        return Kinesis::Discrete::diagnose_interval_scan(interval_scan_config(scan.scan, scan.length));
    }

    /**
     * @brief Segment samples under the given settings, without the Datum wrapper.
     * @param samples One channel of samples at config.sample_rate.
     * @param config Settings for this call; the stored config is not used or changed.
     * @return The record of the run.
     * @throws std::invalid_argument When diagnose refuses the config.
     */
    SpeechSegmentation segment(std::span<const double> samples, const SpeechSegmenterConfig& config)
    {
        if (const std::string reason = diagnose(config); !reason.empty()) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "SpeechSegmenter: {}", reason);
        }

        SpeechSegmentation record;
        record.config = config;
        if (samples.empty()) {
            return record;
        }
        find_speech(samples, config, record);
        if (config.speech.measure) {
            measure_speech(samples, config, record);
        }
        return record;
    }

    /**
     * @brief Type-safe segmentation.
     * @return The record of the run.
     */
    SpeechSegmentation extract_segments(const input_type& data)
    {
        const auto result = this->apply_operation(data);
        const auto* record = result.facets.template get<SpeechSegmentation>();
        if (record == nullptr) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "Speech segmentation produced no result");
        }
        return *record;
    }

    SpeechSegmentation extract_segments(const InputType& data)
    {
        return this->extract_segments(input_type { data });
    }

    /**
     * @brief One while a device is up, zero otherwise.
     */
    static float fitness(const input_type& /*input*/)
    {
        return Portal::Graphics::get_shader_foundry().is_initialized() ? 1.0F : 0.0F;
    }

protected:
    [[nodiscard]] std::string get_extractor_name() const override
    {
        return "SpeechSegmenter";
    }

    output_type extract_implementation(const input_type& input) override
    {
        try {
            const auto& cfg = this->template config<SpeechSegmenterConfig>();

            auto [channels, info] = OperationHelper::extract_structured_double(const_cast<input_type&>(input));
            if (channels.size() != 1) {
                error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                    std::source_location::current(), "SpeechSegmenter analyses one channel and was given {}", channels.size());
            }
            const std::span<const double> samples { channels[0].data(), channels[0].size() };

            const SpeechSegmentation record = segment(samples, cfg);
            output_type output = build_output(record, samples, info);
            output.metadata = input.metadata;
            output.facets = input.facets;
            output.facets.set(record);
            return output;
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::ComputeMatrix, "Speech segmentation failed: {}", e.what());
            output_type error_result {};
            error_result.metadata = input.metadata;
            error_result.facets = input.facets;
            return error_result;
        }
    }

private:
    static VadAnalyzerConfig vad_settings(const SpeechSegmenterConfig& config)
    {
        VadAnalyzerConfig settings;
        settings.flush_tail = true;
        settings.sample_rate = config.sample_rate;
        settings.weights_path = config.weights_path;
        settings.stream = config.stream;
        return settings;
    }

    static uint32_t chunk_of(const SpeechSegmenterConfig& config)
    {
        return config.stream && config.stream->hop_size > 0 ? config.stream->hop_size : SileroVadModel::chunk_samples;
    }

    void find_speech(std::span<const double> samples, const SpeechSegmenterConfig& cfg, SpeechSegmentation& record)
    {
        m_vad.reset();
        auto settings = vad_settings(cfg);
        settings.keep_embeddings = cfg.speech.keep_embeddings;
        m_vad.set_config(settings);
        auto analysis = m_vad.analyze_speech(
            std::vector<Kakshya::DataVariant> { std::vector<double>(samples.begin(), samples.end()) });
        record.probabilities = std::move(analysis.probabilities);
        record.embeddings = std::move(analysis.embeddings);
        const auto& probabilities = record.probabilities;
        if (probabilities.empty()) {
            return;
        }

        Eigen::MatrixXd scores(static_cast<Eigen::Index>(probabilities.size()), 1);
        for (size_t chunk = 0; chunk < probabilities.size(); ++chunk) {
            scores(static_cast<Eigen::Index>(chunk), 0) = probabilities[chunk];
        }
        const auto chunk = static_cast<uint32_t>(m_vad.chunk_size());
        m_intervals.set_config(speech_scan_settings(cfg.speech, samples.size(), chunk));
        const auto intervals = m_intervals.extract_intervals(scores);
        if (!intervals.channels.empty()) {
            record.speech = intervals.channels[0].intervals;
        }
        const std::vector<double> values(probabilities.begin(), probabilities.end());
        record.confidence = Kinesis::Discrete::interval_weighted_mean(values, chunk, record.speech);
    }

    void measure_speech(std::span<const double> samples, const SpeechSegmenterConfig& cfg, SpeechSegmentation& record)
    {
        if (!m_waveform || m_waveform->template config<WaveformAnalyzerConfig>().sample_rate != cfg.sample_rate) {
            m_waveform.emplace(voicing_analyzer_config(cfg.sample_rate));
        }
        auto voicing = measure_voicing(*m_waveform, samples, record.speech, cfg.speech.voicing_threshold);
        record.voiced_fraction = std::move(voicing.voiced_fraction);
        record.f0 = std::move(voicing.f0);
    }

    output_type build_output(const SpeechSegmentation& record, std::span<const double> samples, DataStructureInfo& info)
    {
        if constexpr (std::is_same_v<OutputType, Kakshya::RegionGroup>) {
            ChannelIntervals intervals;
            intervals.intervals = record.speech;
            output_type output;
            output.data = interval_regions(intervals, 0, 0, "speech");
            size_t region = 0;
            for (size_t k = 0; k < record.speech.size(); ++k) {
                if (record.speech[k].second > record.speech[k].first) {
                    output.data.regions[region++].set(SpeechPresence { record.confidence[k] });
                }
            }
            return output;
        } else {
            std::vector<std::vector<double>> channel { Kinesis::Discrete::slice_intervals(samples, record.speech) };
            return this->convert_result(channel, info);
        }
    }

    StandardVadAnalyzer m_vad;
    MatrixIntervalExtractor m_intervals;
    std::optional<StandardWaveformAnalyzer> m_waveform;
};

/// Regions: one region per speech interval
using RegionSpeechSegmenter = SpeechSegmenter<std::vector<Kakshya::DataVariant>, Kakshya::RegionGroup>;

/// Audio: the speech intervals, concatenated
using AudioSpeechSegmenter = SpeechSegmenter<std::vector<Kakshya::DataVariant>, std::vector<Kakshya::DataVariant>>;

} // namespace MayaFlux::Yantra
#include "SpeechSegmenter.describe.hpp"
