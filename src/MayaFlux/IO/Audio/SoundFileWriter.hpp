#pragma once

#include "SoundWriteOptions.hpp"

#include "MayaFlux/Kakshya/NDData/NDData.hpp"
#include "MayaFlux/Transitive/Memory/RingBuffer.hpp"

#include <future>

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace MayaFlux::Buffers {
class AudioBuffer;
}

namespace MayaFlux::Kakshya {
class SoundStreamContainer;
}

namespace MayaFlux::IO {

/**
 * @class SoundFileWriter
 * @brief Asynchronous audio file encoder with a lock-free work queue.
 *
 * Accepts audio from multiple source types and encodes it to a file on a
 * dedicated worker thread. No call waits for the file: open(), write(), close()
 * and the destructor return at once. The worker owns all FFmpeg state and what
 * it shares with the writer, so it finishes its file after the writer is gone.
 *
 * Supported input paths:
 * - Raw interleaved double frames (span or vector, for RT/coroutine callers)
 * - AudioBuffer          — drains get_data() as interleaved doubles
 * - SoundStreamContainer — drains get_data_as_double() (interleaved span)
 *
 * Threading model:
 *   Caller thread  →  push work items to the queue (lock-free)
 *   Worker thread  →  drain queue, encode via AudioEncodeContext + FFmpegMuxContext
 *
 * Lifetime:
 *   open() starts the worker. close() stops further writes and returns a
 *   future<bool> for the finished file. The destructor closes and returns,
 *   so a program that needs the file takes that future before it exits.
 *
 * Error handling:
 *   open() refuses what it can tell from its arguments and the folder. What
 *   only the worker finds sets last_error(), is logged, ends is_open() and
 *   makes the future from close() false.
 */
class MAYAFLUX_API SoundFileWriter {
public:
    SoundFileWriter();
    ~SoundFileWriter();

    SoundFileWriter(const SoundFileWriter&) = delete;
    SoundFileWriter& operator=(const SoundFileWriter&) = delete;
    SoundFileWriter(SoundFileWriter&&) = delete;
    SoundFileWriter& operator=(SoundFileWriter&&) = delete;

    // =========================================================================
    // Lifecycle
    // =========================================================================

    /**
     * @brief Start writing a file, without waiting for it to be opened.
     *
     * Frames written before the file is open are kept for it. A writer can be
     * opened again as soon as close() has been called.
     *
     * Format is inferred from the filepath extension (wav, flac, ogg, mp4, mkv…).
     * Pass explicit_codec to override the container's default audio codec.
     *
     * @param filepath       Destination file path. Extension determines container.
     * @param channels       Number of interleaved channels in all submitted data.
     * @param sample_rate    PCM sample rate in Hz.
     * @param explicit_codec Encoder override; AV_CODEC_ID_NONE = container default.
     * @param options        Bit depth, bit rate and the container's tags. Its codec_id is not read.
     * @return True if writing started.
     */
    bool open(const std::string& filepath,
        uint32_t channels,
        uint32_t sample_rate,
        AVCodecID explicit_codec,
        const SoundWriteOptions& options = {});

    /**
     * @brief Stop accepting writes and let the worker finish the file.
     *
     * The worker drains the FIFO, flushes the encoder, writes the container
     * trailer, and fulfils the returned future. The caller may co_await or
     * .get() the future, or discard it if completion is not needed.
     *
     * Safe to call multiple times; a later future gives the same result when
     * asked. A writer that was never opened answers false at once.
     *
     * @return future<bool>: true = file complete; false = encode error.
     */
    std::future<bool> close();

    /**
     * @brief True from a successful open() until the file is finished or has failed.
     */
    [[nodiscard]] bool is_open() const { return m_state->open.load(std::memory_order_acquire); }

    // =========================================================================
    // Write
    // =========================================================================

    /**
     * @brief Post interleaved double-precision frames to the work queue.
     *
     * @param interleaved Interleaved PCM frames in double precision.
     * @param num_frames  Frame count (samples / channels). If 0, inferred as
     *                    interleaved.size() / channels.
     */
    void write(std::span<const double> interleaved, uint32_t num_frames = 0);

    /**
     * @brief Post planar per-channel data to the work queue.
     *
     * Accepts the DataVariant vector directly from AudioOutputContainer::get_processed_data().
     * Interleaving is deferred to the worker thread.
     *
     * @param planar Per-channel vectors; each element must be vector<double>.
     */
    void write(const std::vector<Kakshya::DataVariant>& planar);

    /**
     * @brief Post one AudioBuffer's mono sample data to the work queue.
     */
    void write(const std::shared_ptr<Buffers::AudioBuffer>& buffer);

    /**
     * @brief Post a SoundStreamContainer's planar channel data to the work queue.
     *
     * Reads get_data() on the caller thread, copies, and posts as PlanarChunk. A container
     * stored interleaved, as a file loaded by the IOManager is, is deinterleaved first.
     */
    void write(const std::shared_ptr<Kakshya::SoundStreamContainer>& container);

    // =========================================================================
    // Error
    // =========================================================================

    [[nodiscard]] std::string last_error() const;

private:
    // -------------------------------------------------------------------------
    // Work item types
    // -------------------------------------------------------------------------

    struct FrameChunk {
        std::vector<double> samples;
        uint32_t num_frames;
    };

    struct PlanarChunk {
        std::vector<std::vector<double>> channels;
        uint32_t num_frames;
    };

    using WorkItem = std::variant<FrameChunk, PlanarChunk>;

    static constexpr size_t k_queue_capacity = 4096;

    /** @brief What the writer and the worker of one file share. */
    struct State {
        std::unique_ptr<Memory::LockFreeQueue<WorkItem, k_queue_capacity>> queue {
            std::make_unique<Memory::LockFreeQueue<WorkItem, k_queue_capacity>>()
        };
        std::atomic<bool> open { false };
        std::atomic<bool> closing { false };
        std::promise<bool> answer;
        std::promise<bool> settled;
        std::shared_future<bool> result;
        std::mutex error_mutex;
        std::string error;
        bool used { false };
    };

    std::shared_ptr<State> m_state;

    uint32_t m_channels {};

    static void worker_loop(const std::shared_ptr<State>& state, const std::string& filepath,
        uint32_t channels, uint32_t sample_rate, AVCodecID codec_id, const SoundWriteOptions& options);

    void set_error(std::string msg);
    bool post(const WorkItem& item);
};

} // namespace MayaFlux::IO
