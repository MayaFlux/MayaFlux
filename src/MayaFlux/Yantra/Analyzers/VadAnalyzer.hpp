#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"

#include "InferenceAnalyzer.hpp"
#include <Eigen/Dense>

#include "MayaFlux/Yantra/Inference/Models/SileroVadModel.hpp"
#include "MayaFlux/Yantra/Inference/StreamedModel.hpp"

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
 * Silero fixes the chunk at 512 samples of 16 kHz audio, so the window and
 * hop of the base config are both 512 and are not settings. The analyzer does not
 * convert the input. Input at another rate is converted first, for example with
 * Kinesis::Discrete::Resampler.
 *
 * A model of your own, exported from PyTorch, takes the place of Silero when stream is set:
 * @code
 * VadAnalyzerConfig voice;
 * voice.weights_path = "my_vad.pt2";
 * voice.sample_rate = 8000;
 * voice.stream = InferenceGraph::Stream { .hop_size = 160, .after = 400 };
 * @endcode
 */
struct VadAnalyzerConfig : AnalyzerConfig {
    VadAnalyzerConfig()
    {
        const auto framing = SileroVadModel::framing();
        window_size = framing.chunk_samples;
        hop_size = framing.chunk_samples;
    }

    /** Silero's weights, or with stream set a .pt2 file. Read when the analyzer is built from its config, ignored when it was built from tensors. */
    std::string weights_path { "data/tensors/silero/silero_vad_16k.safetensors" };
    /** How the .pt2 file at weights_path reads sound. It takes one channel and its first output is one probability for each result. Nothing for Silero. */
    std::optional<InferenceGraph::Stream> stream;

    /**
     * Also run the partial chunk left at the end of each call, padded with zeros. Off for a stream, on for a whole clip.
     * With an exported model the stream ends there, and the next call starts another.
     */
    bool flush_tail { false };
    /**
     * Sample rate in Hz of the input. Silero runs at 16000 only, so any other value is refused. No file says what an
     * exported model runs at, and a wrong value here gives wrong probabilities without an error.
     */
    double sample_rate { static_cast<double>(SileroVadModel::framing().sample_rate) };
    /** Also read back Silero's recurrent output of every chunk, SileroVadModel::hidden_width values each. Refused with an exported model. */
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
    /** First and one past the last sample of each chunk, counted from the start of the stream. A chunk is one hop of the model. */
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
 * @brief Whether each chunk of a mono stream is voice activity, from a learned model.
 *
 * Where WaveformAnalyzer measures the shape of the waveform, this says what
 * the sound is: a sung note and a fan hum are as periodic as a vowel, and only
 * a learned model separates them from speech. The probabilities are the
 * network's own, before any thresholding.
 *
 * The analyzer is named for the task. It runs Silero VAD at 16 kHz in chunks of
 * 32 ms, or any PyTorch export that gives a probability for each hop, by
 * VadAnalyzerConfig::stream.
 *
 * submit, ready and collect run the same analysis without waiting, which is
 * what lets Kriya::Earshot hook the analyzer and poll it each frame. The
 * samples handed over must already be at the model's rate: sample_rate states it
 * and cannot detect it.
 *
 * The analyzer is a stream. The recurrent state, the samples the next chunk
 * still reads and any partial chunk persist between calls, so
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
class VadAnalyzer : public InferenceAnalyzer<StreamedModel, InputType, OutputType> {
public:
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;
    using base_type = InferenceAnalyzer<StreamedModel, InputType, OutputType>;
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
        load_model(config);
        this->set_config(std::move(config));
    }

    /**
     * @brief Construct from the network weights.
     * @param weights The tensors of the network. Silero VAD at 16 kHz is the one supported, as in silero_vad_16k.safetensors.
     * @param config Analysis settings.
     * @throws std::invalid_argument When diagnose refuses the config, or the weights are missing a tensor or one has the wrong shape.
     */
    explicit VadAnalyzer(Kakshya::TensorSet weights, VadAnalyzerConfig config = {})
    {
        this->require(diagnose(config), "VadAnalyzer");
        refuse_stream(config);
        run_silero(std::move(weights));
        this->set_config(std::move(config));
    }

    [[nodiscard]] ConfigRefs configs() const override
    {
        return this->stored_configs(supports {});
    }

    /**
     * @brief Why a config cannot be analysed.
     * @return The reason, empty when the config is usable: its sample_rate is the 16000 Hz Silero runs at, or any for an exported model.
     */
    [[nodiscard]] static std::string diagnose(const VadAnalyzerConfig& config)
    {
        if (config.stream) {
            if (!std::isfinite(config.sample_rate) || config.sample_rate <= 0.0) {
                return std::format("sample_rate {} is not a rate", config.sample_rate);
            }
            return config.keep_embeddings ? "keep_embeddings is of Silero's recurrent output, and an exported model has none to keep" : "";
        }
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
     * flush_tail does not apply. At most 4096 chunks run per call, or the
     * max_results of config.stream, so read the buffer before the next call.
     *
     * @param samples Mono samples at the model's rate, continuing the stream.
     * @return The number of chunks recorded.
     * @throws std::invalid_argument when the config cannot be analysed.
     */
    [[nodiscard]] size_t record(std::span<const float> samples)
    {
        follow_config();
        return this->model().record(samples);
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
            const auto& cfg = follow_config();
            DataStructureInfo structure_info;
            const auto channel = this->samples_of(data, structure_info);
            const std::span<const float> samples = channel.front();
            auto& model = this->model();
            model.read_first(cfg.keep_embeddings ? 2 : 1);
            const size_t first = model.next_result();
            if (!(cfg.flush_tail ? model.submit(model.filled(samples), cfg.stream.has_value()) : model.submit(samples))) {
                return false;
            }
            m_outstanding = Outstanding { .config = cfg, .first_chunk = first };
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
        auto values = this->m_model->collect();
        if (!values) {
            return std::nullopt;
        }
        VadAnalysis analysis = analysis_of(m_outstanding->config, std::move(*values), m_outstanding->first_chunk);
        m_outstanding.reset();
        this->store_current_analysis(analysis);
        return analysis;
    }

    /**
     * @brief Where the probabilities of the latest run are on the device, for a consumer on the same recording.
     */
    [[nodiscard]] SharedSlot probability_buffer()
    {
        return this->model().buffer(0);
    }

    /** @brief The probabilities of the latest run as a tensor on the device, which later runs do not write over. Null before a run. */
    [[nodiscard]] std::shared_ptr<Kakshya::TensorContainer> probability_tensor() const
    {
        return this->m_model ? this->m_model->tensor(0) : nullptr;
    }

    /** @brief Samples a chunk stands for: those Silero reads at once, or the hop of an exported model. */
    [[nodiscard]] size_t chunk_size() const noexcept { return m_hop; }

    /**
     * @brief Where Silero's recurrent output of the latest run is on the device, SileroVadModel::hidden_width values per chunk.
     * @return Empty for an exported model.
     */
    [[nodiscard]] SharedSlot hidden_buffer()
    {
        return this->model().buffer(1);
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
            const auto& cfg = follow_config();
            DataStructureInfo structure_info;
            const auto channel = this->samples_of(input, structure_info);
            const std::span<const float> samples = channel.front();

            auto& model = this->model();
            model.read_first(cfg.keep_embeddings ? 2 : 1);
            const size_t first = model.next_result();
            const VadAnalysis analysis = analysis_of(cfg,
                cfg.flush_tail ? model.process(model.filled(samples), cfg.stream.has_value()) : model.process(samples), first);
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
    struct Outstanding {
        VadAnalyzerConfig config;
        size_t first_chunk { 0 };
    };

    /** What the model in use was read from. */
    struct Loaded {
        std::string path;
        std::optional<InferenceGraph::Stream> stream;

        bool operator==(const Loaded&) const = default;
    };

    void refuse_stream(const VadAnalyzerConfig& config) const
    {
        this->require(config.stream ? "stream describes a .pt2 file, and the analyzer was built from tensors" : "", "VadAnalyzer");
    }

    void run(StreamSource source)
    {
        this->make_with([held = std::make_shared<const StreamSource>(std::move(source))](std::shared_ptr<GpuDispatchRecorder> recording) {
            return std::make_unique<StreamedModel>(*held, std::move(recording));
        });
    }

    void run_silero(Kakshya::TensorSet weights)
    {
        this->require(SileroVadModel::diagnose(weights), "VadAnalyzer");
        const auto& graph = SileroVadModel::graph();
        run({ .name = "VadAnalyzer", .graph = graph, .weights = std::move(weights), .values = { graph.outputs().front(), graph.kept().front() }, .width = 1 });
    }

    void load_model(const VadAnalyzerConfig& config)
    {
        if (config.stream) {
            auto source = read_voice_export(config.weights_path, *config.stream);
            m_hop = source.graph.streamed()->settings.hop_size;
            run(std::move(source));
        } else {
            run_silero(read_weight_file(config.weights_path, "VadAnalyzer"));
            m_hop = SileroVadModel::chunk_samples;
        }
        m_loaded = Loaded { .path = config.weights_path, .stream = config.stream };
    }

    /** The config, once it is checked and the model it names is the one in use. */
    const VadAnalyzerConfig& follow_config()
    {
        const auto& config = this->template config<VadAnalyzerConfig>();
        this->require(diagnose(config), "VadAnalyzer");
        if (!m_loaded) {
            refuse_stream(config);
        } else if (*m_loaded != Loaded { .path = config.weights_path, .stream = config.stream }) {
            load_model(config);
            reset();
        }
        return config;
    }

    VadAnalysis analysis_of(const VadAnalyzerConfig& config, StreamedModel::Values values, size_t first) const
    {
        VadAnalysis analysis;
        analysis.config = config;
        analysis.probabilities = std::move(values[0]);
        if (values.size() > 1) {
            analysis.embeddings = std::move(values[1]);
        }
        const size_t hop = m_hop;
        analysis.chunk_positions.reserve(analysis.probabilities.size());
        for (size_t i = 0; i < analysis.probabilities.size(); ++i) {
            analysis.chunk_positions.emplace_back((first + i) * hop, (first + i + 1) * hop);
        }
        return analysis;
    }

    std::optional<Loaded> m_loaded;
    size_t m_hop { SileroVadModel::chunk_samples };
    std::optional<Outstanding> m_outstanding;
};

/// Standard VAD analyzer: DataVariant -> MatrixXd
using StandardVadAnalyzer = VadAnalyzer<std::vector<Kakshya::DataVariant>, Eigen::MatrixXd>;

/// Container VAD analyzer: SignalContainer -> MatrixXd
using ContainerVadAnalyzer = VadAnalyzer<std::shared_ptr<Kakshya::SignalSourceContainer>, Eigen::MatrixXd>;

} // namespace MayaFlux::Yantra
#include "VadAnalyzer.describe.hpp"
