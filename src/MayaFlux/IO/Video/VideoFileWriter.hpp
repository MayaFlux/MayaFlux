#pragma once

#include "MayaFlux/Transitive/Memory/RingBuffer.hpp"

#include <future>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/pixfmt.h>
}

namespace MayaFlux::Core {
class Window;
}

namespace MayaFlux::Kakshya {
class TextureContainer;
class VideoStreamContainer;
}

namespace MayaFlux::Buffers {
class TextureBuffer;
}

namespace MayaFlux::IO {

/**
 * @class VideoFileWriter
 * @brief Asynchronous video file encoder with a lock-free work queue.
 *
 * Accepts pixel data from multiple source types and encodes it to a file on a
 * dedicated worker thread. Every write call copies the pixel data, posts a work
 * item to a single producer queue, and returns immediately, so write from one
 * thread at a time and not while recording. The worker thread owns all FFmpeg
 * state and is the only thread that touches it.
 *
 * Supported input paths:
 * - record() / stop_recording(): swapchain readback via DisplayService frame
 *   observer; encoder opened lazily on first frame.
 * - Raw packed uint8_t pixels (span): caller supplies dimensions matching open().
 * - TextureContainer: reads pixel_bytes(layer); dimensions from container.
 * - VideoStreamContainer / CameraContainer: reads get_frame_pixels(); always RGBA.
 * - TextureBuffer: CPU pixels via get_pixel_data() when present, otherwise
 *   GPU download via download_data_async() on the worker thread.
 *
 * Source dimensions may differ from the encoder output dimensions; SwsContext
 * rescales automatically. The format passed to open() must match the source
 * pixel layout for all write() calls on that instance.
 *
 * No call waits for the file: open(), close(), stop_recording() and the
 * destructor return at once. The worker owns what it shares with the writer, so
 * it finishes its file after the writer is gone. close() returns future<bool>;
 * caller must .get() before process exit or the container trailer will not be
 * written. A writer can be opened again as soon as it has been closed. What
 * open() cannot tell from its arguments and the folder sets last_error(), is
 * logged and makes that future false.
 */
class MAYAFLUX_API VideoFileWriter {
public:
    VideoFileWriter();
    ~VideoFileWriter();

    VideoFileWriter(const VideoFileWriter&) = delete;
    VideoFileWriter& operator=(const VideoFileWriter&) = delete;
    VideoFileWriter(VideoFileWriter&&) = delete;
    VideoFileWriter& operator=(VideoFileWriter&&) = delete;

    // =========================================================================
    // Lifecycle
    // =========================================================================

    bool open(const std::string& filepath,
        uint32_t width,
        uint32_t height,
        double frame_rate,
        AVPixelFormat src_pixel_format,
        AVCodecID explicit_codec = AV_CODEC_ID_NONE);

    /**
     * @brief Stop accepting frames, encode what is queued and finish the file.
     *
     * Ends a recording first. Only the first call reports how the file finished:
     * a later call, or a call on a writer that is not open, answers false at once.
     */
    std::future<bool> close();

    /** @brief True from a successful open() until the file is finished or has failed. */
    [[nodiscard]] bool is_open() const { return m_state->open.load(std::memory_order_acquire); }

    // =========================================================================
    // Screen capture
    // =========================================================================

    /**
     * @brief Record what a window presents.
     *
     * Each presented frame is one frame of the video at @p frame_rate, however
     * long it took to present.
     */
    bool record(const std::shared_ptr<Core::Window>& window,
        const std::string& filepath,
        double frame_rate,
        AVCodecID codec_id = AV_CODEC_ID_NONE);

    /**
     * @brief Detach from the window and close the file.
     *
     * No frame of the recording is taken once this returns.
     */
    std::future<bool> stop_recording();

    [[nodiscard]] bool is_recording() const
    {
        return m_observer_id.load(std::memory_order_acquire) != 0;
    }

    [[nodiscard]] std::shared_ptr<Core::Window> capture_window() const { return m_capture_window; }

    // =========================================================================
    // Write
    // =========================================================================

    void write(const uint8_t* pixels, size_t size);
    void write(std::span<const uint8_t> pixels);

    void write(const std::shared_ptr<Kakshya::TextureContainer>& container,
        uint32_t layer = 0);

    void write(const std::shared_ptr<Kakshya::VideoStreamContainer>& container,
        uint64_t frame_index = 0);

    void write(const std::shared_ptr<Buffers::TextureBuffer>& buffer);

    // =========================================================================
    // Error
    // =========================================================================

    [[nodiscard]] std::string last_error() const;

private:
    struct RawFrame {
        std::shared_ptr<const std::vector<uint8_t>> pixels;
        uint32_t width {};
        uint32_t height {};
    };

    struct DownloadCmd {
        std::shared_ptr<Buffers::TextureBuffer> buffer;
    };

    /** @brief Lets the end of a recording wait out a frame observer already running. */
    struct CaptureGate {
        std::atomic<bool> shut { false };
        std::atomic<uint32_t> inside { 0 };
    };

    using WorkItem = std::variant<RawFrame, DownloadCmd>;

    static constexpr size_t k_queue_capacity = 512;

    /** @brief What the writer and the worker of one file share. */
    struct State {
        std::unique_ptr<Memory::LockFreeQueue<WorkItem, k_queue_capacity>> queue {
            std::make_unique<Memory::LockFreeQueue<WorkItem, k_queue_capacity>>()
        };
        std::atomic<bool> open { false };
        std::atomic<bool> closing { false };
        std::promise<bool> answer;
        std::mutex error_mutex;
        std::string error;
        bool used { false };
    };

    std::shared_ptr<State> m_state;

    uint32_t m_width {};
    uint32_t m_height {};
    AVPixelFormat m_src_fmt { AV_PIX_FMT_BGRA };

    std::shared_ptr<CaptureGate> m_gate;

    std::shared_ptr<Core::Window> m_capture_window;
    std::atomic<uint32_t> m_observer_id { 0 };
    std::atomic<bool> m_capture_opened { false };
    std::string m_capture_filepath;
    double m_capture_frame_rate {};
    AVCodecID m_capture_codec_id { AV_CODEC_ID_NONE };
    bool m_capture_did_enable { false };

    static void worker_loop(const std::shared_ptr<State>& state,
        const std::string& filepath,
        uint32_t width,
        uint32_t height,
        double frame_rate,
        AVPixelFormat src_fmt,
        AVCodecID codec_id);

    void set_error(std::string msg);
    bool post(const WorkItem& item);

    void on_captured_frame(const std::shared_ptr<std::vector<uint8_t>>& pixels,
        uint32_t width, uint32_t height, uint32_t vk_format);

    void detach_capture();
};

} // namespace MayaFlux::IO
