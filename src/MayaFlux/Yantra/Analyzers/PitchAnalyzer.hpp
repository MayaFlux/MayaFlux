#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"

#include "InferenceAnalyzer.hpp"
#include <Eigen/Dense>

#include "MayaFlux/Kinesis/Discrete/Analysis.hpp"
#include "MayaFlux/Yantra/Executors/Audio/SwiftF0Model.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

/**
 * @file PitchAnalyzer.hpp
 * @brief Pitch and how sure it is, every 16 ms, from a learned network run on the GPU.
 */

namespace MayaFlux::Yantra {

/**
 * @struct PitchAnalyzerConfig
 * @brief Settings of a PitchAnalyzer.
 *
 * The network fixes a frame every 256 samples of 16 kHz audio, so the window
 * and hop of the base config are not settings. sample_rate states the rate of
 * the input and exists so that a wrong one is refused with its reason: the
 * analyzer does not convert.
 */
struct PitchAnalyzerConfig : AnalyzerConfig {
    PitchAnalyzerConfig()
    {
        window_size = 2048;
        hop_size = SwiftF0Model::hop;
    }

    /** Also end the stream after each call's samples. Off for a stream, on for a whole clip. */
    bool flush_tail { false };
    /** Sample rate in Hz of the input. The network runs at 16000 only, so any other value is refused. */
    double sample_rate { static_cast<double>(SwiftF0Model::sample_rate) };
    /** Lowest frequency in Hz the pitch is searched for. */
    double min_frequency { 46.875 };
    /**
     * Highest frequency in Hz the pitch is searched for. A frame whose highest score over the whole range lies
     * outside the two limits gets confidence 0.
     */
    double max_frequency { 2093.75 };
    /**
     * Measure each pitch continuously from the audio around it, with Kinesis::Discrete::refine_fundamental, starting
     * from the network's. Off leaves the network's value, which leans unevenly towards the pitches it scores.
     */
    bool refine { true };
    /**
     * Length of the audio refinement reads, in periods of the pitch. Longer is steadier on low and noisy sound,
     * shorter follows vibrato and fast movement more closely. It changes nothing above about 160 Hz.
     */
    double refine_periods { 5.0 };
};

MF_DESCRIBE(PitchAnalyzerConfig)

/**
 * @struct PitchAnalysis
 * @brief Analysis result of a PitchAnalyzer.
 */
struct PitchAnalysis {
    /** Settings the analysis was produced under. */
    PitchAnalyzerConfig config;
    /** Pitch of each frame completed by this call, in Hz. It has a value also where nothing is pitched. */
    std::vector<float> frequencies;
    /** The pitch as the network gave it, before refinement. The same as frequencies when refine is off. */
    std::vector<float> network_frequencies;
    /** Confidence of each frame that a pitched sound is present, 0 to 1. */
    std::vector<float> confidence;
    /** Sample each frame is centred on, counted from the start of the stream. */
    std::vector<size_t> positions;
};

MF_DESCRIBE(PitchAnalysis)

/**
 * @class PitchAnalyzer
 * @brief The pitch of a mono 16 kHz stream every 16 ms, with a confidence, from a learned network.
 *
 * Where WaveformAnalyzer finds the lag at which a window repeats, this is a
 * network trained to name the pitch of monophonic sound in noise and rooms.
 * Nothing is quantised to notes or to a tuning. The network chooses where the
 * pitch is, and with refine on the audio itself then gives the frequency there
 * continuously. On synthetic steady tones and glides the network alone was 3 to
 * 8 cents off RMS and refinement within 0.1, with vibrato 1.4 and with noise at
 * 10 dB 1.9.
 * The confidence says a pitched sound is present, a voice or any other. Below
 * a level of about -35 dBFS the network was not trained, and silence is not
 * gated: threshold the confidence, and the level where it matters.
 *
 * The analyzer is named for the task. Today it runs one network, SwiftF0 at
 * 16 kHz, recognised by its tensors; weights for any other network are
 * rejected with the reason.
 *
 * The analyzer is a stream. A frame is given once 176 ms of audio after its
 * centre have arrived. Call reset for a new signal, or set flush_tail so that a
 * call ends its stream and gives every frame. One channel only.
 *
 * submit, ready and collect run the same analysis without waiting, which is
 * what lets Kriya::Earshot hook the analyzer.
 *
 * With a matrix as OutputType the output data has two columns, the pitch in Hz
 * and the confidence.
 *
 * The weights are an explicit dependency: the caller loads weights.pt and
 * passes it. It is not registered with the default registry, and it must not
 * run on the audio thread.
 */
template <ComputeData InputType = std::vector<Kakshya::DataVariant>, ComputeData OutputType = Eigen::MatrixXd>
class PitchAnalyzer : public InferenceAnalyzer<SwiftF0Model, InputType, OutputType> {
public:
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;
    using base_type = InferenceAnalyzer<SwiftF0Model, InputType, OutputType>;
    using supports = Supports<PitchAnalyzerConfig>;

    /**
     * @brief Construct from the network weights.
     * @param weights The tensors of the network, as in SwiftF0's weights.pt.
     * @param config Analysis settings.
     * @throws std::invalid_argument When diagnose refuses the config, or the weights are missing a tensor or one has the wrong shape.
     */
    explicit PitchAnalyzer(const Kakshya::TensorSet& weights, PitchAnalyzerConfig config = {})
    {
        this->require(diagnose(config), "PitchAnalyzer");
        this->adopt(weights, "PitchAnalyzer");
        this->set_config(std::move(config));
    }

    [[nodiscard]] ConfigRefs configs() const override
    {
        return this->stored_configs(supports {});
    }

    /**
     * @brief Why a config cannot be analysed.
     * @return The reason, empty when the config is usable: its sample_rate is 16000 and the frequency limits hold a pitch of the network.
     */
    [[nodiscard]] static std::string diagnose(const PitchAnalyzerConfig& config)
    {
        if (config.sample_rate != static_cast<double>(SwiftF0Model::sample_rate)) {
            return std::format("sample_rate {} is not the {} Hz the network runs at; convert the input first, for example with Kinesis::Discrete::Resampler",
                config.sample_rate, SwiftF0Model::sample_rate);
        }
        for (uint32_t bin = 0; bin < SwiftF0Model::bins; ++bin) {
            if (inside(config, bin)) {
                return {};
            }
        }
        return std::format("no pitch of the network lies between {} and {} Hz", config.min_frequency, config.max_frequency);
    }

    /**
     * @brief Type-safe pitch analysis
     */
    PitchAnalysis analyze_pitch(const input_type& data)
    {
        auto result = this->analyze_data(data);
        return safe_any_cast_or_throw<PitchAnalysis>(result);
    }

    PitchAnalysis analyze_pitch(const InputType& data)
    {
        return this->analyze_pitch(input_type { data });
    }

    [[nodiscard]] PitchAnalysis get_pitch_analysis() const
    {
        return safe_any_cast_or_throw<PitchAnalysis>(this->get_current_analysis());
    }

    /**
     * @brief Run the frames the samples complete, leaving the results on the device.
     *
     * Recorded into the analyzer's recording without a submission, for a
     * consumer on the same recording such as an IntervalExtractor bound to
     * confidence_buffer. At most 512 frames run per call. flush_tail does not
     * apply.
     *
     * @return The number of frames recorded.
     * @throws std::invalid_argument when the config cannot be analysed.
     */
    [[nodiscard]] size_t record(std::span<const float> samples)
    {
        this->require(diagnose(this->template config<PitchAnalyzerConfig>()), "PitchAnalyzer");
        const std::vector<float> taken(samples.begin(), samples.end());
        const size_t frames = this->network().record(taken);
        hear(taken);
        forget();
        return frames;
    }

    /**
     * @brief Start the analysis of the samples without waiting for it.
     *
     * Continues the same stream as analyze_pitch. Poll ready, then collect.
     * One submission is outstanding at a time.
     *
     * @return False when an earlier submission has not been collected, or the input could not be submitted.
     */
    bool submit(const input_type& data)
    {
        if (m_outstanding) {
            return false;
        }
        try {
            const auto& cfg = this->template config<PitchAnalyzerConfig>();
            this->require(diagnose(cfg), "PitchAnalyzer");
            DataStructureInfo structure_info;
            const auto samples = this->samples_of(data, structure_info);
            const size_t first = this->network().next_frame();
            if (!this->network().submit(samples, cfg.flush_tail)) {
                return false;
            }
            hear(samples);
            m_outstanding = Outstanding { .config = cfg, .first_frame = first,
                .ends = cfg.flush_tail && this->network().next_frame() == 0 };
            return true;
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::ComputeMatrix, "Pitch submit failed: {}", e.what());
            return false;
        }
    }

    bool submit(const InputType& data)
    {
        return this->submit(input_type { data });
    }

    /** @brief True when nothing is outstanding or the submission has completed. Never waits. */
    [[nodiscard]] bool ready() const
    {
        return !m_outstanding || this->m_model->ready();
    }

    /**
     * @brief The analysis of the outstanding submission, once it has completed.
     * @return Nothing when none is outstanding or it has not completed. Never waits.
     */
    [[nodiscard]] std::optional<PitchAnalysis> collect()
    {
        if (!m_outstanding) {
            return std::nullopt;
        }
        const auto results = this->m_model->collect();
        if (!results) {
            return std::nullopt;
        }
        PitchAnalysis analysis = decode(m_outstanding->config, *results, m_outstanding->first_frame);
        refine(analysis);
        if (m_outstanding->ends) {
            m_heard.clear();
            m_heard_start = 0;
        } else {
            forget();
        }
        m_outstanding.reset();
        this->store_current_analysis(analysis);
        return analysis;
    }

    /** @brief The device buffer of the confidences of the latest run. See SwiftF0Model::confidence_buffer. */
    [[nodiscard]] SharedSlot confidence_buffer()
    {
        return this->network().confidence_buffer();
    }

    /** @brief The device buffer of the pitch scores of the latest run. See SwiftF0Model::score_buffer. */
    [[nodiscard]] SharedSlot score_buffer()
    {
        return this->network().score_buffer();
    }

    /** @brief Frames the latest run left in the device buffers. */
    [[nodiscard]] size_t resident_count() const noexcept
    {
        return this->m_model ? this->m_model->resident_count() : 0;
    }

    /** @brief Start a new signal: forget the audio held and count frames from 0. */
    void reset()
    {
        if (this->m_model) {
            this->m_model->reset();
        }
        m_outstanding.reset();
        m_heard.clear();
        m_heard_start = 0;
    }

    [[nodiscard]] AnalysisType get_analysis_type() const override
    {
        return AnalysisType::CUSTOM;
    }

    [[nodiscard]] std::string get_name() const override
    {
        return "PitchAnalyzer";
    }

protected:
    output_type analyze_implementation(const input_type& input) override
    {
        try {
            const auto& cfg = this->template config<PitchAnalyzerConfig>();
            this->require(diagnose(cfg), "PitchAnalyzer");

            DataStructureInfo structure_info;
            const auto samples = this->samples_of(input, structure_info);

            size_t first = this->network().next_frame();
            auto results = this->network().process(samples);
            hear(samples);
            if (cfg.flush_tail) {
                if (results.empty()) {
                    first = this->network().next_frame();
                }
                const auto tail = this->network().flush();
                results.insert(results.end(), tail.begin(), tail.end());
            }
            PitchAnalysis analysis = decode(cfg, results, first);
            refine(analysis);
            if (cfg.flush_tail) {
                m_heard.clear();
                m_heard_start = 0;
            } else {
                forget();
            }
            this->store_current_analysis(analysis);

            std::vector<std::vector<double>> columns(2);
            columns[0].assign(analysis.frequencies.begin(), analysis.frequencies.end());
            columns[1].assign(analysis.confidence.begin(), analysis.confidence.end());

            output_type output = this->convert_result(columns, structure_info);
            output.metadata = input.metadata;
            output.facets = input.facets;
            output.facets.set(analysis);
            return output;
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::ComputeMatrix, "Pitch analysis failed: {}", e.what());
            output_type error_result;
            error_result.metadata = input.metadata;
            error_result.facets = input.facets;
            return error_result;
        }
    }

private:
    struct Outstanding {
        PitchAnalyzerConfig config;
        size_t first_frame { 0 };
        bool ends { false };
    };

    void hear(std::span<const float> samples)
    {
        m_heard.insert(m_heard.end(), samples.begin(), samples.end());
    }

    /** Drops the audio no frame still to come can read. */
    void forget()
    {
        constexpr size_t behind = 1056;
        const size_t next = this->network().next_frame() * SwiftF0Model::hop;
        const size_t keep = next > behind ? next - behind : 0;
        if (keep > m_heard_start) {
            const size_t drop = std::min(keep - m_heard_start, m_heard.size());
            m_heard.erase(m_heard.begin(), m_heard.begin() + static_cast<std::ptrdiff_t>(drop));
            m_heard_start += drop;
        }
    }

    void refine(PitchAnalysis& analysis) const
    {
        if (!analysis.config.refine) {
            return;
        }
        for (size_t i = 0; i < analysis.frequencies.size(); ++i) {
            if (analysis.positions[i] < m_heard_start) {
                continue;
            }
            analysis.frequencies[i] = static_cast<float>(Kinesis::Discrete::refine_fundamental(m_heard,
                analysis.positions[i] - m_heard_start, analysis.network_frequencies[i], SwiftF0Model::sample_rate,
                8, 60.0, analysis.config.refine_periods));
        }
    }

    static bool inside(const PitchAnalyzerConfig& config, uint32_t bin)
    {
        const auto frequency = static_cast<double>(SwiftF0Model::bin_frequency(bin));
        return frequency >= static_cast<float>(config.min_frequency) && frequency <= static_cast<float>(config.max_frequency);
    }

    /**
     * The pitch of a frame is the geometric mean of the frequencies of its highest score inside the limits and the
     * two beside it, weighted by the softmax of the three.
     */
    static PitchAnalysis decode(const PitchAnalyzerConfig& config, const std::vector<float>& results, size_t first_frame)
    {
        constexpr size_t bins = SwiftF0Model::bins;
        constexpr size_t width = SwiftF0Model::values_per_frame;

        std::array<bool, bins> allowed {};
        std::array<double, bins> logs {};
        for (uint32_t bin = 0; bin < bins; ++bin) {
            allowed[bin] = inside(config, bin);
            logs[bin] = std::log(static_cast<double>(SwiftF0Model::bin_frequency(bin)));
        }

        PitchAnalysis analysis;
        analysis.config = config;
        const size_t frames = results.size() / width;
        analysis.frequencies.reserve(frames);
        analysis.network_frequencies.reserve(frames);
        analysis.confidence.reserve(frames);
        analysis.positions.reserve(frames);

        for (size_t t = 0; t < frames; ++t) {
            const float* scores = results.data() + t * width;
            size_t overall = 0;
            size_t best = bins;
            for (size_t bin = 0; bin < bins; ++bin) {
                if (scores[bin] > scores[overall]) {
                    overall = bin;
                }
                if (allowed[bin] && (best == bins || scores[bin] > scores[best])) {
                    best = bin;
                }
            }

            double weight_sum = 0.0;
            double log_sum = 0.0;
            const size_t low = best > 0 ? best - 1 : best;
            const size_t high = std::min(best + 1, bins - 1);
            for (size_t bin = low; bin <= high; ++bin) {
                if (!allowed[bin]) {
                    continue;
                }
                const double weight = std::exp(static_cast<double>(scores[bin]) - static_cast<double>(scores[best]));
                weight_sum += weight;
                log_sum += weight * logs[bin];
            }

            analysis.network_frequencies.push_back(static_cast<float>(std::exp(log_sum / weight_sum)));
            analysis.frequencies.push_back(analysis.network_frequencies.back());
            analysis.confidence.push_back(allowed[overall] ? scores[bins] : 0.0F);
            analysis.positions.push_back((first_frame + t) * SwiftF0Model::hop);
        }
        return analysis;
    }

    std::optional<Outstanding> m_outstanding;
    std::vector<double> m_heard;
    size_t m_heard_start { 0 };
};

/// Standard pitch analyzer: DataVariant -> MatrixXd
using StandardPitchAnalyzer = PitchAnalyzer<std::vector<Kakshya::DataVariant>, Eigen::MatrixXd>;

/// Container pitch analyzer: SignalContainer -> MatrixXd
using ContainerPitchAnalyzer = PitchAnalyzer<std::shared_ptr<Kakshya::SignalSourceContainer>, Eigen::MatrixXd>;

} // namespace MayaFlux::Yantra
#include "PitchAnalyzer.describe.hpp"
