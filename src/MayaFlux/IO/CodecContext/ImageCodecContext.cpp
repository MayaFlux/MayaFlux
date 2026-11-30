#include "ImageCodecContext.hpp"

#include "FFmpegDemuxContext.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace MayaFlux::IO {

namespace {

    std::string describe_error(const char* what, int code)
    {
        std::array<char, AV_ERROR_MAX_STRING_SIZE> text {};
        av_strerror(code, text.data(), text.size());
        return std::string(what) + ": " + text.data();
    }

    /** The full range format a deprecated J format stands for, or the format itself. */
    AVPixelFormat without_range_alias(AVPixelFormat format, bool& full_range)
    {
        switch (format) {
        case AV_PIX_FMT_YUVJ420P:
            full_range = true;
            return AV_PIX_FMT_YUV420P;
        case AV_PIX_FMT_YUVJ422P:
            full_range = true;
            return AV_PIX_FMT_YUV422P;
        case AV_PIX_FMT_YUVJ444P:
            full_range = true;
            return AV_PIX_FMT_YUV444P;
        case AV_PIX_FMT_YUVJ440P:
            full_range = true;
            return AV_PIX_FMT_YUV440P;
        case AV_PIX_FMT_YUVJ411P:
            full_range = true;
            return AV_PIX_FMT_YUV411P;
        default:
            return format;
        }
    }

}

ImageCodecContext::~ImageCodecContext()
{
    for (auto& [id, decoder] : m_decoders) {
        avcodec_free_context(&decoder);
    }
    av_packet_free(&m_packet);
    av_frame_free(&m_decoded);
    av_frame_free(&m_input);
    av_frame_free(&m_converted);
    sws_freeContext(m_scaler);
}

void ImageCodecContext::release_decoder(int codec_id)
{
    if (const auto found = m_decoders.find(codec_id); found != m_decoders.end()) {
        avcodec_free_context(&found->second);
        m_decoders.erase(found);
    }
}

const AVFrame* ImageCodecContext::decode(int codec_id, std::span<const uint8_t> bytes)
{
    FFmpegDemuxContext::init_ffmpeg();
    m_last_error.clear();

    if (bytes.empty() || bytes.size() > static_cast<size_t>(std::numeric_limits<int>::max() - AV_INPUT_BUFFER_PADDING_SIZE)) {
        m_last_error = "decode: byte count is out of range";
        return nullptr;
    }
    if (!m_packet) {
        m_packet = av_packet_alloc();
    }
    if (!m_decoded) {
        m_decoded = av_frame_alloc();
    }
    if (!m_packet || !m_decoded) {
        m_last_error = "decode: allocation failed";
        return nullptr;
    }

    auto found = m_decoders.find(codec_id);
    if (found == m_decoders.end()) {
        const AVCodec* codec = avcodec_find_decoder(static_cast<AVCodecID>(codec_id));
        if (!codec) {
            m_last_error = std::string("decode: this FFmpeg build has no decoder for ")
                + avcodec_get_name(static_cast<AVCodecID>(codec_id));
            return nullptr;
        }
        AVCodecContext* decoder = avcodec_alloc_context3(codec);
        if (!decoder) {
            m_last_error = "decode: allocation failed";
            return nullptr;
        }
        decoder->thread_count = 0;
        decoder->thread_type = FF_THREAD_SLICE;
        if (const int code = avcodec_open2(decoder, codec, nullptr); code < 0) {
            avcodec_free_context(&decoder);
            m_last_error = describe_error("avcodec_open2", code);
            return nullptr;
        }
        found = m_decoders.emplace(codec_id, decoder).first;
    }
    AVCodecContext* decoder = found->second;

    av_packet_unref(m_packet);
    av_frame_unref(m_decoded);
    if (av_new_packet(m_packet, static_cast<int>(bytes.size())) < 0) {
        m_last_error = "decode: allocation failed";
        return nullptr;
    }
    std::memcpy(m_packet->data, bytes.data(), bytes.size());
    m_packet->flags |= AV_PKT_FLAG_KEY;

    int code = avcodec_send_packet(decoder, m_packet);
    if (code >= 0) {
        code = avcodec_send_packet(decoder, nullptr);
    }
    if (code >= 0) {
        code = avcodec_receive_frame(decoder, m_decoded);
    }
    av_packet_unref(m_packet);

    if (code < 0) {
        m_last_error = describe_error("decode", code);
        release_decoder(codec_id);
        return nullptr;
    }

    if (codec_id == AV_CODEC_ID_GIF) {
        release_decoder(codec_id);
    } else {
        avcodec_flush_buffers(decoder);
    }
    return m_decoded;
}

bool ImageCodecContext::allocate_frame(AVFrame*& frame, int pixel_format, int width, int height)
{
    if (!frame) {
        frame = av_frame_alloc();
    }
    if (!frame) {
        m_last_error = "av_frame_alloc failed";
        return false;
    }
    av_frame_unref(frame);
    frame->format = pixel_format;
    frame->width = width;
    frame->height = height;
    if (const int code = av_frame_get_buffer(frame, 0); code < 0) {
        m_last_error = describe_error("av_frame_get_buffer", code);
        return false;
    }
    return true;
}

AVFrame* ImageCodecContext::make_frame(int pixel_format, uint32_t width, uint32_t height)
{
    m_last_error.clear();
    constexpr auto limit = static_cast<uint32_t>(std::numeric_limits<int>::max());
    if (width == 0 || height == 0 || width > limit || height > limit) {
        m_last_error = "make_frame: dimensions are out of range";
        return nullptr;
    }
    return allocate_frame(m_input, pixel_format, static_cast<int>(width), static_cast<int>(height))
        ? m_input
        : nullptr;
}

AVFrame* ImageCodecContext::convert(const AVFrame& source, int pixel_format)
{
    m_last_error.clear();

    bool source_full = source.color_range == AVCOL_RANGE_JPEG;
    bool target_full = false;
    const auto source_format = without_range_alias(static_cast<AVPixelFormat>(source.format), source_full);
    const auto target_format = without_range_alias(static_cast<AVPixelFormat>(pixel_format), target_full);

    const ScalerKey key {
        .width = source.width,
        .height = source.height,
        .source_format = source_format,
        .target_format = pixel_format,
        .source_range = source_full ? 1 : 0
    };

    if (!m_scaler || key != m_scaler_key) {
        sws_freeContext(m_scaler);
        m_scaler = sws_alloc_context();
        if (!m_scaler) {
            m_last_error = "sws_alloc_context failed";
            return nullptr;
        }
        const bool subsampled = source_format == AV_PIX_FMT_YUV420P
            || source_format == AV_PIX_FMT_YUV422P
            || source_format == AV_PIX_FMT_YUVA420P;
        const auto* target_desc = av_pix_fmt_desc_get(target_format);
        const bool to_rgb = target_desc && (target_desc->flags & AV_PIX_FMT_FLAG_RGB) != 0;
        const int flags = subsampled && to_rgb
            ? static_cast<int>(SWS_BILINEAR)
            : static_cast<int>(SWS_BILINEAR) | static_cast<int>(SWS_FULL_CHR_H_INT) | static_cast<int>(SWS_ACCURATE_RND);

        const std::array<std::pair<const char*, int64_t>, 10> settings { {
            { "srcw", source.width },
            { "srch", source.height },
            { "src_format", source_format },
            { "src_range", key.source_range },
            { "dstw", source.width },
            { "dsth", source.height },
            { "dst_format", target_format },
            { "dst_range", target_full ? 1 : 0 },
            { "sws_flags", flags },
            { "threads", 0 },
        } };
        for (const auto& [name, value] : settings) {
            av_opt_set_int(m_scaler, name, value, 0);
        }
        if (const int code = sws_init_context(m_scaler, nullptr, nullptr); code < 0) {
            sws_freeContext(m_scaler);
            m_scaler = nullptr;
            m_last_error = describe_error("sws_init_context", code);
            return nullptr;
        }
        m_scaler_key = key;
    }

    if (!allocate_frame(m_converted, pixel_format, source.width, source.height)) {
        return nullptr;
    }
    if (target_full) {
        m_converted->color_range = AVCOL_RANGE_JPEG;
    }
    if (const int code = sws_scale_frame(m_scaler, m_converted, &source); code < 0) {
        m_last_error = describe_error("sws_scale_frame", code);
        return nullptr;
    }
    return m_converted;
}

std::vector<uint8_t> ImageCodecContext::encode(
    const AVCodec& codec, AVFrame& frame, const Configure& configure)
{
    FFmpegDemuxContext::init_ffmpeg();
    m_last_error.clear();

    if (!m_packet) {
        m_packet = av_packet_alloc();
    }
    AVCodecContext* encoder = avcodec_alloc_context3(&codec);
    if (!m_packet || !encoder) {
        avcodec_free_context(&encoder);
        m_last_error = "encode: allocation failed";
        return {};
    }

    encoder->width = frame.width;
    encoder->height = frame.height;
    encoder->pix_fmt = static_cast<AVPixelFormat>(frame.format);
    encoder->color_range = frame.color_range;
    encoder->time_base = { 1, 1 };
    if (configure) {
        configure(*encoder);
    }

    frame.pts = 0;
    if ((encoder->flags & AV_CODEC_FLAG_QSCALE) != 0) {
        frame.quality = encoder->global_quality;
    }

    std::vector<uint8_t> encoded;
    int code = avcodec_open2(encoder, &codec, nullptr);
    if (code >= 0) {
        code = avcodec_send_frame(encoder, &frame);
    }
    if (code >= 0) {
        code = avcodec_send_frame(encoder, nullptr);
    }
    while (code >= 0) {
        code = avcodec_receive_packet(encoder, m_packet);
        if (code >= 0) {
            encoded.insert(encoded.end(), m_packet->data, m_packet->data + m_packet->size);
            av_packet_unref(m_packet);
        }
    }
    avcodec_free_context(&encoder);

    if (code != AVERROR_EOF) {
        m_last_error = describe_error("encode", code);
        return {};
    }
    return encoded;
}

} // namespace MayaFlux::IO
