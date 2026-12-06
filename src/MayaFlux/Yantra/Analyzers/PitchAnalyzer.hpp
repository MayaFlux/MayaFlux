#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"

#include "InferenceAnalyzer.hpp"
#include <Eigen/Dense>

#include "MayaFlux/Kinesis/Discrete/Analysis.hpp"
#include "MayaFlux/Kinesis/Discrete/Kernels.hpp"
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

    /** Weights file, read when the analyzer is built from its config. Ignored when it was built from tensors. */
    std::string weights_path { "data/tensors/swiftf0/weights.pt" };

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
    /**
     * Samples between the points of a finer contour than the network's frames, 0 for none. Each point reads the
     * network between its two frames and, with refine on, measures the audio there.
     */
    uint32_t refine_hop { 0 };
    /** Whole multiples of the pitch whose amplitude is measured in every frame, 0 for none. */
    uint32_t harmonics { 0 };
    /**
     * Pitches reported for every frame, from the peaks of the network's scores. 1 reports only the pitch. The
     * network was trained on one pitch at a time, so a second candidate is a possibility and not a second voice.
     */
    uint32_t candidates { 1 };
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
    /** Sample of each point of the finer contour, a multiple of refine_hop. Empty when that is 0. */
    std::vector<size_t> fine_positions;
    /** Pitch in Hz at each point of the finer contour. */
    std::vector<float> fine_frequencies;
    /** Confidence at each point of the finer contour, between those of the two frames beside it. */
    std::vector<float> fine_confidence;
    /**
     * Amplitude of the sinusoid at each multiple of the pitch, config.harmonics values per frame, the pitch
     * itself first. Multiples at or above Nyquist are 0.
     */
    std::vector<float> harmonic_amplitudes;
    /** Candidate pitches in Hz, config.candidates per frame, the strongest first, 0 where there are fewer. */
    std::vector<float> candidate_frequencies;
    /** Each candidate's score over the strongest one's, 1 for the first and 0 where there is none. */
    std::vector<float> candidate_strengths;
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
 * Built from a config it reads the weights at weights_path; it can also be
 * given tensors the caller holds. It is not in the default registry, since
 * its weights may not have been fetched; see InferenceAnalyzer for using it in
 * a grammar. It must not run on the audio thread.
 */
template <ComputeData InputType = std::vector<Kakshya::DataVariant>, ComputeData OutputType = Eigen::MatrixXd>
class PitchAnalyzer : public InferenceAnalyzer<SwiftF0Model, InputType, OutputType> {
public:
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;
    using base_type = InferenceAnalyzer<SwiftF0Model, InputType, OutputType>;
    using supports = Supports<PitchAnalyzerConfig>;
    using records = Supports<PitchAnalysis>;

    /**
     * @brief Construct from the weights file the config names.
     * @param config Analysis settings.
     * @throws std::runtime_error When there are no weights at config.weights_path.
     * @throws std::invalid_argument When diagnose refuses the config, or the network refuses the weights.
     */
    explicit PitchAnalyzer(PitchAnalyzerConfig config = {})
    {
        this->require(diagnose(config), "PitchAnalyzer");
        this->load(config.weights_path, "PitchAnalyzer");
        this->set_config(std::move(config));
    }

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
        if (this->follow(this->template config<PitchAnalyzerConfig>().weights_path, "PitchAnalyzer")) {
            reset();
        }
        const std::vector<float> taken(samples.begin(), samples.end());
        const size_t frames = this->network().record(taken);
        hear(taken);
        forget();
        m_last.reset();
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
            if (this->follow(cfg.weights_path, "PitchAnalyzer")) {
                reset();
            }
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
        measure(analysis);
        if (m_outstanding->ends) {
            m_heard.clear();
            m_heard_start = 0;
            m_last.reset();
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
        m_last.reset();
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

            if (this->follow(cfg.weights_path, "PitchAnalyzer")) {
                reset();
            }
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
            measure(analysis);
            if (cfg.flush_tail) {
                m_heard.clear();
                m_heard_start = 0;
                m_last.reset();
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
        constexpr size_t behind = 1056 + SwiftF0Model::hop;
        const size_t next = this->network().next_frame() * SwiftF0Model::hop;
        const size_t keep = next > behind ? next - behind : 0;
        if (keep > m_heard_start) {
            const size_t drop = std::min(keep - m_heard_start, m_heard.size());
            m_heard.erase(m_heard.begin(), m_heard.begin() + static_cast<std::ptrdiff_t>(drop));
            m_heard_start += drop;
        }
    }

    /** The pitch at a sample of the stream, sharpened from an estimate while its audio is held. */
    float refined(const PitchAnalyzerConfig& config, size_t position, float estimate) const
    {
        if (!config.refine || position < m_heard_start || !(estimate > 0.0F)) {
            return estimate;
        }
        return static_cast<float>(Kinesis::Discrete::refine_fundamental(m_heard, position - m_heard_start,
            estimate, SwiftF0Model::sample_rate, 8, 60.0, config.refine_periods));
    }

    /** Everything read from the audio rather than from the network. */
    void measure(PitchAnalysis& analysis)
    {
        const auto& config = analysis.config;
        for (size_t i = 0; i < analysis.frequencies.size(); ++i) {
            analysis.frequencies[i] = refined(config, analysis.positions[i], analysis.network_frequencies[i]);
        }
        for (size_t i = 0; i < analysis.candidate_frequencies.size(); ++i) {
            analysis.candidate_frequencies[i] = refined(
                config, analysis.positions[i / config.candidates], analysis.candidate_frequencies[i]);
        }
        measure_harmonics(analysis);
        measure_between(analysis);
    }

    void measure_harmonics(PitchAnalysis& analysis) const
    {
        const auto& config = analysis.config;
        if (config.harmonics == 0) {
            return;
        }
        constexpr double rate = SwiftF0Model::sample_rate;
        constexpr double longest = 2048.0;

        analysis.harmonic_amplitudes.assign(analysis.frequencies.size() * config.harmonics, 0.0F);
        std::vector<double> window;
        for (size_t i = 0; i < analysis.frequencies.size(); ++i) {
            const double pitch = analysis.frequencies[i];
            if (!(pitch > 0.0)) {
                continue;
            }
            const auto length = static_cast<size_t>(std::clamp(std::round(config.refine_periods * rate / pitch), 2.0, longest));
            const int64_t first = static_cast<int64_t>(analysis.positions[i]) - static_cast<int64_t>(length / 2)
                - static_cast<int64_t>(m_heard_start);
            window.assign(length, 0.0);
            for (size_t n = 0; n < length; ++n) {
                const int64_t at = first + static_cast<int64_t>(n);
                if (at >= 0 && at < static_cast<int64_t>(m_heard.size())) {
                    window[n] = m_heard[static_cast<size_t>(at)];
                }
            }
            for (uint32_t k = 0; k < config.harmonics && (k + 1) * pitch < rate / 2.0; ++k) {
                const std::array<double, 2> chosen { (k + 1) * pitch / rate, 1.0 };
                analysis.harmonic_amplitudes[i * config.harmonics + k]
                    = static_cast<float>(std::sqrt(std::max(0.0, Kinesis::Discrete::goertzel(window, chosen))));
            }
        }
    }

    /** The points of the finer contour up to each new frame, continuing from the frame before. */
    void measure_between(PitchAnalysis& analysis)
    {
        const size_t step = analysis.config.refine_hop;
        if (step == 0) {
            m_last.reset();
            return;
        }
        for (size_t i = 0; i < analysis.positions.size(); ++i) {
            const Frame now { .position = analysis.positions[i],
                .frequency = analysis.network_frequencies[i], .confidence = analysis.confidence[i] };
            const Frame before = m_last && m_last->position < now.position ? *m_last : now;
            size_t at = before.position == now.position
                ? (now.position + step - 1) / step * step
                : (before.position / step + 1) * step;
            for (; at <= now.position; at += step) {
                const float along = now.position == before.position
                    ? 1.0F
                    : static_cast<float>(at - before.position) / static_cast<float>(now.position - before.position);
                const float estimate = before.frequency * std::pow(now.frequency / before.frequency, along);
                analysis.fine_positions.push_back(at);
                analysis.fine_frequencies.push_back(refined(analysis.config, at, estimate));
                analysis.fine_confidence.push_back(std::lerp(before.confidence, now.confidence, along));
            }
            m_last = now;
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

            const auto around = [&](size_t centre) {
                double weight_sum = 0.0;
                double log_sum = 0.0;
                const size_t low = centre > 0 ? centre - 1 : centre;
                const size_t high = std::min(centre + 1, bins - 1);
                for (size_t bin = low; bin <= high; ++bin) {
                    if (!allowed[bin]) {
                        continue;
                    }
                    const double weight = std::exp(static_cast<double>(scores[bin]) - static_cast<double>(scores[centre]));
                    weight_sum += weight;
                    log_sum += weight * logs[bin];
                }
                return static_cast<float>(std::exp(log_sum / weight_sum));
            };

            analysis.network_frequencies.push_back(around(best));
            analysis.frequencies.push_back(analysis.network_frequencies.back());

            if (config.candidates > 1) {
                std::vector<size_t> peaks;
                for (size_t bin = 0; bin < bins; ++bin) {
                    if (bin != best && allowed[bin]
                        && (bin == 0 || scores[bin] > scores[bin - 1])
                        && (bin + 1 == bins || scores[bin] >= scores[bin + 1])) {
                        peaks.push_back(bin);
                    }
                }
                std::ranges::stable_sort(peaks, [scores](size_t a, size_t b) { return scores[a] > scores[b]; });
                peaks.insert(peaks.begin(), best);
                for (uint32_t k = 0; k < config.candidates; ++k) {
                    const bool present = k < peaks.size();
                    analysis.candidate_frequencies.push_back(present ? around(peaks[k]) : 0.0F);
                    analysis.candidate_strengths.push_back(present ? std::exp(scores[peaks[k]] - scores[best]) : 0.0F);
                }
            }

            analysis.confidence.push_back(allowed[overall] ? scores[bins] : 0.0F);
            analysis.positions.push_back((first_frame + t) * SwiftF0Model::hop);
        }
        return analysis;
    }

    struct Frame {
        size_t position { 0 };
        float frequency { 0.0F };
        float confidence { 0.0F };
    };

    std::optional<Frame> m_last;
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
