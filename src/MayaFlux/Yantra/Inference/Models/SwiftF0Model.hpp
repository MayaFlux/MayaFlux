#pragma once

#include "MayaFlux/Kakshya/NDData/Tensor.hpp"
#include "MayaFlux/Yantra/Executors/GpuResourceManager.hpp"
#include "MayaFlux/Yantra/Inference/InferenceGraph.hpp"

/**
 * @file SwiftF0Model.hpp
 * @brief The SwiftF0 pitch network run on the GPU, one pitch distribution and confidence per 16 ms.
 */

namespace MayaFlux::Yantra {

/**
 * @class SwiftF0Model
 * @brief SwiftF0 at 16 kHz as a stream: samples in, one frame of pitch scores and a confidence every 256 samples.
 *
 * Built from the weights.pt of lars76/swift-f0-training. Three spectrograms
 * with windows of 1024, 2048 and 512 samples are mapped onto 128 log spaced
 * rows, and small convolutions along frequency and time turn them into 95
 * pitch scores from 46.875 to 2093.75 Hz and one confidence that a pitched
 * sound is present. Any pitched sound counts, not only a voice. The network
 * does not normalise the level and does not gate silence.
 *
 * Frame t is centred on sample t * hop. It depends on the audio around it on
 * both sides, so it is returned only once lookahead_samples after its centre
 * have arrived, 176 ms. Splitting a signal into calls of any size gives the
 * same frames as one call. flush ends the stream: it returns the frames still
 * held, reading silence past the end, and the next call starts a new stream.
 *
 * Results hold values_per_frame floats per frame: the 95 pitch scores before
 * any softmax, then the confidence, 0 to 1. A PitchAnalyzer decodes the scores
 * to Hz. It runs on native float and must not run on the audio thread.
 */
class MAYAFLUX_API SwiftF0Model {
public:
    /** Sample rate in Hz the network was trained and runs at. */
    static constexpr uint32_t sample_rate = 16000;
    /** Samples between the centres of successive frames. */
    static constexpr uint32_t hop = 256;
    /** Pitch scores per frame. */
    static constexpr uint32_t bins = 95;
    /** Floats per frame in a result: the scores, then the confidence. */
    static constexpr uint32_t values_per_frame = bins + 1;
    /** Samples after a frame's centre that must have arrived before it is returned. */
    static constexpr uint32_t lookahead_samples = 2816;

    /**
     * @brief The frequency in Hz a pitch score stands for.
     * @param bin 0 to bins - 1, from 46.875 Hz to 2093.75 Hz on a logarithmic scale.
     */
    [[nodiscard]] static float bin_frequency(uint32_t bin) noexcept;

    /**
     * @brief Check that a tensor set holds the weights the network needs.
     * @return Empty when usable, otherwise the first missing tensor or shape mismatch.
     */
    [[nodiscard]] static std::string diagnose(const Kakshya::TensorSet& weights);

    /**
     * @brief The model as a graph that holds its weights, with its stream declared.
     *
     * Its outputs are the scores, bins for each frame, and the confidence.
     *
     * @param weights A set that diagnose accepts.
     * @throws std::invalid_argument When diagnose rejects the set, or a tensor cannot become float32.
     */
    [[nodiscard]] static InferenceGraph graph(const Kakshya::TensorSet& weights);

    /**
     * @brief Upload the weights and prepare the GPU resources.
     * @param weights A set that diagnose accepts, as IOManager::load_tensors reads weights.pt.
     * @throws std::invalid_argument When diagnose rejects the set, or a tensor cannot become float32. Raised before any device is touched.
     * @throws std::runtime_error When no device is available.
     */
    explicit SwiftF0Model(const Kakshya::TensorSet& weights);

    /**
     * @brief As above, appending to a recording the caller shares with other work.
     * @param weights A set that diagnose accepts.
     * @param recording Recording the model records into and whose compute isolation it follows. Null gives the model its own.
     */
    SwiftF0Model(const Kakshya::TensorSet& weights, std::shared_ptr<GpuDispatchRecorder> recording);
    ~SwiftF0Model();

    SwiftF0Model(const SwiftF0Model&) = delete;
    SwiftF0Model& operator=(const SwiftF0Model&) = delete;
    SwiftF0Model(SwiftF0Model&&) = delete;
    SwiftF0Model& operator=(SwiftF0Model&&) = delete;

    /**
     * @brief Append samples and run every frame they complete.
     * @param samples Mono samples at 16 kHz, continuing the previous call.
     * @return values_per_frame floats for each completed frame, in order. Empty while none is complete.
     */
    [[nodiscard]] std::vector<float> process(std::span<const float> samples);

    /**
     * @brief End the stream and run the frames still held.
     *
     * A stream of n samples has n / hop frames in all, and one when it is
     * shorter than a hop. The model is reset afterwards.
     */
    [[nodiscard]] std::vector<float> flush();

    /**
     * @brief Run what the samples complete and submit, without waiting.
     *
     * Poll ready, then collect. One submission is outstanding at a time, and
     * process, record and flush are refused while one is. At most 512 frames
     * run per call and the rest stay pending for the next.
     *
     * @param samples Mono samples at 16 kHz, continuing the previous call.
     * @param flush_tail Also end the stream. With more than 512 frames left it ends on the later call that runs the last.
     * @return False when an earlier submission has not been collected; the samples are then not taken.
     */
    [[nodiscard]] bool submit(std::span<const float> samples, bool flush_tail = false);

    /** @brief True when nothing is outstanding or the submission has completed. Never waits. */
    [[nodiscard]] bool ready() const;

    /**
     * @brief The frames of the outstanding submission, once it has completed.
     * @return As process returns them, which may be none. Nothing when nothing is
     *         outstanding or it has not completed. Never waits.
     */
    [[nodiscard]] std::optional<std::vector<float>> collect();

    /**
     * @brief Run the frames the samples complete, leaving the results on the device.
     *
     * Recorded into the model's recording without a submission, for a consumer
     * on the same recording. At most 512 frames run per call.
     *
     * @return The number of frames recorded.
     */
    [[nodiscard]] size_t record(std::span<const float> samples);

    /**
     * @brief The device buffer of the confidences, one float32 per frame of the latest run.
     *
     * It exists from this call on, follows the model when it grows and is
     * overwritten by the next run.
     */
    [[nodiscard]] SharedSlot confidence_buffer();

    /** @brief As confidence_buffer, for the pitch scores: bins float32 per frame, frame after frame. */
    [[nodiscard]] SharedSlot score_buffer();

    /** @brief Frames the latest run left in the device buffers. */
    [[nodiscard]] size_t resident_count() const noexcept;

    /** @brief Index in the stream of the first frame the next run will give. */
    [[nodiscard]] size_t next_frame() const noexcept;

    /**
     * @brief Forget the stream and start a new one.
     *
     * Waits for an outstanding submission and discards its result.
     */
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace MayaFlux::Yantra
