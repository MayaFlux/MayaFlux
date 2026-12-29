#pragma once

#include "SoundStreamContainer.hpp"

#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"

namespace MayaFlux::IO {
class SoundFileReader;
}

namespace MayaFlux::Kakshya {

/**
 * @class DynamicSoundStream
 * @brief Dynamic capacity streaming audio container with automatic resizing and circular buffering.
 *
 * DynamicSoundStream extends SoundStreamContainer to provide dynamic capacity management
 * for real-time audio streaming scenarios where the buffer size cannot be predetermined.
 * It combines the full functionality of SoundStreamContainer with:
 *
 * **Key Features:**
 * - **Dynamic Resizing**: Automatically expands capacity when writing beyond current bounds
 * - **Circular Buffering**: Optional fixed-size circular buffer mode for continuous streaming
 * - **Buffer-Sized Operations**: Optimized read/write operations using buffer-sized chunks
 * - **Capacity Management**: Manual control over buffer allocation and expansion strategies
 * - **Real-time Safe**: Lock-free operations where possible for audio thread compatibility
 *
 * **Use Cases:**
 * - Real-time audio recording with unknown duration
 * - Streaming buffers that grow dynamically during playback
 * - Circular delay lines and feedback systems
 * - Live audio processing with variable latency requirements
 * - Audio looping and granular synthesis applications
 *
 * **Memory Management:**
 * The container supports two primary modes:
 * 1. **Linear Mode**: Automatically expands as data is written, suitable for recording
 * 2. **Circular Mode**: Fixed-size buffer that wraps around, ideal for delay effects
 *
 * **Thread Safety:**
 * Inherits full thread safety from SoundStreamContainer including shared/exclusive locks
 * for concurrent read/write access and atomic state management for processing coordination.
 *
 * **Integration:**
 * Fully compatible with the MayaFlux processing ecosystem including DataProcessor implementations,
 * region-based operations, buffer manager integration, and sample-accurate timing.
 *
 * @note When auto-resize is enabled, write operations may trigger memory allocation.
 *       For real-time audio threads, consider pre-allocating capacity or using circular mode.
 *
 * @warning Circular mode discards old data when capacity is exceeded. Ensure appropriate
 *          capacity sizing for your use case to prevent data loss.
 */
class MAYAFLUX_API DynamicSoundStream : public SoundStreamContainer {
public:
    /**
     * @brief Construct a DynamicSoundStream with specified audio parameters.
     * @param sample_rate Sample rate in Hz for temporal calculations and timing
     * @param num_channels Number of audio channels (typically 1=mono, 2=stereo)
     */
    DynamicSoundStream(uint32_t sample_rate = 48000, uint32_t num_channels = 2);

    /**
     * @brief Write audio frame data to the container with automatic capacity management.
     * @param data Span of interleaved audio samples to write
     * @param start_frame Frame index where writing begins (default: 0). Use append_frames to write at the end.
     * @param channel Channel index for planar data (default: 0)
     * @return Number of frames actually written
     */
    uint64_t write_frames(std::span<const double> data, uint64_t start_frame = 0, uint32_t channel = 0);
    uint64_t write_frames(std::vector<std::span<const double>> data, uint64_t start_frame = 0);

    /**
     * @brief Write one channel at its write head and advance the head.
     *
     * Linear mode appends after the last frame written, growing the stream if
     * auto-resize is on. Circular mode wraps at capacity and overwrites the
     * oldest frames; a block larger than the capacity keeps only its newest
     * frames. Each channel has its own head, so writing every channel of a
     * stream once per cycle keeps them aligned.
     *
     * @param data Samples for one channel.
     * @param channel Channel to write.
     * @return Number of frames written.
     */
    uint64_t append_frames(std::span<const double> data, uint32_t channel = 0);

    /**
     * @brief Copy the most recent frames into a new stream, oldest first.
     *
     * Reads back from channel 0's write head, so it is meant for streams filled
     * with append_frames. A ring is unrolled across its wrap; frames from before
     * the first write are silence. The copy is independent of this stream.
     *
     * @param frames Frames to keep, capped at the ring capacity, or at the frames
     *        written for a linear stream.
     * @return New stream with the same rate and channels, or null if empty.
     */
    [[nodiscard]] std::shared_ptr<DynamicSoundStream> snapshot(uint64_t frames) const;

    /**
     * @brief Index of the next frame append_frames will write for a channel.
     *
     * In a full ring this is also the oldest frame. Writes made with
     * write_frames do not move it.
     */
    [[nodiscard]] uint64_t get_write_head(uint32_t channel = 0) const
    {
        return channel < m_write_heads.size() ? m_write_heads[channel] : 0;
    }

    /**
     * @brief Read audio frames using sequential reading with automatic position management.
     * @param output Span to fill with interleaved audio data
     * @param count Maximum number of frames to read
     * @return Number of frames actually read (may be less than requested)
     */
    inline uint64_t read_frames(std::span<double> output, uint64_t count)
    {
        return read_sequential(output, count);
    }

    /**
     * @brief Enable or disable automatic capacity expansion during write operations.
     * @param enable True to enable auto-resize, false to disable
     */
    inline void set_auto_resize(bool enable) { m_auto_resize = enable; }

    /**
     * @brief Check if automatic capacity expansion is currently enabled.
     * @return True if auto-resize is enabled, false otherwise
     */
    inline bool get_auto_resize() const { return m_auto_resize; }

    /**
     * @brief Pre-allocate capacity for the specified number of frames.
     * Essential for real-time scenarios where allocation delays are unacceptable.
     * @param required_frames Minimum number of frames the container should hold
     */
    void ensure_capacity(uint64_t required_frames);

    /**
     * @brief Enable circular buffer mode with fixed capacity.
     * Writes wrap around at capacity boundary, potentially overwriting older data.
     * @param capacity Fixed number of frames the circular buffer can hold
     */
    void enable_circular_buffer(uint64_t capacity);

    /**
     * @brief Disable circular buffer mode and return to linear operation.
     * Preserves all current data and restores auto-resize behavior.
     */
    void disable_circular_buffer();

    /**
     * @brief Check if the container is currently operating in circular buffer mode.
     * @return True if circular mode is active, false if in linear mode
     */
    bool is_circular() const { return m_is_circular; }

    /**
     * @brief Get the fixed capacity of the circular buffer if enabled.
     * @return Capacity in frames if circular mode is active, 0 otherwise
     */
    std::span<const double> get_channel_frames(uint32_t channel, uint64_t start_frame, uint64_t num_frames) const;

    void get_channel_frames(std::span<double> output, uint32_t channel, uint64_t start_frame) const;

    uint64_t get_circular_capacity() const { return m_circular_capacity; }

    /**
     * @brief Allocate an independent processed data slot.
     *
     * Returns the index of a slot nothing else holds. Intended for processors
     * that share this stream but require independent output buffers, such
     * as multiple CursorAccessProcessor instances reading at different
     * cursors. The slot is empty on allocation. Any thread may allocate and
     * release while others read and write slots of their own.
     *
     * @return Slot index, stable until release_dynamic_slot is called.
     */
    uint32_t allocate_dynamic_slot();

    /**
     * @brief Release a previously allocated dynamic slot, clearing its data.
     * @param index Slot index returned by allocate_dynamic_slot.
     */
    void release_dynamic_slot(uint32_t index);

    /**
     * @brief Access a dynamic processed data slot by index.
     *
     * The reference stays valid for the stream's lifetime, whatever slots are
     * allocated after it.
     * @param index Slot index returned by allocate_dynamic_slot.
     */
    [[nodiscard]] std::vector<DataVariant>& get_dynamic_data(uint32_t index);
    [[nodiscard]] const std::vector<DataVariant>& get_dynamic_data(uint32_t index) const;

private:
    bool m_auto_resize; ///< Enable automatic capacity expansion
    bool m_is_circular {}; ///< True when operating in circular buffer mode
    uint64_t m_circular_capacity {}; ///< Fixed capacity for circular mode
    std::vector<uint64_t> m_write_heads; ///< Next append_frames index per channel

    struct DynamicSlot {
        std::vector<DataVariant> data;
        std::atomic<bool> taken { true };
    };

    using DynamicSlots = std::vector<std::shared_ptr<DynamicSlot>>;

    Memory::SnapshotCell<DynamicSlots> m_dynamic_slots { DynamicSlots {} };

    void expand_to(uint64_t target_frames);

    std::vector<DataVariant> create_expanded_data(uint64_t new_frame_count);

    void set_all_data(const DataVariant& new_data);
    void set_all_data(const std::vector<DataVariant>& new_data);

    uint64_t validate(std::vector<std::span<const double>>& data, uint64_t start_frame = 0);

    uint64_t validate_single_channel(std::span<const double> data, uint64_t start_frame = 0, uint32_t channel = 0);

    friend class MayaFlux::IO::SoundFileReader; ///< Allow SoundFileReader to access private members for loading data
};

} // namespace MayaFlux::Kakshya
