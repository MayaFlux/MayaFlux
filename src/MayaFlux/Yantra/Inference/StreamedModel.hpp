#pragma once

#include "MayaFlux/Yantra/Inference/Models/ModelRun.hpp"

/**
 * @file StreamedModel.hpp
 * @brief A model run over sound that arrives in parts, whether the library has a class for it or it comes from a file.
 */

namespace MayaFlux::Yantra {

/**
 * @struct StreamSource
 * @brief A graph with a stream declared, its weights, and which of its values are its answer.
 */
struct StreamSource {
    /** Name used in errors. */
    std::string name;
    InferenceGraph graph;
    /** What the graph reads from a checkpoint. Empty for one that holds its own. */
    Kakshya::TensorSet weights;
    /** Outputs or kept values, in the order StreamedModel gives them. */
    std::vector<InferenceGraph::Value> values;
    /** Floats one result has in the first of them. */
    size_t width { 1 };
};

/**
 * @brief Read a PyTorch export that gives one probability for each result.
 * @param path The .pt2 file.
 * @param stream How the model reads the sound. With context it starts every run from zero, without it its state is carried.
 *        With a hop_size of 0 all but max_results is worked out from the layers, as InferenceGraph::stream_settings does.
 * @throws std::invalid_argument When the file cannot run, the stream does not describe it, or its first output is of
 *         another shape, with the reason.
 */
[[nodiscard]] MAYAFLUX_API StreamSource read_voice_export(const std::string& path, const InferenceGraph::Stream& stream);

/**
 * @brief Read a PyTorch export that gives a row of pitch scores for each result, or one frequency in Hz.
 *
 * A second output of one value for each result is the confidence. Without one it is the
 * strongest score, after a softmax unless the scores are probabilities, worked out on the device.
 *
 * @param path The .pt2 file.
 * @param stream As for read_voice_export.
 * @param probabilities Whether the scores are probabilities already.
 * @return Its values are the scores, result after result, and the confidence.
 * @throws std::invalid_argument As read_voice_export, and for a frequency that comes without a confidence.
 */
[[nodiscard]] MAYAFLUX_API StreamSource read_pitch_export(
    const std::string& path, const InferenceGraph::Stream& stream, bool probabilities);

/**
 * @class StreamedModel
 * @brief Runs the graph of a StreamSource over samples given in parts of any size.
 *
 * process waits for its results. submit, ready and collect do not, and one submission is
 * outstanding at a time. record leaves the results on the device. It must not run on the
 * audio thread.
 */
class MAYAFLUX_API StreamedModel {
public:
    /** @brief The floats of each value of the source, result after result. */
    using Values = std::vector<std::vector<float>>;

    /**
     * @brief Upload the weights and prepare to run.
     * @param source The model. It is not kept.
     * @param recording Recording the model records into and whose compute isolation it follows. Null gives the model its own.
     * @throws std::invalid_argument When the graph declares no stream or a weight is missing.
     * @throws std::runtime_error When no device is available.
     */
    explicit StreamedModel(const StreamSource& source, std::shared_ptr<GpuDispatchRecorder> recording = nullptr);

    StreamedModel(const StreamedModel&) = delete;
    StreamedModel& operator=(const StreamedModel&) = delete;
    StreamedModel(StreamedModel&&) = delete;
    StreamedModel& operator=(StreamedModel&&) = delete;
    ~StreamedModel() = default;

    /** @brief Which values go to the host from now on, by their place in the source. All of them unless set. */
    void read_first(size_t count) noexcept { m_reads = std::min(count, m_values.size()); }

    /**
     * @brief Append samples and run every result they complete.
     * @param samples The samples after those of the last call.
     * @param end Also end the stream: its last results read silence, and the next samples start another.
     * @throws std::logic_error While a submission has not been collected.
     */
    [[nodiscard]] Values process(std::span<const float> samples, bool end = false);

    /**
     * @brief Run what the samples complete and submit, without waiting. At most the stream's max_results run.
     * @return False when an earlier submission has not been collected; the samples are then not taken.
     */
    [[nodiscard]] bool submit(std::span<const float> samples, bool end = false);

    /** @brief True when nothing is outstanding or the submission has completed. Never waits. */
    [[nodiscard]] bool ready() const { return m_run.ready(); }

    /** @brief The results of the outstanding submission once it has completed, which may be none. Never waits. */
    [[nodiscard]] std::optional<Values> collect();

    /**
     * @brief Record what the samples complete, without a submission. At most the stream's max_results run.
     * @return The number of results recorded.
     * @throws std::logic_error While a submission has not been collected.
     */
    [[nodiscard]] size_t record(std::span<const float> samples);

    /** @brief The samples followed by the silence that fills the hop they end in. */
    [[nodiscard]] std::vector<float> filled(std::span<const float> samples) const;

    /** @brief The device buffer of a value, by its place in the source. It exists from this call on and the next run writes it again. */
    [[nodiscard]] SharedSlot buffer(size_t value);

    /**
     * @brief What the latest run gave of a value, as a tensor on the device that later runs do not write over.
     *
     * For another model on the same kind of queue, or anything else that takes a tensor. Null before a run.
     */
    [[nodiscard]] std::shared_ptr<Kakshya::TensorContainer> tensor(size_t value) const;

    /** @brief Samples from one result to the next. */
    [[nodiscard]] size_t hop_size() const noexcept { return m_hop; }

    /** @brief Results the latest run left in the device buffers. */
    [[nodiscard]] size_t resident_count() const noexcept { return m_resident; }

    /** @brief Index in the stream of the first result the next run will give. 0 once a stream has ended. */
    [[nodiscard]] size_t next_result() const noexcept { return static_cast<size_t>(m_context.next_result()); }

    /** @brief Samples received after the last whole hop that gave a result. */
    [[nodiscard]] size_t pending() const noexcept;

    /** @brief Forget the stream and its state. Waits for an outstanding submission and discards its results. */
    void reset();

private:
    [[nodiscard]] size_t advance(std::span<const float> samples, bool end = false);
    void read_back(Values& into);

    ModelRun m_run;
    InferenceExecutionContext m_context;
    std::vector<InferenceGraph::Value> m_values;
    size_t m_reads {};
    size_t m_hop {};
    size_t m_received {};
    size_t m_resident {};
    bool m_ending { false };
};

} // namespace MayaFlux::Yantra
