#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"

#include "InferenceAnalyzer.hpp"
#include <Eigen/Dense>

#include "MayaFlux/Yantra/Inference/Models/SileroVadModel.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

/**
 * @file VadAnalyzer.hpp
 * @brief Voice activity probability per 32 ms chunk from a learned network, run on the GPU.
 */

namespace MayaFlux::Yantra {

/**
 * @struct VadAnalyzerConfig
 * @brief Settings of a VadAnalyzer.
 *
 * The network fixes the chunk at 512 samples of 16 kHz audio, so the window and
 * hop of the base config are both 512 and are not settings. sample_rate states
 * the rate of the input and exists so that a wrong one is refused with its
 * reason instead of giving wrong probabilities: the analyzer does not convert.
 * Input at another rate is converted first, for example with
 * Kinesis::Discrete::Resampler.
 */
struct VadAnalyzerConfig : AnalyzerConfig {
    VadAnalyzerConfig()
    {
        const auto framing = SileroVadModel::framing();
        window_size = framing.chunk_samples;
        hop_size = framing.chunk_samples;
    }

    /** Weights file, read when the analyzer is built from its config. Ignored when it was built from tensors. */
    std::string weights_path { "data/tensors/silero/silero_vad_16k.safetensors" };

    /** Also run the partial chunk left at the end of each call, padded with zeros. Off for a stream, on for a whole clip. */
    bool flush_tail { false };
    /** Sample rate in Hz of the input. The network runs at 16000 only, so any other value is refused. */
    double sample_rate { static_cast<double>(SileroVadModel::framing().sample_rate) };
    /** Also read back the network's recurrent output of every chunk, SileroVadModel::hidden_width values each. */
    bool keep_embeddings { false };
};

MF_DESCRIBE(VadAnalyzerConfig)

/**
 * @struct VadAnalysis
 * @brief Analysis result of a VadAnalyzer.
 */
struct VadAnalysis {
    /** Settings the analysis was produced under. */
    VadAnalyzerConfig config;
    /** Speech probability of each chunk completed by this call, 0 to 1. */
    std::vector<float> probabilities;
    /** First and one past the last sample of each chunk, counted from the start of the stream. */
    std::vector<std::pair<size_t, size_t>> chunk_positions;
    /**
     * Recurrent output of the network for each chunk, SileroVadModel::hidden_width values each, kept on request.
     * It is what the probability is derived from; the network was trained only to tell speech from other sound.
     */
    std::vector<float> embeddings;
};

MF_DESCRIBE(VadAnalysis)

/**
 * @class VadAnalyzer
 * @brief Whether each 32 ms chunk of a mono 16 kHz stream is voice activity, from a learned network.
 *
 * Where WaveformAnalyzer measures the shape of the waveform, this says what
 * the sound is: a sung note and a fan hum are as periodic as a vowel, and only
 * a learned model separates them from speech. The probabilities are the
 * network's own, before any thresholding.
 *
 * The analyzer is named for the task. Today it runs one network, Silero VAD at
 * 16 kHz, recognised by its tensors; weights for any other network are
 * rejected with the reason.
 *
 * submit, ready and collect run the same analysis without waiting, which is
 * what lets Kriya::Earshot hook the analyzer and poll it each frame. The
 * samples handed over must already be 16 kHz: sample_rate states the rate and
 * cannot detect it.
 *
 * The analyzer is a stream. The recurrent state, the 64 samples of context
 * before the next chunk and any partial chunk persist between calls, so
 * successive calls continue one signal. Call reset for a new one. For a whole
 * clip, set flush_tail so the final partial chunk is run too. One channel only.
 *
 * Built from a config it reads the weights at weights_path; it can also be
 * given tensors the caller holds. The network runs in native float on the vulkan
 * target and has no CPU twin. It is not in the default registry, since its
 * weights may not have been fetched; see InferenceAnalyzer for using it in a
 * grammar. Its result arrives a chunk late, so it must not run on the audio
 * thread.
 */
template <ComputeData InputType = std::vector<Kakshya::DataVariant>, ComputeData OutputType = Eigen::MatrixXd>
class VadAnalyzer : public InferenceAnalyzer<SileroVadModel, InputType, OutputType> {
public:
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;
    using base_type = InferenceAnalyzer<SileroVadModel, InputType, OutputType>;
    using supports = Supports<VadAnalyzerConfig>;
    using records = Supports<VadAnalysis>;

    /**
     * @brief Construct from the weights file the config names.
     * @param config Analysis settings.
     * @throws std::runtime_error When there are no weights at config.weights_path.
     * @throws std::invalid_argument When diagnose refuses the config, or the network refuses the weights.
     */
    explicit VadAnalyzer(VadAnalyzerConfig config = {})
    {
        this->require(diagnose(config), "VadAnalyzer");
        this->load(config.weights_path, "VadAnalyzer");
        this->set_config(std::move(config));
    }

    /**
     * @brief Construct from the network weights.
     * @param weights The tensors of the network. Silero VAD at 16 kHz is the one supported, as in silero_vad_16k.safetensors.
     * @param config Analysis settings.
     * @throws std::invalid_argument When diagnose refuses the config, or the weights are missing a tensor or one has the wrong shape.
     */
    explicit VadAnalyzer(const Kakshya::TensorSet& weights, VadAnalyzerConfig config = {})
    {
        this->require(diagnose(config), "VadAnalyzer");
        this->adopt(weights, "VadAnalyzer");
        this->set_config(std::move(config));
    }

    [[nodiscard]] ConfigRefs configs() const override
    {
        return this->stored_configs(supports {});
    }

    /**
     * @brief Why a config cannot be analysed.
     * @return The reason, empty when the config is usable: its sample_rate is the 16000 Hz the network runs at.
     */
    [[nodiscard]] static std::string diagnose(const VadAnalyzerConfig& config)
    {
        const auto framing = SileroVadModel::framing();
        if (config.sample_rate != static_cast<double>(framing.sample_rate)) {
            return std::format("sample_rate {} is not the {} Hz the network runs at; convert the input first, for example with Kinesis::Discrete::Resampler",
                config.sample_rate, framing.sample_rate);
        }
        return {};
    }

    /**
     * @brief Type-safe speech probability analysis
     */
    VadAnalysis analyze_speech(const input_type& data)
    {
        auto result = this->analyze_data(data);
        return safe_any_cast_or_throw<VadAnalysis>(result);
    }

    VadAnalysis analyze_speech(const InputType& data)
    {
        return this->analyze_speech(input_type { data });
    }

    [[nodiscard]] VadAnalysis get_speech_analysis() const
    {
        return safe_any_cast_or_throw<VadAnalysis>(this->get_current_analysis());
    }

    /**
     * @brief Run every chunk the samples complete without waiting for the result.
     *
     * The probabilities stay on the device, in probability_buffer, and are
     * recorded into the analyzer's recording without a submission. A consumer
     * on the same recording, such as an IntervalExtractor, reads them in place
     * and submits. Whole chunks only: a partial chunk stays pending, and
     * flush_tail does not apply. At most 4096 chunks run per call, so read the
     * buffer before the next call.
     *
     * @param samples Mono samples at 16 kHz, continuing the stream.
     * @return The number of chunks recorded.
     * @throws std::invalid_argument when the config cannot be analysed.
     */
    [[nodiscard]] size_t record(std::span<const float> samples)
    {
        const auto& cfg = this->template config<VadAnalyzerConfig>();
        this->require(diagnose(cfg), "VadAnalyzer");
        if (this->follow(cfg.weights_path, "VadAnalyzer")) {
            reset();
        }
        const size_t chunks = this->network().record(samples);
        m_chunks_done += chunks;
        return chunks;
    }

    /**
     * @brief Start the analysis of the samples without waiting for it.
     *
     * Continues the same stream as analyze_speech, flush_tail and
     * keep_embeddings included. Poll ready, then collect. One submission is
     * outstanding at a time.
     *
     * @return False when an earlier submission has not been collected, or the input could not be submitted.
     */
    bool submit(const input_type& data)
    {
        if (m_outstanding) {
            return false;
        }
        try {
            const auto& cfg = this->template config<VadAnalyzerConfig>();
            this->require(diagnose(cfg), "VadAnalyzer");
            DataStructureInfo structure_info;
            const auto samples = this->samples_of(data, structure_info);
            if (this->follow(cfg.weights_path, "VadAnalyzer")) {
                reset();
            }
            this->network().keep_hidden(cfg.keep_embeddings);
            if (!this->network().submit(samples, cfg.flush_tail)) {
                return false;
            }
            m_outstanding = cfg;
            return true;
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::ComputeMatrix, "Voice activity submit failed: {}", e.what());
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
    [[nodiscard]] std::optional<VadAnalysis> collect()
    {
        if (!m_outstanding) {
            return std::nullopt;
        }
        auto probabilities = this->m_model->collect();
        if (!probabilities) {
            return std::nullopt;
        }
        VadAnalysis analysis;
        analysis.config = *m_outstanding;
        analysis.probabilities = std::move(*probabilities);
        analysis.embeddings = this->m_model->take_hidden();
        place_chunks(analysis);
        m_outstanding.reset();
        this->store_current_analysis(analysis);
        return analysis;
    }

    /**
     * @brief Where the probabilities of the latest run are on the device, for a consumer on the same recording.
     */
    [[nodiscard]] SharedSlot probability_buffer()
    {
        return this->network().probability_buffer();
    }

    /**
     * @brief Where the network's recurrent output of the latest run is on the device, SileroVadModel::hidden_width values per chunk.
     */
    [[nodiscard]] SharedSlot hidden_buffer()
    {
        return this->network().hidden_buffer();
    }

    /** @brief Probabilities the latest run left in probability_buffer. */
    [[nodiscard]] size_t resident_count() const noexcept
    {
        return this->m_model ? this->m_model->resident_count() : 0;
    }

    /**
     * @brief Start a new signal: forget the recurrent state, the context and any partial chunk.
     */
    void reset()
    {
        if (this->m_model) {
            this->m_model->reset();
        }
        m_outstanding.reset();
        m_chunks_done = 0;
    }

    [[nodiscard]] AnalysisType get_analysis_type() const override
    {
        return AnalysisType::CUSTOM;
    }

    [[nodiscard]] std::string get_name() const override
    {
        return "VadAnalyzer";
    }

protected:
    output_type analyze_implementation(const input_type& input) override
    {
        try {
            const auto& cfg = this->template config<VadAnalyzerConfig>();
            this->require(diagnose(cfg), "VadAnalyzer");

            DataStructureInfo structure_info;
            const auto samples = this->samples_of(input, structure_info);

            VadAnalysis analysis;
            analysis.config = cfg;
            if (this->follow(cfg.weights_path, "VadAnalyzer")) {
                reset();
            }
            this->network().keep_hidden(cfg.keep_embeddings);
            analysis.probabilities = this->network().process(samples);
            if (cfg.flush_tail) {
                const auto tail = this->network().flush();
                analysis.probabilities.insert(analysis.probabilities.end(), tail.begin(), tail.end());
            }
            analysis.embeddings = this->network().take_hidden();

            place_chunks(analysis);

            this->store_current_analysis(analysis);

            std::vector<std::vector<double>> channel_values(1);
            channel_values[0].assign(analysis.probabilities.begin(), analysis.probabilities.end());

            output_type output = this->convert_result(channel_values, structure_info);
            output.metadata = input.metadata;
            output.facets = input.facets;
            output.facets.set(analysis);
            return output;
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::ComputeMatrix, "Voice activity analysis failed: {}", e.what());
            output_type error_result;
            error_result.metadata = input.metadata;
            error_result.facets = input.facets;
            return error_result;
        }
    }

private:
    void place_chunks(VadAnalysis& analysis)
    {
        analysis.chunk_positions.reserve(analysis.probabilities.size());
        for (size_t i = 0; i < analysis.probabilities.size(); ++i) {
            const size_t start = (m_chunks_done + i) * SileroVadModel::chunk_samples;
            analysis.chunk_positions.emplace_back(start, start + SileroVadModel::chunk_samples);
        }
        m_chunks_done += analysis.probabilities.size();
    }

    std::optional<VadAnalyzerConfig> m_outstanding;
    size_t m_chunks_done { 0 };
};

/// Standard VAD analyzer: DataVariant -> MatrixXd
using StandardVadAnalyzer = VadAnalyzer<std::vector<Kakshya::DataVariant>, Eigen::MatrixXd>;

/// Container VAD analyzer: SignalContainer -> MatrixXd
using ContainerVadAnalyzer = VadAnalyzer<std::shared_ptr<Kakshya::SignalSourceContainer>, Eigen::MatrixXd>;

} // namespace MayaFlux::Yantra
#include "VadAnalyzer.describe.hpp"
