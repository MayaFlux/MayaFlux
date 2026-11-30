#include "FFmpegImageWriter.hpp"

#include "MayaFlux/IO/CodecContext/ImageCodecContext.hpp"
#include "MayaFlux/IO/FileWriter.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
}

#include <fstream>

namespace MayaFlux::IO {

namespace {

    enum class Target : uint8_t {
        Png,
        Jpeg,
        Bmp,
        Tga,
        Tiff,
        Webp,
        Hdr
    };

    constexpr std::array<std::pair<std::string_view, Target>, 9> k_targets { {
        { "png", Target::Png },
        { "jpg", Target::Jpeg },
        { "jpeg", Target::Jpeg },
        { "bmp", Target::Bmp },
        { "tga", Target::Tga },
        { "tif", Target::Tiff },
        { "tiff", Target::Tiff },
        { "webp", Target::Webp },
        { "hdr", Target::Hdr },
    } };

    std::string extension_of(const std::string& filepath)
    {
        auto ext = std::filesystem::path(filepath).extension().string();
        if (!ext.empty() && ext[0] == '.') {
            ext = ext.substr(1);
        }
        std::ranges::transform(ext, ext.begin(),
            [](unsigned char c) { return std::tolower(c); });
        return ext;
    }

    std::optional<Target> target_of(std::string_view extension)
    {
        const auto found = std::ranges::find(k_targets, extension, &std::pair<std::string_view, Target>::first);
        return found != k_targets.end() ? std::optional(found->second) : std::nullopt;
    }

    const AVCodec* encoder_for(Target target)
    {
        switch (target) {
        case Target::Png:
            return avcodec_find_encoder(AV_CODEC_ID_PNG);
        case Target::Jpeg:
            return avcodec_find_encoder(AV_CODEC_ID_MJPEG);
        case Target::Bmp:
            return avcodec_find_encoder(AV_CODEC_ID_BMP);
        case Target::Tga:
            return avcodec_find_encoder(AV_CODEC_ID_TARGA);
        case Target::Tiff:
            return avcodec_find_encoder(AV_CODEC_ID_TIFF);
        case Target::Webp:
            return avcodec_find_encoder_by_name("libwebp");
        case Target::Hdr:
            return avcodec_find_encoder(AV_CODEC_ID_RADIANCE_HDR);
        }
        return nullptr;
    }

    /** The pixel format 8 bit pixels of a channel count are handed to an encoder in. */
    AVPixelFormat byte_format(Target target, uint32_t channels)
    {
        switch (target) {
        case Target::Png:
        case Target::Tiff: {
            constexpr std::array<AVPixelFormat, 4> formats {
                AV_PIX_FMT_GRAY8, AV_PIX_FMT_YA8, AV_PIX_FMT_RGB24, AV_PIX_FMT_RGBA
            };
            return formats[channels - 1];
        }
        case Target::Bmp:
        case Target::Tga: {
            constexpr std::array<AVPixelFormat, 4> formats {
                AV_PIX_FMT_GRAY8, AV_PIX_FMT_BGRA, AV_PIX_FMT_BGR24, AV_PIX_FMT_BGRA
            };
            return formats[channels - 1];
        }
        case Target::Webp:
            return AV_PIX_FMT_BGRA;
        default:
            return AV_PIX_FMT_RGB24;
        }
    }

    /** Fill one row of a packed frame from interleaved pixels, replicating grey into colour. */
    void fill_row(uint8_t* out, const uint8_t* in, uint32_t width, uint32_t channels, AVPixelFormat format)
    {
        if (format == AV_PIX_FMT_GRAY8 || format == AV_PIX_FMT_YA8 || format == AV_PIX_FMT_RGBA
            || (format == AV_PIX_FMT_RGB24 && channels == 3)) {
            std::memcpy(out, in, static_cast<size_t>(width) * channels);
            return;
        }

        const bool reversed = format == AV_PIX_FMT_BGR24 || format == AV_PIX_FMT_BGRA;
        const uint32_t stride = format == AV_PIX_FMT_BGRA ? 4 : 3;
        for (uint32_t x = 0; x < width; ++x, in += channels, out += stride) {
            const bool colour = channels >= 3;
            const uint8_t red = in[0];
            const uint8_t green = colour ? in[1] : in[0];
            const uint8_t blue = colour ? in[2] : in[0];
            out[0] = reversed ? blue : red;
            out[1] = green;
            out[2] = reversed ? red : blue;
            if (stride == 4) {
                out[3] = (channels == 2 || channels == 4) ? in[channels - 1] : 255;
            }
        }
    }

    AVFrame* byte_frame(ImageCodecContext& codec, const std::vector<uint8_t>& pixels,
        const ImageData& data, AVPixelFormat format, bool flip)
    {
        AVFrame* frame = codec.make_frame(format, data.width, data.height);
        if (!frame) {
            return nullptr;
        }
        const size_t row_size = static_cast<size_t>(data.width) * data.channels;
        for (uint32_t y = 0; y < data.height; ++y) {
            const uint32_t source = flip ? data.height - 1 - y : y;
            fill_row(frame->data[0] + static_cast<std::ptrdiff_t>(y) * frame->linesize[0],
                pixels.data() + source * row_size, data.width, data.channels, format);
        }
        return frame;
    }

    AVFrame* float_frame(ImageCodecContext& codec, const std::vector<float>& pixels,
        const ImageData& data, bool flip)
    {
        AVFrame* frame = codec.make_frame(AV_PIX_FMT_GBRPF32, data.width, data.height);
        if (!frame) {
            return nullptr;
        }
        constexpr std::array<int, 3> plane_of { 2, 0, 1 };
        for (uint32_t y = 0; y < data.height; ++y) {
            const uint32_t source = flip ? data.height - 1 - y : y;
            const float* in = pixels.data() + static_cast<size_t>(source) * data.width * data.channels;
            for (uint32_t c = 0; c < 3; ++c) {
                const int plane = plane_of[c];
                auto* out = reinterpret_cast<float*>(
                    frame->data[plane] + static_cast<std::ptrdiff_t>(y) * frame->linesize[plane]);
                for (uint32_t x = 0; x < data.width; ++x) {
                    out[x] = in[static_cast<size_t>(x) * data.channels + c];
                }
            }
        }
        return frame;
    }

    /** The reason data cannot be written to a target, empty when it can. */
    std::string refusal(Target target, const ImageData& data)
    {
        if (!data.is_consistent()) {
            return "ImageData variant does not match declared ImageFormat";
        }
        if (data.width == 0 || data.height == 0 || data.channels == 0) {
            return "ImageData has zero dimensions";
        }

        constexpr auto limit = static_cast<uint32_t>(std::numeric_limits<int>::max());
        if (data.channels > 4 || data.width > limit / data.channels || data.height > limit) {
            return "ImageData dimensions or channels exceed encoder limits";
        }
        const size_t row_elements = static_cast<size_t>(data.width) * data.channels;
        if (data.height > std::numeric_limits<size_t>::max() / row_elements) {
            return "ImageData dimensions exceed addressable storage";
        }
        const size_t expected = row_elements * data.height;
        if (data.element_count() < expected) {
            return "ImageData source buffer too small: expected "
                + std::to_string(expected) + " got " + std::to_string(data.element_count());
        }

        if (target == Target::Hdr) {
            if (!data.as_float()) {
                return "HDR requires float ImageData";
            }
            if (data.channels < 3) {
                return "HDR supports only 3 or 4 channels (got " + std::to_string(data.channels) + ")";
            }
            return {};
        }
        if (!data.as_uint8()) {
            return "This format requires uint8 ImageData";
        }
        if (target == Target::Jpeg && data.channels != 1 && data.channels != 3) {
            return "JPG supports only 1 or 3 channels (got " + std::to_string(data.channels) + ")";
        }
        return {};
    }

    /** Encode data that refusal() accepts. Empty with error set on failure. */
    std::vector<uint8_t> encode_image(
        Target target, const ImageData& data, const ImageWriteOptions& options, std::string& error)
    {
        const AVCodec* encoder = encoder_for(target);
        if (!encoder) {
            error = "This FFmpeg build has no encoder for the format";
            return {};
        }

        ImageCodecContext codec;
        const bool flip = options.flip_vertically;
        const int quality = std::clamp(options.quality, 1, 100);

        AVFrame* frame = target == Target::Hdr
            ? float_frame(codec, *data.as_float(), data, flip)
            : byte_frame(codec, *data.as_uint8(), data, byte_format(target, data.channels), flip);

        if (frame && target == Target::Jpeg) {
            frame = codec.convert(*frame, quality > 90 ? AV_PIX_FMT_YUVJ444P : AV_PIX_FMT_YUVJ420P);
        }
        if (!frame) {
            error = codec.last_error();
            return {};
        }

        auto encoded = codec.encode(*encoder, *frame, [&](AVCodecContext& context) {
            switch (target) {
            case Target::Png:
                context.compression_level = (options.compression >= 0 && options.compression <= 9)
                    ? options.compression
                    : 6;
                break;
            case Target::Jpeg: {
                const int scale = quality < 50 ? 5000 / quality : 200 - 2 * quality;
                context.flags |= AV_CODEC_FLAG_QSCALE;
                context.qmin = 1;
                context.global_quality = std::clamp(scale / 10, 1, 31) * FF_QP2LAMBDA;
                break;
            }
            case Target::Webp:
                av_opt_set_int(context.priv_data, "lossless", quality == 100 ? 1 : 0, 0);
                av_opt_set_double(context.priv_data, "quality", quality, 0);
                break;
            default:
                break;
            }
        });

        if (encoded.empty()) {
            error = codec.last_error();
        }
        return encoded;
    }

    bool flush_to_disk(const std::string& filepath, const std::vector<uint8_t>& buffer)
    {
        const auto resolved = resolve_write_path(filepath);
        std::ofstream out(resolved, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return false;
        }
        out.write(reinterpret_cast<const char*>(buffer.data()),
            static_cast<std::streamsize>(buffer.size()));
        return out.good();
    }

} // namespace

// ============================================================================
// Registry hook
// ============================================================================

void FFmpegImageWriter::register_with_registry()
{
    const auto extensions = FFmpegImageWriter {}.get_supported_extensions();
    ImageWriterRegistry::instance().register_writer(
        extensions,
        []() -> std::unique_ptr<ImageWriter> {
            return std::make_unique<FFmpegImageWriter>();
        });

    std::string joined;
    for (const auto& extension : extensions) {
        joined += joined.empty() ? extension : ", " + extension;
    }
    MF_INFO(Journal::Component::IO, Journal::Context::Init,
        "FFmpegImageWriter registered for: {}", joined);
}

// ============================================================================
// Public interface
// ============================================================================

bool FFmpegImageWriter::can_write(const std::string& filepath) const
{
    const auto target = target_of(extension_of(filepath));
    return target && encoder_for(*target);
}

std::vector<std::string> FFmpegImageWriter::get_supported_extensions() const
{
    std::vector<std::string> extensions;
    for (const auto& [extension, target] : k_targets) {
        if (encoder_for(target)) {
            extensions.emplace_back(extension);
        }
    }
    return extensions;
}

bool FFmpegImageWriter::write(
    const std::string& filepath,
    const ImageData& data,
    const ImageWriteOptions& options)
{
    m_last_error.clear();

    const auto extension = extension_of(filepath);
    const auto target = target_of(extension);
    if (!target) {
        m_last_error = "Unsupported extension: " + extension;
    } else {
        m_last_error = refusal(*target, data);
    }

    std::vector<uint8_t> encoded;
    if (m_last_error.empty()) {
        encoded = encode_image(*target, data, options, m_last_error);
    }
    if (m_last_error.empty() && !flush_to_disk(filepath, encoded)) {
        m_last_error = "Failed to write image file: " + filepath;
    }
    if (!m_last_error.empty()) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "{}", m_last_error);
        return false;
    }

    MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
        "Wrote image: {} ({}x{}, {} channels, {} bytes)",
        filepath, data.width, data.height, data.channels, encoded.size());
    return true;
}

std::vector<uint8_t> FFmpegImageWriter::encode_png(
    const ImageData& data, const ImageWriteOptions& options)
{
    if (!refusal(Target::Png, data).empty()) {
        return {};
    }
    std::string error;
    return encode_image(Target::Png, data, options, error);
}

} // namespace MayaFlux::IO
