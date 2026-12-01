#include "ImageReader.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"

#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Buffers/Textures/TextureBuffer.hpp"
#include "MayaFlux/IO/CodecContext/FFmpegDemuxContext.hpp"
#include "MayaFlux/IO/CodecContext/ImageCodecContext.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kinesis/ColorSpace.hpp"
#include "MayaFlux/Kakshya/NDData/SmallFloat.hpp"
#include "MayaFlux/Kakshya/Utils/PixelStorage.hpp"

#include "miniz.h"

#include <basisu_transcoder.h>
#include <tinyexr.h>
#include <zstd.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
}

#include <fstream>

namespace MayaFlux::IO {

namespace {

    const std::vector<std::string>& readable_extensions()
    {
        static const std::vector<std::string> extensions = {
            "png", "jpg", "jpeg", "bmp", "tga", "psd", "gif", "hdr", "pnm", "ppm", "pgm",
            "webp", "tif", "tiff", "dds", "ktx2", "exr"
        };
        return extensions;
    }

    std::optional<ImageData> crop_image(
        const ImageData& image,
        const Kakshya::Region& region)
    {
        const auto& start = region.start_coordinates;
        const auto& end = region.end_coordinates;
        if (start.size() != 2 || end.size() != 2
            || start[0] > end[0] || start[1] > end[1]
            || end[0] >= image.width || end[1] >= image.height) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "Image crop region is outside the decoded image");
            return std::nullopt;
        }

        const auto width = static_cast<uint32_t>(end[0] - start[0] + 1);
        const auto height = static_cast<uint32_t>(end[1] - start[1] + 1);
        auto cropped = ImageData::allocate(width, height, image.channels, image.format);
        if (!cropped) {
            return std::nullopt;
        }

        std::visit([&](const auto& source) {
            using Storage = std::decay_t<decltype(source)>;
            using Element = typename Storage::value_type;
            auto& target = std::get<Storage>(cropped->pixels);
            const size_t row_elements = static_cast<size_t>(width) * image.channels;
            for (uint32_t y = 0; y < height; ++y) {
                const size_t source_offset =
                    (static_cast<size_t>(start[1] + y) * image.width + start[0]) * image.channels;
                std::memcpy(target.data() + static_cast<size_t>(y) * row_elements,
                    source.data() + source_offset, row_elements * sizeof(Element));
            }
        }, image.pixels);

        return cropped;
    }

    /**
     * @brief Decode an OpenEXR file from an in-memory byte buffer.
     *
     * Uses tinyexr's ParseEXRHeaderFromMemory + LoadEXRImageFromMemory pair to
     * access arbitrary channel counts and names. Reinterleaves tinyexr's planar
     * output into pixel-interleaved float layout to match ImageData's contract.
     *
     * Maps channel count to ImageFormat (R32F / RG32F / RGBA32F). 3-channel EXR
     * (BGR) is promoted to 4-channel (ABGR) with A=1.0 because we don't support
     * a 3-channel float ImageFormat.
     *
     * Half-precision pixel types are converted to float on the fly; EXR files
     * with mixed pixel types are not currently supported.
     */
    std::optional<ImageData> load_exr_from_memory(
        const unsigned char* bytes, size_t size)
    {
        using F = Portal::Graphics::ImageFormat;

        EXRVersion version;
        if (ParseEXRVersionFromMemory(&version, bytes, size) != TINYEXR_SUCCESS) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "EXR: failed to parse version");
            return std::nullopt;
        }
        if (version.multipart || version.non_image) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "EXR: multipart and deep images are not supported");
            return std::nullopt;
        }

        EXRHeader header;
        InitEXRHeader(&header);

        const char* err = nullptr;
        if (ParseEXRHeaderFromMemory(&header, &version, bytes, size, &err)
            != TINYEXR_SUCCESS) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "EXR: header parse failed: {}", err ? err : "unknown");
            if (err)
                FreeEXRErrorMessage(err);
            return std::nullopt;
        }

        for (int i = 0; i < header.num_channels; ++i) {
            if (header.pixel_types[i] == TINYEXR_PIXELTYPE_UINT) {
                MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                    "EXR: uint pixel type channel '{}' not supported",
                    header.channels[i].name);
                FreeEXRHeader(&header);
                return std::nullopt;
            }
            header.requested_pixel_types[i] = TINYEXR_PIXELTYPE_FLOAT;
        }

        EXRImage image;
        InitEXRImage(&image);

        if (LoadEXRImageFromMemory(&image, &header, bytes, size, &err)
            != TINYEXR_SUCCESS) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "EXR: image load failed: {}", err ? err : "unknown");
            if (err)
                FreeEXRErrorMessage(err);
            FreeEXRHeader(&header);
            return std::nullopt;
        }

        const auto width = static_cast<uint32_t>(image.width);
        const auto height = static_cast<uint32_t>(image.height);
        const auto src_channels = static_cast<uint32_t>(image.num_channels);

        if (width == 0 || height == 0 || src_channels == 0) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "EXR: zero dimensions or channels");
            FreeEXRImage(&image);
            FreeEXRHeader(&header);
            return std::nullopt;
        }

        uint32_t out_channels = src_channels;
        F format;
        switch (src_channels) {
        case 1:
            format = F::R32F;
            break;
        case 2:
            format = F::RG32F;
            break;
        case 3:
            out_channels = 4;
            format = F::RGBA32F;
            break;
        case 4:
            format = F::RGBA32F;
            break;
        default:
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "EXR: {} channels not supported (1/2/3/4 only)", src_channels);
            FreeEXRImage(&image);
            FreeEXRHeader(&header);
            return std::nullopt;
        }

        const size_t pixel_count = static_cast<size_t>(width) * height;
        const size_t element_count = pixel_count * out_channels;

        ImageData result;
        auto& dst = result.pixels.emplace<std::vector<float>>(element_count, 0.0F);

        auto** planes = reinterpret_cast<float**>(image.images);

        for (size_t p = 0; p < pixel_count; ++p) {
            for (uint32_t c = 0; c < src_channels; ++c) {
                dst[p * out_channels + c] = planes[c][p];
            }
            if (out_channels > src_channels) {
                dst[p * out_channels + (out_channels - 1)] = 1.0F;
            }
        }

        result.width = width;
        result.height = height;
        result.channels = out_channels;
        result.format = format;

        MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
            "Loaded EXR: {}x{}, {} channels{}",
            width, height, out_channels,
            (src_channels == 3) ? " [BGR→ABGR, A=1.0]" : "");

        FreeEXRImage(&image);
        FreeEXRHeader(&header);

        return result;
    }

    enum class SourcePrecision { U8, U16, F32 };

    std::optional<Kakshya::ImageFormat> float_format(uint32_t channels)
    {
        using F = Kakshya::ImageFormat;
        switch (channels) {
        case 1: return F::R32F;
        case 2: return F::RG32F;
        case 3: return F::RGB32F;
        case 4: return F::RGBA32F;
        default: return std::nullopt;
        }
    }

    std::optional<Kakshya::ImageFormat> integer_or_float_format(uint32_t channels, SourcePrecision precision)
    {
        using F = Kakshya::ImageFormat;
        switch (precision) {
        case SourcePrecision::U8:
            switch (channels) {
            case 1: return F::R8;
            case 2: return F::RG8;
            case 3: return F::RGB8;
            case 4: return F::RGBA8;
            default: return std::nullopt;
            }
        case SourcePrecision::U16:
            switch (channels) {
            case 1: return F::R16;
            case 2: return F::RG16;
            case 3: return F::RGB16;
            case 4: return F::RGBA16;
            default: return std::nullopt;
            }
        case SourcePrecision::F32:
            return float_format(channels);
        }
        return std::nullopt;
    }

    std::optional<ImageData> reshape_float(const ImageData& source, uint32_t target)
    {
        const auto* in = std::get_if<std::vector<float>>(&source.pixels);
        if (!in || target == 0 || target > 4 || source.channels == 0) {
            return std::nullopt;
        }
        const uint32_t s = source.channels;
        const auto format = float_format(target);
        auto result = ImageData::allocate(source.width, source.height, target, *format);
        if (!result) {
            return std::nullopt;
        }
        auto& out = std::get<std::vector<float>>(result->pixels);
        const size_t count = static_cast<size_t>(source.width) * source.height;
        for (size_t p = 0; p < count; ++p) {
            const float* px = in->data() + p * s;
            const bool colour = s >= 3;
            const float gray = colour
                ? 0.299F * px[0] + 0.587F * px[1] + 0.114F * px[2]
                : px[0];
            const float alpha = (s == 2 || s == 4) ? px[s - 1] : 1.0F;
            float* o = out.data() + p * target;
            switch (target) {
            case 1:
                o[0] = gray;
                break;
            case 2:
                o[0] = gray;
                o[1] = alpha;
                break;
            case 3:
                o[0] = colour ? px[0] : gray;
                o[1] = colour ? px[1] : gray;
                o[2] = colour ? px[2] : gray;
                break;
            default:
                o[0] = colour ? px[0] : gray;
                o[1] = colour ? px[1] : gray;
                o[2] = colour ? px[2] : gray;
                o[3] = alpha;
                break;
            }
        }
        return result;
    }

    std::optional<ImageData> decode_srgb_to_float(const void* decoded, SourcePrecision precision,
        uint32_t width, uint32_t height, uint32_t channels)
    {
        auto result = ImageData::allocate(width, height, channels, *float_format(channels));
        if (!result) {
            return std::nullopt;
        }
        auto& out = std::get<std::vector<float>>(result->pixels);
        const size_t count = out.size();
        switch (precision) {
        case SourcePrecision::U8:
            Kinesis::srgb_decode_u8(std::span<const uint8_t>(static_cast<const uint8_t*>(decoded), count),
                out, channels);
            break;
        case SourcePrecision::U16:
            Kinesis::srgb_decode_u16(std::span<const uint16_t>(static_cast<const uint16_t*>(decoded), count),
                out, channels);
            break;
        case SourcePrecision::F32:
            Kinesis::srgb_decode_f32(std::span<const float>(static_cast<const float*>(decoded), count),
                out, channels);
            break;
        }
        return result;
    }

    template <typename T>
    void reshape_samples(const std::vector<T>& in, std::vector<T>& out, uint32_t source, uint32_t target)
    {
        const size_t count = out.size() / target;
        for (size_t p = 0; p < count; ++p) {
            const T* px = in.data() + p * source;
            const bool colour = source >= 3;
            const T gray = colour
                ? static_cast<T>((uint32_t { px[0] } * 77U + uint32_t { px[1] } * 150U + uint32_t { px[2] } * 29U) >> 8U)
                : px[0];
            const T alpha = (source == 2 || source == 4) ? px[source - 1] : std::numeric_limits<T>::max();
            T* o = out.data() + p * target;
            if (target < 3) {
                o[0] = gray;
            } else {
                o[0] = colour ? px[0] : gray;
                o[1] = colour ? px[1] : gray;
                o[2] = colour ? px[2] : gray;
            }
            if (target == 2 || target == 4) {
                o[target - 1] = alpha;
            }
        }
    }

    std::optional<ImageData> reshape_channels(const ImageData& source, SourcePrecision precision, uint32_t target)
    {
        if (precision == SourcePrecision::F32) {
            return reshape_float(source, target);
        }
        const auto format = integer_or_float_format(target, precision);
        if (!format) {
            return std::nullopt;
        }
        auto result = ImageData::allocate(source.width, source.height, target, *format);
        if (!result) {
            return std::nullopt;
        }
        if (precision == SourcePrecision::U8) {
            reshape_samples(std::get<std::vector<uint8_t>>(source.pixels),
                std::get<std::vector<uint8_t>>(result->pixels), source.channels, target);
        } else {
            reshape_samples(std::get<std::vector<uint16_t>>(source.pixels),
                std::get<std::vector<uint16_t>>(result->pixels), source.channels, target);
        }
        return result;
    }

    /** Pixels in the source's layout and precision, brought to the requested channels and encoding. */
    std::optional<ImageData> apply_options(ImageData native, SourcePrecision precision, ImageDecodeOptions options)
    {
        const bool srgb = options.encoding == ColorEncoding::Srgb;
        const auto desired = static_cast<uint32_t>(options.desired_channels);
        const bool reduce_in_linear = srgb && desired != 0 && desired < native.channels;

        if (!reduce_in_linear && desired != 0 && desired != native.channels) {
            auto reshaped = reshape_channels(native, precision, desired);
            if (!reshaped) {
                return std::nullopt;
            }
            native = std::move(*reshaped);
        }
        if (!srgb) {
            return native;
        }
        if (!reduce_in_linear && precision == SourcePrecision::U8 && native.channels == 4) {
            native.format = Kakshya::ImageFormat::RGBA8_SRGB;
            return native;
        }

        auto linear = decode_srgb_to_float(native.data(), precision, native.width, native.height, native.channels);
        if (linear && reduce_in_linear) {
            return reshape_float(*linear, desired);
        }
        return linear;
    }

    using DecodedImage = std::pair<ImageData, SourcePrecision>;

    std::optional<DecodedImage> expand_palette(const AVFrame& frame)
    {
        const auto width = static_cast<uint32_t>(frame.width);
        const auto height = static_cast<uint32_t>(frame.height);
        const auto* palette = reinterpret_cast<const uint32_t*>(frame.data[1]);
        const auto row = [&frame](uint32_t y) {
            return frame.data[0] + static_cast<std::ptrdiff_t>(y) * frame.linesize[0];
        };

        bool translucent = false;
        for (uint32_t y = 0; y < height && !translucent; ++y) {
            translucent = std::any_of(row(y), row(y) + width, [palette](uint8_t index) {
                return (palette[index] >> 24U) != 0xFFU;
            });
        }

        const uint32_t channels = translucent ? 4 : 3;
        auto image = ImageData::allocate(width, height, channels, *integer_or_float_format(channels, SourcePrecision::U8));
        if (!image) {
            return std::nullopt;
        }
        auto* out = std::get<std::vector<uint8_t>>(image->pixels).data();
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t* indices = row(y);
            for (uint32_t x = 0; x < width; ++x, out += channels) {
                const uint32_t entry = palette[indices[x]];
                out[0] = static_cast<uint8_t>(entry >> 16U);
                out[1] = static_cast<uint8_t>(entry >> 8U);
                out[2] = static_cast<uint8_t>(entry);
                if (translucent) {
                    out[3] = static_cast<uint8_t>(entry >> 24U);
                }
            }
        }
        return DecodedImage { std::move(*image), SourcePrecision::U8 };
    }

    /** Half and float frames, packed or planar, interleaved as float. */
    std::optional<DecodedImage> interleave_float(const AVFrame& frame, const AVPixFmtDescriptor& desc)
    {
        const auto width = static_cast<uint32_t>(frame.width);
        const auto height = static_cast<uint32_t>(frame.height);
        const uint32_t channels = desc.nb_components;
        const int depth = desc.comp[0].depth;
        const auto format = float_format(channels);
        if (!format || (depth != 16 && depth != 32)) {
            return std::nullopt;
        }
        auto image = ImageData::allocate(width, height, channels, *format);
        if (!image) {
            return std::nullopt;
        }
        auto& out = std::get<std::vector<float>>(image->pixels);

        for (uint32_t c = 0; c < channels; ++c) {
            const AVComponentDescriptor& component = desc.comp[c];
            for (uint32_t y = 0; y < height; ++y) {
                const uint8_t* at = frame.data[component.plane]
                    + static_cast<std::ptrdiff_t>(y) * frame.linesize[component.plane] + component.offset;
                float* target = out.data() + static_cast<size_t>(y) * width * channels + c;
                for (uint32_t x = 0; x < width; ++x, at += component.step, target += channels) {
                    if (depth == 16) {
                        uint16_t half {};
                        std::memcpy(&half, at, sizeof(half));
                        *target = Kakshya::half_to_float(half);
                    } else {
                        std::memcpy(target, at, sizeof(float));
                    }
                }
            }
        }
        return DecodedImage { std::move(*image), SourcePrecision::F32 };
    }

    std::optional<DecodedImage> image_from_frame(ImageCodecContext& codec, const AVFrame& frame, int codec_id)
    {
        const auto* desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame.format));
        if (!desc || frame.width <= 0 || frame.height <= 0) {
            return std::nullopt;
        }
        if ((desc->flags & AV_PIX_FMT_FLAG_PAL) != 0) {
            return expand_palette(frame);
        }
        if ((desc->flags & AV_PIX_FMT_FLAG_FLOAT) != 0) {
            return interleave_float(frame, *desc);
        }

        uint32_t channels = desc->nb_components;
        if (codec_id == AV_CODEC_ID_MJPEG && channels == 4) {
            channels = 3;
        }
        if (channels < 1 || channels > 4) {
            return std::nullopt;
        }

        const bool wide = desc->comp[0].depth > 8;
        constexpr std::array<AVPixelFormat, 4> narrow_targets {
            AV_PIX_FMT_GRAY8, AV_PIX_FMT_YA8, AV_PIX_FMT_RGB24, AV_PIX_FMT_RGBA
        };
        constexpr std::array<AVPixelFormat, 4> wide_targets {
            AV_PIX_FMT_GRAY16, AV_PIX_FMT_YA16, AV_PIX_FMT_RGB48, AV_PIX_FMT_RGBA64
        };
        const AVPixelFormat target = (wide ? wide_targets : narrow_targets)[channels - 1];

        const AVFrame* packed = frame.format == target ? &frame : codec.convert(frame, target);
        if (!packed) {
            return std::nullopt;
        }

        const auto precision = wide ? SourcePrecision::U16 : SourcePrecision::U8;
        const auto width = static_cast<uint32_t>(frame.width);
        const auto height = static_cast<uint32_t>(frame.height);
        auto image = ImageData::allocate(width, height, channels, *integer_or_float_format(channels, precision));
        if (!image) {
            return std::nullopt;
        }
        const size_t row_bytes = static_cast<size_t>(width) * channels * (wide ? 2 : 1);
        auto* out = static_cast<uint8_t*>(image->data());
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(out + y * row_bytes,
                packed->data[0] + static_cast<std::ptrdiff_t>(y) * packed->linesize[0], row_bytes);
        }
        return DecodedImage { std::move(*image), precision };
    }

    constexpr size_t k_tga_header_bytes = 18;

    uint32_t tga_word(std::span<const uint8_t> bytes, size_t at)
    {
        return static_cast<uint32_t>(bytes[at]) | (static_cast<uint32_t>(bytes[at + 1]) << 8U);
    }

    /** TGA carries no signature, so its header fields are what identifies it. */
    bool is_tga(std::span<const uint8_t> bytes)
    {
        if (bytes.size() < k_tga_header_bytes) {
            return false;
        }
        const uint8_t map = bytes[1];
        const uint8_t type = bytes[2];
        const uint8_t depth = bytes[16];
        const bool mapped = type == 1 || type == 9;
        const bool known = mapped || type == 2 || type == 3 || type == 10 || type == 11;
        return map <= 1 && known && (!mapped || map == 1)
            && (depth == 8 || depth == 15 || depth == 16 || depth == 24 || depth == 32)
            && tga_word(bytes, 12) != 0 && tga_word(bytes, 14) != 0;
    }

    bool is_gray_alpha_tga(std::span<const uint8_t> bytes)
    {
        return (bytes[2] == 3 || bytes[2] == 11) && bytes[16] == 16 && bytes[1] == 0;
    }

    /** FFmpeg reads 16 bit grey TGA as 15 bit colour, so grey with alpha is unpacked here. */
    std::optional<DecodedImage> decode_gray_alpha_tga(std::span<const uint8_t> bytes)
    {
        const uint32_t width = tga_word(bytes, 12);
        const uint32_t height = tga_word(bytes, 14);
        const bool compressed = bytes[2] == 11;
        const bool from_right = (bytes[17] & 0x10U) != 0;
        const bool from_top = (bytes[17] & 0x20U) != 0;

        const size_t pixels = static_cast<size_t>(width) * height;
        size_t at = k_tga_header_bytes + bytes[0];
        if (!compressed && (at > bytes.size() || (bytes.size() - at) / 2 < pixels)) {
            return std::nullopt;
        }
        if (compressed && pixels / 128 > bytes.size()) {
            return std::nullopt;
        }

        std::vector<uint8_t> stored;
        if (!compressed) {
            stored.assign(bytes.begin() + at, bytes.begin() + at + pixels * 2);
        } else {
            stored.reserve(pixels * 2);
            while (stored.size() < pixels * 2) {
                if (at >= bytes.size()) {
                    return std::nullopt;
                }
                const uint8_t packet = bytes[at++];
                const bool repeated = (packet & 0x80U) != 0;
                const size_t count = std::min<size_t>((packet & 0x7FU) + 1, pixels - stored.size() / 2);
                const size_t needed = repeated ? 2 : count * 2;
                if (bytes.size() - at < needed) {
                    return std::nullopt;
                }
                for (size_t i = 0; i < count; ++i) {
                    const size_t source = at + (repeated ? 0 : i * 2);
                    stored.push_back(bytes[source]);
                    stored.push_back(bytes[source + 1]);
                }
                at += needed;
            }
        }

        auto image = ImageData::allocate(width, height, 2, Kakshya::ImageFormat::RG8);
        if (!image) {
            return std::nullopt;
        }
        auto& out = std::get<std::vector<uint8_t>>(image->pixels);
        for (uint32_t y = 0; y < height; ++y) {
            const uint32_t row = from_top ? y : height - 1 - y;
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t column = from_right ? width - 1 - x : x;
                const size_t source = (static_cast<size_t>(y) * width + x) * 2;
                const size_t target = (static_cast<size_t>(row) * width + column) * 2;
                out[target] = stored[source];
                out[target + 1] = stored[source + 1];
            }
        }
        return DecodedImage { std::move(*image), SourcePrecision::U8 };
    }

    uint32_t dds_word(std::span<const uint8_t> bytes, size_t at)
    {
        uint32_t value {};
        std::memcpy(&value, bytes.data() + at, sizeof(value));
        return value;
    }

    constexpr uint32_t four_cc(std::string_view code)
    {
        return static_cast<uint32_t>(code[0]) | (static_cast<uint32_t>(code[1]) << 8U)
            | (static_cast<uint32_t>(code[2]) << 16U) | (static_cast<uint32_t>(code[3]) << 24U);
    }

    std::optional<Kakshya::ImageFormat> format_of_four_cc(uint32_t code)
    {
        using F = Kakshya::ImageFormat;
        switch (code) {
        case four_cc("DXT1"):
            return F::BC1;
        case four_cc("DXT3"):
            return F::BC2;
        case four_cc("DXT5"):
            return F::BC3;
        case four_cc("ATI1"):
        case four_cc("BC4U"):
            return F::BC4;
        case four_cc("BC4S"):
            return F::BC4_SNORM;
        case four_cc("BC5U"):
            return F::BC5;
        case four_cc("BC5S"):
            return F::BC5_SNORM;
        default:
            return std::nullopt;
        }
    }

    std::optional<Kakshya::ImageFormat> format_of_dxgi(uint32_t code)
    {
        using F = Kakshya::ImageFormat;
        switch (code) {
        case 70:
        case 71:
            return F::BC1;
        case 72:
            return F::BC1_SRGB;
        case 73:
        case 74:
            return F::BC2;
        case 75:
            return F::BC2_SRGB;
        case 76:
        case 77:
            return F::BC3;
        case 78:
            return F::BC3_SRGB;
        case 79:
        case 80:
            return F::BC4;
        case 81:
            return F::BC4_SNORM;
        case 82:
        case 83:
            return F::BC5;
        case 84:
            return F::BC5_SNORM;
        case 94:
        case 95:
            return F::BC6H_UFLOAT;
        case 96:
            return F::BC6H_SFLOAT;
        case 97:
        case 98:
            return F::BC7;
        case 99:
            return F::BC7_SRGB;
        default:
            return std::nullopt;
        }
    }

    /**
     * The blocks of a DDS file holding one BC compressed 2D image. nullopt for any
     * other content, including the swizzled and premultiplied variants, which
     * are left to be decoded.
     */
    std::optional<ImageData> read_dds_blocks(std::span<const uint8_t> bytes, bool srgb)
    {
        constexpr size_t k_header_bytes = 128;
        constexpr size_t k_extension_bytes = 20;
        constexpr uint32_t k_four_cc_flag = 0x4;
        constexpr uint32_t k_normal_flag = 0x80000000U;
        constexpr uint32_t k_cube_or_volume = 0x200U | 0x200000U;

        if (bytes.size() < k_header_bytes || dds_word(bytes, 0) != four_cc("DDS ")
            || dds_word(bytes, 4) != 124 || dds_word(bytes, 76) != 32) {
            return std::nullopt;
        }
        const uint32_t flags = dds_word(bytes, 80);
        if ((flags & k_four_cc_flag) == 0 || (flags & k_normal_flag) != 0
            || (dds_word(bytes, 112) & k_cube_or_volume) != 0
            || dds_word(bytes, 32) == four_cc("GIMP")) {
            return std::nullopt;
        }

        const uint32_t code = dds_word(bytes, 84);
        size_t start = k_header_bytes;
        std::optional<Kakshya::ImageFormat> format;
        if (code == four_cc("DX10")) {
            if (bytes.size() < k_header_bytes + k_extension_bytes
                || dds_word(bytes, 132) != 3 || (dds_word(bytes, 136) & 0x4U) != 0 || dds_word(bytes, 140) > 1) {
                return std::nullopt;
            }
            format = format_of_dxgi(dds_word(bytes, 128));
            start += k_extension_bytes;
        } else if (dds_word(bytes, 88) == 0) {
            format = format_of_four_cc(code);
        }

        const uint32_t height = dds_word(bytes, 12);
        const uint32_t width = dds_word(bytes, 16);
        constexpr uint32_t k_max_extent = 1U << 16U;
        if (!format || width == 0 || height == 0 || width > k_max_extent || height > k_max_extent) {
            return std::nullopt;
        }

        const auto full = static_cast<uint32_t>(std::bit_width(std::max(width, height)));
        const uint32_t levels = std::clamp(dds_word(bytes, 28), 1U, full);
        const size_t length = Kakshya::compressed_image_bytes(*format, width, height, levels);
        if (bytes.size() - start < length) {
            return std::nullopt;
        }

        auto image = ImageData::allocate(width, height,
            Portal::Graphics::TextureLoom::get_channel_count(*format),
            srgb ? Kakshya::with_srgb(*format, true) : *format, levels);
        if (!image) {
            return std::nullopt;
        }
        std::memcpy(image->data(), bytes.data() + start, length);
        return image;
    }

    bool is_ktx2(std::span<const uint8_t> bytes)
    {
        constexpr std::array<uint8_t, 12> identifier {
            0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n'
        };
        return bytes.size() >= identifier.size()
            && std::equal(identifier.begin(), identifier.end(), bytes.begin());
    }

    /** One level of a started KTX2 file, written to @p out as @p count blocks or pixels of @p target. */
    bool transcode_level(basist::ktx2_transcoder& file, uint32_t level,
        basist::transcoder_texture_format target, void* out, size_t count)
    {
        return file.transcode_image_level(level, 0, 0, out, static_cast<uint32_t>(count), target);
    }

    /** The little endian value of @p T at a place in a file already known to hold it. */
    template <typename T>
    T ktx2_value(std::span<const uint8_t> bytes, size_t at)
    {
        T value {};
        std::memcpy(&value, bytes.data() + at, sizeof(value));
        return value;
    }

    /** The bytes of one level of a KTX2 file, unpacked under its supercompression. */
    std::optional<std::vector<uint8_t>> ktx2_level(std::span<const uint8_t> bytes, uint32_t level, size_t expected)
    {
        constexpr size_t k_index_at = 80;
        constexpr size_t k_index_entry = 24;
        constexpr uint32_t k_none = 0;
        constexpr uint32_t k_zstd = 2;
        constexpr uint32_t k_zlib = 3;

        const size_t entry = k_index_at + static_cast<size_t>(level) * k_index_entry;
        if (bytes.size() < entry + k_index_entry) {
            return std::nullopt;
        }
        const auto offset = ktx2_value<uint64_t>(bytes, entry);
        const auto length = ktx2_value<uint64_t>(bytes, entry + 8);
        if (offset > bytes.size() || length > bytes.size() - offset) {
            return std::nullopt;
        }
        const uint8_t* stored = bytes.data() + offset;
        const auto scheme = ktx2_value<uint32_t>(bytes, 44);

        if (scheme == k_none) {
            if (length < expected) {
                return std::nullopt;
            }
            return std::vector<uint8_t>(stored, stored + expected);
        }

        std::vector<uint8_t> out(expected);
        if (scheme == k_zstd) {
            const size_t written = ZSTD_decompress(out.data(), out.size(), stored, length);
            if (ZSTD_isError(written) != 0 || written != expected) {
                return std::nullopt;
            }
            return out;
        }
        if (scheme == k_zlib) {
            auto written = static_cast<mz_ulong>(expected);
            if (mz_uncompress(out.data(), &written, stored, static_cast<mz_ulong>(length)) != MZ_OK
                || written != expected) {
                return std::nullopt;
            }
            return out;
        }
        return std::nullopt;
    }

    /** The ImageFormat holding the texels a Vulkan format number names. */
    std::optional<Kakshya::ImageFormat> format_of_ktx2(uint32_t code)
    {
        const auto named = static_cast<vk::Format>(code);
        if (named == vk::Format::eBc1RgbUnormBlock) {
            return Kakshya::ImageFormat::BC1;
        }
        if (named == vk::Format::eBc1RgbSrgbBlock) {
            return Kakshya::ImageFormat::BC1_SRGB;
        }
        if (named == vk::Format::eR8G8B8Srgb) {
            return Kakshya::ImageFormat::RGB8;
        }
        return Portal::Graphics::TextureLoom::from_vulkan_format(named);
    }

    /**
     * A KTX2 file of one 2D image in a Vulkan format ImageFormat holds. Block data
     * is read only when blocks are kept, with every level; other formats give the
     * first level.
     */
    std::optional<ImageData> decode_raw_ktx2(std::span<const uint8_t> bytes, ImageDecodeOptions options)
    {
        using Kakshya::ImageFormat;
        const auto refuse = [](const char* reason) -> std::optional<ImageData> {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "KTX2: {}", reason);
            return std::nullopt;
        };

        constexpr size_t k_header_bytes = 80;
        constexpr uint32_t k_max_extent = 1U << 16U;
        if (bytes.size() < k_header_bytes) {
            return refuse("the file is damaged");
        }
        const auto format = format_of_ktx2(ktx2_value<uint32_t>(bytes, 12));
        const auto width = ktx2_value<uint32_t>(bytes, 20);
        const auto height = ktx2_value<uint32_t>(bytes, 24);
        if (!format) {
            return refuse("its Vulkan format has no ImageFormat");
        }
        if (width == 0 || height == 0 || width > k_max_extent || height > k_max_extent) {
            return refuse("the image has no pixels or is too large");
        }
        if (ktx2_value<uint32_t>(bytes, 28) > 0 || ktx2_value<uint32_t>(bytes, 32) > 1
            || ktx2_value<uint32_t>(bytes, 36) != 1) {
            return refuse("volumes, cube maps and arrays are not read");
        }

        if (Kakshya::block_bytes(*format) > 0) {
            if (!options.keep_blocks) {
                return refuse("block data is read only where blocks are kept");
            }
            const auto full = static_cast<uint32_t>(std::bit_width(std::max(width, height)));
            const uint32_t levels = std::clamp(ktx2_value<uint32_t>(bytes, 40), 1U, full);
            const bool srgb = options.encoding == ColorEncoding::Srgb;
            auto image = ImageData::allocate(width, height,
                Portal::Graphics::TextureLoom::get_channel_count(*format),
                srgb ? Kakshya::with_srgb(*format, true) : *format, levels);
            if (!image) {
                return refuse("the image has no pixels");
            }
            auto* out = static_cast<uint8_t*>(image->data());
            for (uint32_t level = 0; level < levels; ++level) {
                const size_t length = Kakshya::compressed_image_bytes(
                    *format, std::max(width >> level, 1U), std::max(height >> level, 1U));
                const auto held = ktx2_level(bytes, level, length);
                if (!held) {
                    return refuse("a level is damaged or compressed in a way that is not read");
                }
                std::memcpy(out, held->data(), length);
                out += length;
            }
            return image;
        }

        if (*format == ImageFormat::DEPTH16 || *format == ImageFormat::DEPTH24
            || *format == ImageFormat::DEPTH32F || *format == ImageFormat::DEPTH24_STENCIL8) {
            return refuse("depth data is not an image to read");
        }

        const uint32_t channels = Portal::Graphics::TextureLoom::get_channel_count(*format);
        const bool half = *format == ImageFormat::R16F || *format == ImageFormat::RG16F
            || *format == ImageFormat::RGBA16F;
        const bool whole = *format == ImageFormat::R32F || *format == ImageFormat::RG32F
            || *format == ImageFormat::RGB32F || *format == ImageFormat::RGBA32F;
        const bool wide = *format == ImageFormat::R16 || *format == ImageFormat::RG16
            || *format == ImageFormat::RGB16 || *format == ImageFormat::RGBA16;
        const auto precision = half || whole ? SourcePrecision::F32
                                             : (wide ? SourcePrecision::U16 : SourcePrecision::U8);

        const size_t samples = static_cast<size_t>(width) * height * channels;
        const size_t stored_size = half || wide ? 2U : (whole ? 4U : 1U);
        const auto held = ktx2_level(bytes, 0, samples * stored_size);
        if (!held) {
            return refuse("the image is damaged or compressed in a way that is not read");
        }
        const auto target = integer_or_float_format(channels, precision);
        auto image = target ? ImageData::allocate(width, height, channels, *target) : std::nullopt;
        if (!image) {
            return refuse("the image could not be held");
        }

        if (half) {
            auto& out = std::get<std::vector<float>>(image->pixels);
            for (size_t i = 0; i < samples; ++i) {
                out[i] = Kakshya::half_to_float(ktx2_value<uint16_t>(*held, i * 2));
            }
        } else {
            std::memcpy(image->data(), held->data(), held->size());
        }

        if (*format == ImageFormat::BGRA8 || *format == ImageFormat::BGRA8_SRGB) {
            auto& out = std::get<std::vector<uint8_t>>(image->pixels);
            for (size_t at = 0; at + 3 < out.size(); at += 4) {
                std::swap(out[at], out[at + 2]);
            }
        }
        return apply_options(std::move(*image), precision, options);
    }

    /**
     * A KTX2 file of Basis data holding one 2D image. With kept blocks it gives
     * every level as BC7, or BC6H for HDR data, otherwise the pixels of the first.
     */
    std::optional<ImageData> decode_ktx2(std::span<const uint8_t> bytes, ImageDecodeOptions options)
    {
        static std::once_flag initialized;
        std::call_once(initialized, [] { basist::basisu_transcoder_init(); });

        const auto refuse = [](const char* reason) -> std::optional<ImageData> {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "KTX2: {}", reason);
            return std::nullopt;
        };

        if (bytes.size() >= 16 && ktx2_value<uint32_t>(bytes, 12) != 0) {
            return decode_raw_ktx2(bytes, options);
        }

        basist::ktx2_transcoder file;
        if (bytes.size() > std::numeric_limits<uint32_t>::max()
            || !file.init(bytes.data(), static_cast<uint32_t>(bytes.size()))) {
            return refuse("the file is damaged or does not hold Basis data");
        }
        if (file.get_faces() != 1 || file.get_layers() > 1 || file.is_video()) {
            return refuse("cube maps, arrays and video are not read");
        }
        if (!file.start_transcoding()) {
            return refuse("transcoding could not start");
        }

        const uint32_t width = file.get_width();
        const uint32_t height = file.get_height();
        const bool hdr = file.is_hdr();

        if (options.keep_blocks) {
            const auto format = hdr ? Kakshya::ImageFormat::BC6H_UFLOAT : Kakshya::ImageFormat::BC7;
            const auto target = hdr
                ? basist::transcoder_texture_format::cTFBC6H
                : basist::transcoder_texture_format::cTFBC7_RGBA;
            const auto full = static_cast<uint32_t>(std::bit_width(std::max(width, height)));
            const uint32_t levels = std::clamp(file.get_levels(), 1U, std::max(full, 1U));

            auto image = ImageData::allocate(width, height, hdr ? 3 : 4,
                options.encoding == ColorEncoding::Srgb ? Kakshya::with_srgb(format, true) : format, levels);
            if (!image) {
                return refuse("the image has no pixels");
            }
            auto* out = static_cast<uint8_t*>(image->data());
            for (uint32_t level = 0; level < levels; ++level) {
                const uint32_t level_width = std::max(width >> level, 1U);
                const uint32_t level_height = std::max(height >> level, 1U);
                const size_t length = Kakshya::compressed_image_bytes(format, level_width, level_height);
                if (!transcode_level(file, level, target, out, length / Kakshya::block_bytes(format))) {
                    return refuse("a level could not be transcoded");
                }
                out += length;
            }
            return image;
        }

        const size_t pixels = static_cast<size_t>(width) * height;
        if (hdr) {
            std::vector<uint16_t> halves(pixels * 4);
            auto image = ImageData::allocate(width, height, 4, Kakshya::ImageFormat::RGBA32F);
            if (!image
                || !transcode_level(file, 0, basist::transcoder_texture_format::cTFRGBA_HALF, halves.data(), pixels)) {
                return refuse("the image could not be transcoded");
            }
            std::ranges::transform(halves, std::get<std::vector<float>>(image->pixels).begin(),
                [](uint16_t half) { return Kakshya::half_to_float(half); });
            return apply_options(std::move(*image), SourcePrecision::F32, options);
        }

        auto image = ImageData::allocate(width, height, 4, Kakshya::ImageFormat::RGBA8);
        if (!image
            || !transcode_level(file, 0, basist::transcoder_texture_format::cTFRGBA32, image->data(), pixels)) {
            return refuse("the image could not be transcoded");
        }
        if (!file.get_has_alpha()) {
            image = reshape_channels(*image, SourcePrecision::U8, 3);
            if (!image) {
                return refuse("the image could not be reshaped");
            }
        }
        return apply_options(std::move(*image), SourcePrecision::U8, options);
    }

    /** The codec of an image's content, AV_CODEC_ID_NONE for what is not a readable image. */
    AVCodecID identify(std::span<const uint8_t> bytes)
    {
        FFmpegDemuxContext demux;
        if (demux.open_memory(bytes) && demux.stream_count() > 0) {
            switch (const AVCodecID id = demux.get_stream(0)->codecpar->codec_id) {
            case AV_CODEC_ID_APNG:
                return AV_CODEC_ID_PNG;
            case AV_CODEC_ID_PNG:
            case AV_CODEC_ID_MJPEG:
            case AV_CODEC_ID_BMP:
            case AV_CODEC_ID_WEBP:
            case AV_CODEC_ID_TIFF:
            case AV_CODEC_ID_PSD:
            case AV_CODEC_ID_GIF:
            case AV_CODEC_ID_RADIANCE_HDR:
            case AV_CODEC_ID_PPM:
            case AV_CODEC_ID_PGM:
            case AV_CODEC_ID_PBM:
            case AV_CODEC_ID_PAM:
            case AV_CODEC_ID_DDS:
                return id;
            default:
                break;
            }
        }
        return is_tga(bytes) ? AV_CODEC_ID_TARGA : AV_CODEC_ID_NONE;
    }

    /** Whether an EXR is multipart or DWA compressed, which tinyexr does not decode. */
    bool is_beyond_tinyexr(std::span<const uint8_t> bytes)
    {
        EXRVersion version;
        if (ParseEXRVersionFromMemory(&version, bytes.data(), bytes.size()) != TINYEXR_SUCCESS) {
            return false;
        }
        if (version.multipart) {
            return true;
        }

        constexpr std::string_view attribute { "compression\0compression\0", 24 };
        const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        const size_t found = text.find(attribute);
        const size_t value = found + attribute.size() + sizeof(uint32_t);
        if (found == std::string_view::npos || value >= bytes.size()) {
            return false;
        }
        return bytes[value] == TINYEXR_COMPRESSIONTYPE_DWAA || bytes[value] == TINYEXR_COMPRESSIONTYPE_DWAB;
    }

    /** EXR pixels, always float, brought to the requested channels and encoding. */
    std::optional<ImageData> apply_exr_options(ImageData image, ImageDecodeOptions options)
    {
        if (options.encoding == ColorEncoding::Srgb) {
            auto& pixels = std::get<std::vector<float>>(image.pixels);
            Kinesis::srgb_decode_f32(pixels, pixels, image.channels);
        }
        if (options.desired_channels != 0
            && static_cast<uint32_t>(options.desired_channels) != image.channels) {
            return reshape_float(image, static_cast<uint32_t>(options.desired_channels));
        }
        return image;
    }

} // namespace

ImageReader::ImageReader(ImageDecodeOptions options,
    std::optional<Kakshya::Region> region)
    : m_decode_options(options)
    , m_region(std::move(region))
    , m_is_open(false)
{
}

ImageReader::~ImageReader()
{
    close();
}

bool ImageReader::can_read(const std::string& filepath) const
{
    auto ext = std::filesystem::path(filepath).extension().string();
    if (!ext.empty() && ext[0] == '.') {
        ext = ext.substr(1);
    }

    return std::ranges::find(readable_extensions(), ext) != readable_extensions().end();
}

bool ImageReader::open(const std::string& filepath, FileReadOptions /*options*/)
{
    if (m_is_open) {
        close();
    }

    if (!can_read(filepath)) {
        m_last_error = "Unsupported image format: " + filepath;
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, m_last_error);
        return false;
    }

    auto resolved = resolve_path(filepath);

    m_image_data = decode_file(resolved, m_decode_options, m_region);

    if (!m_image_data) {
        m_last_error = "Failed to load image data";
        return false;
    }

    m_filepath = filepath;
    m_is_open = true;

    MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
        "Opened image: {} ({}x{}, {} channels)",
        filepath, m_image_data->width, m_image_data->height, m_image_data->channels);

    return true;
}

void ImageReader::close()
{
    if (m_is_open) {
        m_image_data.reset();
        m_filepath.clear();
        m_is_open = false;
    }
}

bool ImageReader::is_open() const
{
    return m_is_open;
}

std::optional<FileMetadata> ImageReader::get_metadata() const
{
    if (!m_is_open || !m_image_data) {
        return std::nullopt;
    }

    FileMetadata meta;
    if (m_image_data->as_uint8()) {
        meta.format = "8-bit";
    } else if (m_image_data->as_float()) {
        meta.format = "32-bit float";
    } else {
        switch (m_image_data->format) {
        case Kakshya::ImageFormat::R16F:
        case Kakshya::ImageFormat::RG16F:
        case Kakshya::ImageFormat::RGBA16F:
            meta.format = "16-bit float";
            break;
        default:
            meta.format = "16-bit";
            break;
        }
    }

    meta.set(ImageInfo {
        .width = m_image_data->width,
        .height = m_image_data->height,
        .modality = Kakshya::DataModality::IMAGE_COLOR,
    });

    return meta;
}

std::vector<FileRegion> ImageReader::get_regions() const
{
    // Images don't typically have regions
    return {};
}

std::vector<Kakshya::DataVariant> ImageReader::read_all()
{
    if (!m_is_open || !m_image_data) {
        m_last_error = "No image open";
        return {};
    }

    return std::visit(
        [](const auto& vec) -> std::vector<Kakshya::DataVariant> {
            return { Kakshya::DataVariant { vec } };
        },
        m_image_data->pixels);
}

std::vector<Kakshya::DataVariant> ImageReader::read_region(const FileRegion& region)
{
    if (!m_is_open || !m_image_data) {
        m_last_error = "No image open";
        return {};
    }

    if (region.start_coordinates.size() < 2 || region.end_coordinates.size() < 2) {
        m_last_error = "Invalid region coordinates for image";
        return {};
    }

    const auto x_start = region.start_coordinates[0];
    const auto y_start = region.start_coordinates[1];
    const auto x_end = region.end_coordinates[0];
    const auto y_end = region.end_coordinates[1];

    if (x_start > x_end || y_start > y_end
        || x_end > m_image_data->width || y_end > m_image_data->height) {
        m_last_error = "Region out of bounds";
        return {};
    }

    const size_t region_width = static_cast<size_t>(x_end - x_start);
    const size_t region_height = static_cast<size_t>(y_end - y_start);

    return std::visit([&](const auto& source) -> std::vector<Kakshya::DataVariant> {
        using Element = typename std::decay_t<decltype(source)>::value_type;
        const size_t row_elements = region_width * m_image_data->channels;
        std::vector<Element> region_data(region_height * row_elements);
        for (size_t y = 0; y < region_height && row_elements != 0; ++y) {
            const size_t source_offset =
                ((static_cast<size_t>(y_start) + y) * m_image_data->width + x_start)
                * m_image_data->channels;
            std::copy_n(source.data() + source_offset, row_elements,
                region_data.data() + y * row_elements);
        }
        return { Kakshya::DataVariant { std::move(region_data) } };
    }, m_image_data->pixels);
}

std::shared_ptr<Kakshya::SignalSourceContainer> ImageReader::create_container()
{
    m_last_error = "Images use direct GPU texture creation, not containers";
    return nullptr;
}

bool ImageReader::load_into_container(std::shared_ptr<Kakshya::SignalSourceContainer> /*container*/)
{
    m_last_error = "Images cannot be loaded into SignalSourceContainer";
    return false;
}

std::vector<uint64_t> ImageReader::get_read_position() const
{
    return { 0, 0 };
}

bool ImageReader::seek(const std::vector<uint64_t>& /*position*/)
{
    return true;
}

std::vector<std::string> ImageReader::get_supported_extensions() const
{
    return readable_extensions();
}

std::type_index ImageReader::get_data_type() const
{
    if (!m_image_data) {
        return typeid(std::vector<uint8_t>);
    }
    return std::visit([](const auto& pixels) -> std::type_index {
        return typeid(pixels);
    }, m_image_data->pixels);
}

std::type_index ImageReader::get_container_type() const
{
    return typeid(void);
}

std::string ImageReader::get_last_error() const
{
    return m_last_error;
}

bool ImageReader::supports_streaming() const
{
    return false;
}

uint64_t ImageReader::get_preferred_chunk_size() const
{
    return 0;
}

size_t ImageReader::get_num_dimensions() const
{
    return 2;
}

std::vector<uint64_t> ImageReader::get_dimension_sizes() const
{
    if (!m_is_open || !m_image_data) {
        return {};
    }
    return { m_image_data->width, m_image_data->height };
}

//==============================================================================
// Decoding
//==============================================================================

std::optional<ImageData> ImageReader::decode(
    const void* data, size_t size, ImageDecodeOptions options)
{
    if (!data || size == 0) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "Invalid memory buffer for image loading");
        return std::nullopt;
    }
    if (options.desired_channels < 0 || options.desired_channels > 4) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "Requested channel count is out of range");
        return std::nullopt;
    }
    if (!m_codec) {
        m_codec = std::make_unique<ImageCodecContext>();
    }

    const std::span bytes(static_cast<const uint8_t*>(data), size);

    if (is_ktx2(bytes)) {
        return decode_ktx2(bytes, options);
    }

    if (options.keep_blocks) {
        if (auto blocks = read_dds_blocks(bytes, options.encoding == ColorEncoding::Srgb)) {
            return blocks;
        }
    }
    const bool exr = size >= 4 && bytes[0] == 0x76 && bytes[1] == 0x2F
        && bytes[2] == 0x31 && bytes[3] == 0x01;

    if (exr && !is_beyond_tinyexr(bytes)) {
        auto image = load_exr_from_memory(bytes.data(), bytes.size());
        return image ? apply_exr_options(std::move(*image), options) : std::nullopt;
    }

    const AVCodecID id = exr ? AV_CODEC_ID_EXR : identify(bytes);
    if (id == AV_CODEC_ID_NONE) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "Failed to decode image: the content is not a readable image");
        return std::nullopt;
    }

    std::optional<DecodedImage> decoded;
    if (id == AV_CODEC_ID_TARGA && is_gray_alpha_tga(bytes)) {
        decoded = decode_gray_alpha_tga(bytes);
    } else if (const AVFrame* frame = m_codec->decode(id, bytes)) {
        decoded = image_from_frame(*m_codec, *frame, id);
    }
    if (!decoded) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "Failed to decode image: {}",
            m_codec->last_error().empty() ? "unsupported pixel layout or truncated data" : m_codec->last_error());
        return std::nullopt;
    }

    if (!exr) {
        return apply_options(std::move(decoded->first), decoded->second, options);
    }
    if (decoded->second != SourcePrecision::F32) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "EXR: uint pixel type channels are not supported");
        return std::nullopt;
    }
    if (decoded->first.channels == 3) {
        auto padded = reshape_float(decoded->first, 4);
        if (!padded) {
            return std::nullopt;
        }
        decoded->first = std::move(*padded);
    }
    return apply_exr_options(std::move(decoded->first), options);
}

std::optional<ImageData> ImageReader::decode_file(
    const std::filesystem::path& path, ImageDecodeOptions options,
    std::optional<Kakshya::Region> region)
{
    auto resolved = std::filesystem::path(resolve_path(path.string()));
    if (!std::filesystem::exists(resolved)) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "Image file not found: {}", resolved.string());
        return std::nullopt;
    }

    std::ifstream file(resolved, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "Failed to open image file: {}", resolved.string());
        return std::nullopt;
    }

    std::streamsize file_size = file.tellg();
    if (file_size <= 0) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "Image file is empty or its size is unavailable: {}", resolved.string());
        return std::nullopt;
    }
    file.seekg(0, std::ios::beg);

    std::vector<unsigned char> file_buffer(file_size);
    if (!file.read(reinterpret_cast<char*>(file_buffer.data()), file_size)) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "Failed to read image file: {}", resolved.string());
        return std::nullopt;
    }
    file.close();

    if (region) {
        options.keep_blocks = false;
    }
    auto result = decode(file_buffer.data(), file_buffer.size(), options);
    if (!result) {
        return std::nullopt;
    }
    MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
        "Loaded image: {} ({}x{}, {} channels, format {})",
        resolved.filename().string(), result->width, result->height,
        result->channels, static_cast<int>(result->format));
    if (region) {
        return crop_image(*result, *region);
    }
    return result;
}

//==============================================================================
// Static Utility Methods
//==============================================================================

std::optional<ImageData> ImageReader::load(
    const std::filesystem::path& path, ImageDecodeOptions options,
    std::optional<Kakshya::Region> region)
{
    ImageReader reader;
    return reader.decode_file(path, options, std::move(region));
}

std::optional<ImageData> ImageReader::load(
    const std::string& path, ImageDecodeOptions options,
    std::optional<Kakshya::Region> region)
{
    return load(std::filesystem::path(path), options, std::move(region));
}

std::optional<ImageData> ImageReader::load_from_memory(
    const void* data, size_t size, ImageDecodeOptions options)
{
    ImageReader reader;
    return reader.decode(data, size, options);
}

std::shared_ptr<Core::VKImage> ImageReader::load_texture(
    const std::string& path, ImageDecodeOptions options,
    std::optional<Kakshya::Region> region)
{
    auto& mgr = Portal::Graphics::get_texture_manager();
    options.keep_blocks = mgr.supports_block_compression();

    auto image_data = load(path, options, std::move(region));
    if (!image_data) {
        return nullptr;
    }

    auto texture = mgr.create_2d(
        image_data->width,
        image_data->height,
        image_data->format,
        image_data->data(),
        image_data->mip_levels);

    if (texture) {
        MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
            "Created GPU texture from image: {}", path);
    }

    return texture;
}

std::optional<ImageData> ImageReader::get_image_data() const
{
    return m_image_data;
}

std::shared_ptr<Buffers::TextureBuffer> ImageReader::create_texture_buffer()
{
    if (!m_is_open || !m_image_data) {
        m_last_error = "No image open";
        return nullptr;
    }

    auto tex_buffer = std::make_shared<Buffers::TextureBuffer>(
        m_image_data->width, m_image_data->height,
        m_image_data->format, m_image_data->data());

    MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
        "Created TextureBuffer from image: {}x{} ({} bytes)",
        m_image_data->width, m_image_data->height, tex_buffer->get_size_bytes());

    return tex_buffer;
}

bool ImageReader::load_into_buffer(const std::shared_ptr<Buffers::VKBuffer>& buffer)
{
    if (!m_is_open || !m_image_data) {
        m_last_error = "No image open";
        return false;
    }

    if (!buffer || !buffer->is_initialized()) {
        m_last_error = "Invalid or uninitialized buffer";
        return false;
    }

    size_t required_size = m_image_data->byte_size();
    if (buffer->get_size_bytes() < required_size) {
        m_last_error = "Buffer too small for image data";
        return false;
    }

    Buffers::upload_to_gpu(
        m_image_data->data(),
        required_size,
        buffer);

    MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
        "Loaded image into VKBuffer: {}x{} ({} bytes)",
        m_image_data->width, m_image_data->height, required_size);

    return true;
}

} // namespace MayaFlux::IO
