#pragma once

extern "C" {
struct AVCodec;
struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct SwsContext;
}

namespace MayaFlux::IO {

/**
 * @class ImageCodecContext
 * @brief RAII owner of the FFmpeg state that decodes and encodes still images.
 *
 * Holds one decoder per codec, a packet, frames and a pixel converter, and
 * reuses them from one image to the next. Instances share nothing, so any number
 * may work at once. One instance is used by one thread at a time.
 *
 * A returned frame belongs to the context and holds until the next call that
 * returns the same kind of frame.
 */
class MAYAFLUX_API ImageCodecContext {
public:
    /** @brief Settings applied to an encoder before it opens. */
    using Configure = std::function<void(AVCodecContext&)>;

    ImageCodecContext() = default;
    ~ImageCodecContext();

    ImageCodecContext(const ImageCodecContext&) = delete;
    ImageCodecContext& operator=(const ImageCodecContext&) = delete;
    ImageCodecContext(ImageCodecContext&&) = delete;
    ImageCodecContext& operator=(ImageCodecContext&&) = delete;

    /**
     * @brief Decode one whole encoded image.
     * @param codec_id AVCodecID value.
     * @param bytes    Every byte of the image file.
     * @return The decoded frame, or nullptr with last_error() set.
     */
    [[nodiscard]] const AVFrame* decode(int codec_id, std::span<const uint8_t> bytes);

    /**
     * @brief A writable frame to fill before convert() or encode().
     * @param pixel_format AVPixelFormat value.
     * @return nullptr with last_error() set.
     */
    [[nodiscard]] AVFrame* make_frame(int pixel_format, uint32_t width, uint32_t height);

    /**
     * @brief Convert a frame to another pixel format at the same size.
     * @param source       A frame of this context or a reference counted one.
     * @param pixel_format AVPixelFormat value.
     * @return nullptr with last_error() set.
     */
    [[nodiscard]] AVFrame* convert(const AVFrame& source, int pixel_format);

    /**
     * @brief Encode one frame as a whole image file.
     * @return The file's bytes, empty with last_error() set.
     */
    [[nodiscard]] std::vector<uint8_t> encode(
        const AVCodec& codec, AVFrame& frame, const Configure& configure = {});

    [[nodiscard]] const std::string& last_error() const { return m_last_error; }

private:
    struct ScalerKey {
        int width {};
        int height {};
        int source_format {};
        int target_format {};
        int source_range {};

        bool operator==(const ScalerKey&) const = default;
    };

    [[nodiscard]] bool allocate_frame(AVFrame*& frame, int pixel_format, int width, int height);
    void release_decoder(int codec_id);

    std::unordered_map<int, AVCodecContext*> m_decoders;
    AVPacket* m_packet {};
    AVFrame* m_decoded {};
    AVFrame* m_input {};
    AVFrame* m_converted {};
    SwsContext* m_scaler {};
    ScalerKey m_scaler_key;
    std::string m_last_error;
};

} // namespace MayaFlux::IO
