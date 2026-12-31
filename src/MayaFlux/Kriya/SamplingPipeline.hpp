#pragma once

#include "BufferPipeline.hpp"

#include "MayaFlux/Buffers/Container/StreamSliceProcessor.hpp"
#include "MayaFlux/Kakshya/Source/StreamSlice.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Kakshya {
class DynamicSoundStream;
}

namespace MayaFlux::Buffers {
class AudioBuffer;
class BufferManager;
}

namespace MayaFlux::Kriya {

/**
 * @class SamplingPipeline
 * @brief Pipeline-coordinated polyphonic playback of a bounded audio stream.
 *
 * Owns a private AudioBuffer with a StreamSliceProcessor as its default
 * processor. The buffer is supplied to an output channel via BufferManager.
 * A BufferPipeline captures from the buffer at buffer rate with ON_CAPTURE
 * processing, driving process_default() each cycle. The root buffer's
 * ChannelProcessor mixes the result into output.
 *
 * Voices are activated and deactivated via play() and stop(), which
 * delegate to StreamSliceProcessor::bind/unbind. The pipeline runs
 * for the lifetime of the SamplingPipeline. Inactive voices contribute
 * silence with no read overhead. One-shot voices self-deactivate via
 * the processor's on_end callback.
 *
 * The pipeline and capture operation are exposed for further chaining:
 * lifecycle callbacks, branching, data-ready hooks, and strategy
 * selection are available through the standard BufferPipeline and
 * CaptureBuilder fluent interfaces before calling build().
 */
class MAYAFLUX_API SamplingPipeline : public std::enable_shared_from_this<SamplingPipeline> {
public:
    /**
     * @brief Begin construction with a loaded stream and output channel.
     * @param stream    Loaded DynamicSoundStream.
     * @param mgr       BufferManager for channel supply.
     * @param scheduler Scheduler for the internal BufferPipeline.
     * @param channel   Output channel index.
     * @param buf_size  Engine buffer size in frames.
     *
     * After construction, optionally call pipeline() and capture() to
     * configure the fluent chain, then call build() to start processing.
     * If build() is never called, the destructor is a no-op.
     */
    SamplingPipeline(
        std::shared_ptr<Kakshya::DynamicSoundStream> stream,
        Buffers::BufferManager& mgr,
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        uint32_t channel,
        uint32_t buf_size);

    ~SamplingPipeline();

    SamplingPipeline(const SamplingPipeline&) = delete;
    SamplingPipeline& operator=(const SamplingPipeline&) = delete;

    /**
     * @brief Access the internal pipeline for fluent configuration.
     *
     * Allows lifecycle callbacks, branching, strategy selection, and
     * additional operations before build().
     *
     * @code
     * sampler.pipeline()
     *     .with_strategy(ExecutionStrategy::STREAMING)
     *     .with_lifecycle(on_start, on_end)
     *     .branch_if(every_16, snapshot_branch);
     * @endcode
     */
    [[nodiscard]] BufferPipeline& pipeline();

    /**
     * @brief Access the capture operation builder for fluent configuration.
     *
     * Allows data-ready callbacks, windowed/circular modes, tagging,
     * and metadata before build().
     *
     * @code
     * sampler.capture()
     *     .on_data_ready([](auto& data, uint32_t cycle) { analyze(data); })
     *     .with_tag("lead_sampler");
     * @endcode
     */
    [[nodiscard]] CaptureBuilder& capture();

    /**
     * @brief Load a StreamSlice into a voice slot for later playback.
     *
     * Replaces any existing slice in the slot, and may be called while voices play.
     * Use slice() to mutate parameters of an already-loaded slot in place.
     *
     * @param index Voice index.
     * @param slice StreamSlice to load.
     * @return Reference to the loaded StreamSlice for further configuration.
     */
    Kakshya::StreamSlice& load(size_t index, Kakshya::StreamSlice slice)
    {
        m_processor->load(index, std::move(slice));
        return m_processor->slice(index);
    }

    /**
     * @brief Finalize configuration and start processing.
     *
     * Supplies the buffer to the output channel, chains the capture
     * operation into the pipeline, and starts execution at buffer rate.
     * Must be called before play(). Calling build() more than once
     * has no effect.
     */
    void build();

    /**
     * @brief Finalize configuration and start processing for a bounded duration.
     *
     * Converts milliseconds to pipeline cycles via sample rate and buffer size,
     * then starts execution for exactly that many cycles. When the cycle count
     * exhausts, the pipeline stops unconditionally regardless of voice state.
     * Any active voice is cut immediately with no fade or drain.
     *
     * Must not be called if build() has already been called.
     *
     * @param milliseconds Duration in milliseconds.
     */
    void build_for(uint64_t milliseconds);

    /**
     * @brief Stop and restart pipeline execution for a bounded duration.
     *
     * Stops any running pipeline execution, resets the cycle counter, and
     * restarts for the given duration. Hard-cuts all active voices at the
     * point of restart. Document as a destructive operation.
     *
     * @param milliseconds Duration in milliseconds.
     */
    void rebuild_for(uint64_t milliseconds);

    /**
     * @brief Keep this sampler for as long as a voice started by play() or play_continuous() sounds.
     *
     * Without it a sampler falls silent with its last holder. create_sampler() and a
     * TapSet set it. The sampler must be held by a shared_ptr.
     */
    void keep_while_playing() { m_kept = true; }

    /**
     * @brief Activate a voice, resetting its cursor to loop_start.
     * @param index Voice index.
     */
    void play(size_t index = 0);

    /**
     * @brief Load a slice into a voice slot and activate it immediately.
     *
     * Equivalent to load(index, slice) followed by play(index).
     * Requires build() to have been called first.
     *
     * @param index Voice index.
     * @param slice StreamSlice to load and activate.
     */
    void play(size_t index, Kakshya::StreamSlice slice);

    /**
     * @brief Activate a voice with looping enabled.
     * @param index Voice index.
     */
    void play_continuous(size_t index = 0);

    /**
     * @brief Load a slice into a voice slot and activate it with looping enabled.
     *
     * Sets looping on the slice before loading. Equivalent to setting
     * slice.looping = true, calling load(index, slice), then play_continuous(index).
     * Requires build() to have been called first.
     *
     * @param index Voice index.
     * @param slice StreamSlice to load and activate with looping.
     */
    void play_continuous(size_t index, Kakshya::StreamSlice slice);

    /**
     * @brief Restart a loaded voice from the start of its slice without reloading it.
     *
     * Unlike play(), nothing is allocated, so it suits starting voices often.
     * Region, speed, scale, looping, loop_count, time_map and source_channel
     * edited through slice() beforehand are picked up. The slice's stream cannot
     * change: use play() for that.
     *
     * @param index Voice index, already loaded.
     * @param offset Frames from the start of the next block at which the voice
     *        begins to sound. The voice, its time map and its envelope all begin
     *        on that frame. An offset past one block waits whole blocks.
     */
    void trigger(size_t index = 0, uint32_t offset = 0);

    /**
     * @brief Start a reading of a region on a voice from the pool: an idle one, else the one started longest ago.
     *
     * The pool is the voices loaded beforehand with load(), each carrying what every reading
     * shares (an envelope, a scale, a speed). Nothing is made or loaded here, so it can be
     * called as often as grains come, from the processing thread. A voice taken while it
     * sounds is cut, or faded out over set_release() frames.
     *
     * @code
     * for (size_t voice = 0; voice < 8; ++voice) {
     *     sampler->load(voice, sampler->slice_from_range(0, 2399).with_envelope(hann));
     * }
     * sampler->set_release(240);
     * sampler->start(sampler->slice_from_range(start, start + 2399).region, offset);
     * @endcode
     *
     * @param region Frames the voice reads.
     * @param offset As trigger().
     * @return The voice started, or nothing when none is loaded.
     */
    std::optional<size_t> start(const Kakshya::Region& region, uint32_t offset = 0);

    /**
     * @brief start() with the voice's scale set to a level.
     *
     * One reading on several outputs is a start on each output's sampler at its own
     * level, with the same offset; each sampler takes a voice of its own pool.
     *
     * @code
     * left->start(grain, offset, 0.8);
     * right->start(grain, offset, 0.3);
     * @endcode
     */
    std::optional<size_t> start(const Kakshya::Region& region, uint32_t offset, double level);

    /**
     * @brief Frames over which a voice taken by start() while it sounds fades out. See StreamSliceProcessor::set_release.
     */
    void set_release(uint32_t frames);

    /**
     * @brief Deactivate a voice.
     * @param index Voice index.
     */
    void stop(size_t index = 0);

    /**
     * @brief Where a voice is in its stream, as StreamSliceProcessor::position gives it.
     * @param index Voice index.
     * @return Nothing for a voice with no slice loaded.
     */
    [[nodiscard]] std::optional<uint64_t> position(size_t index = 0) const
    {
        return m_processor->position(index);
    }

    /**
     * @brief How far into its time map a voice has got, as StreamSliceProcessor::map_elapsed gives it.
     * @param index Voice index.
     * @return Nothing for a voice with no slice loaded.
     */
    [[nodiscard]] std::optional<uint64_t> map_elapsed(size_t index = 0) const
    {
        return m_processor->map_elapsed(index);
    }

    /**
     * @brief Construct a slice spanning the full stream.
     * @param index Slot identity.
     */
    [[nodiscard]] Kakshya::StreamSlice slice_from_stream(uint8_t index = 0) const
    {
        if (!m_stream) {
            MF_ERROR(Journal::Component::Kriya, Journal::Context::Configuration,
                "SamplingPipeline::slice_from_stream called with null stream");
            return {};
        }
        return Kakshya::StreamSlice::from_stream(m_stream, index);
    }

    /**
     * @brief Construct a slice spanning a frame sub-region.
     * @param start_frame Inclusive start frame.
     * @param end_frame   Inclusive end frame.
     * @param index       Slot identity.
     */
    [[nodiscard]] Kakshya::StreamSlice slice_from_range(
        uint64_t start_frame, uint64_t end_frame, uint8_t index = 0) const
    {

        if (!m_stream) {
            MF_ERROR(Journal::Component::Kriya, Journal::Context::Configuration,
                "SamplingPipeline::slice_from_range called with null stream");
            return {};
        }
        return Kakshya::StreamSlice::from_frame_range(m_stream, start_frame, end_frame, index);
    }

    /**
     * @brief Direct access to a voice's StreamSlice for configuration.
     *
     * The reference lasts until another slice is loaded into the voice. Playing the
     * voice again and loading other voices leave it valid.
     *
     * Configure stream, loop_start, loop_end, speed, scale before play().
     *
     * @code
     * sampler.slice(0).speed = 0.5;
     * sampler.slice(0).loop_start = 48000;
     * sampler.slice(0).loop_end   = 96000;
     * sampler.play(0);
     * @endcode
     *
     * @param index Voice index.
     */
    [[nodiscard]] Kakshya::StreamSlice& slice(size_t index);

    /**
     * @brief Get the internal AudioBuffer for direct manipulation.
     *
     * The buffer is supplied to the output channel and processed by the
     * pipeline. External processing or inspection is possible but should
     * be done with care to avoid conflicts with the pipeline's operations.
     *
     * @return Shared pointer to the internal AudioBuffer.
     */
    std::shared_ptr<Buffers::AudioBuffer> get_buffer() const { return m_buffer; }

    /**
     * @brief The processor whose slots are the voices, for a Kriya::slice_pattern over several outputs.
     */
    [[nodiscard]] const std::shared_ptr<Buffers::StreamSliceProcessor>& processor() const { return m_processor; }

    /**
     * @brief Get the underlying DynamicSoundStream.
     *
     * Exposes stream properties and allows construction of custom slices
     * outside of the provided StreamSliceProcessor interface.
     *
     * @return Shared pointer to the DynamicSoundStream.
     */
    std::shared_ptr<Kakshya::DynamicSoundStream> get_stream() const { return m_stream; }

private:
    std::shared_ptr<Kakshya::DynamicSoundStream> m_stream;
    std::shared_ptr<Buffers::AudioBuffer> m_buffer;
    std::shared_ptr<Buffers::StreamSliceProcessor> m_processor;
    Buffers::BufferManager& m_mgr;
    std::weak_ptr<Vruta::TaskScheduler> m_scheduler; ///< Weak, since its tasks hold this
    uint32_t m_channel;
    uint32_t m_buf_size;

    std::shared_ptr<BufferPipeline> m_pipeline;
    CaptureBuilder m_capture;
    bool m_built { false };
    bool m_kept { false };
    std::shared_ptr<std::atomic<bool>> m_watched { std::make_shared<std::atomic<bool>>(false) };

    /** @brief Start the task that holds this until its voices are silent, unless one runs. */
    void hold_until_silent();
};

} // namespace MayaFlux::Kriya
