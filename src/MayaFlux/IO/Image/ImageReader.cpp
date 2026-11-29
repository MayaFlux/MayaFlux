#include "ImageReader.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"

#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Buffers/Textures/TextureBuffer.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kinesis/ColorSpace.hpp"

#ifdef MAYAFLUX_ARCH_X64
#define STBI_SSE2
#ifdef MAYAFLUX_COMPILER_MSVC
#include <immintrin.h>
#endif
#endif

#ifdef MAYAFLUX_ARCH_ARM64
#define STBI_NEON
#endif

#define STBI_NO_FAILURE_STRINGS
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO

#if __has_include("stb/stb_image.h")
#include "stb/stb_image.h"
#elif __has_include("stb_image.h")
#include "stb_image.h"
#else
#error "stb_image.h not found"
#endif

#include <tinyexr.h>

#include <cstddef>
#include <fstream>

namespace MayaFlux::IO {

namespace {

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

    std::optional<ImageData> copy_native(const void* decoded, SourcePrecision precision,
        uint32_t width, uint32_t height, uint32_t channels)
    {
        const auto format = integer_or_float_format(channels, precision);
        if (!format) {
            return std::nullopt;
        }
        auto result = ImageData::allocate(width, height, channels, *format);
        if (!result) {
            return std::nullopt;
        }
        std::memcpy(result->data(), decoded, result->byte_size());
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

    std::optional<ImageData> decode_stb_from_memory(
        const unsigned char* bytes, size_t size, ImageDecodeOptions options)
    {
        if (size > static_cast<size_t>(std::numeric_limits<int>::max())
            || options.desired_channels < 0 || options.desired_channels > 4) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "Image byte count or requested channel count is out of range");
            return std::nullopt;
        }

        const int byte_count = static_cast<int>(size);
        int width {}, height {}, source_channels {};
        if (!stbi_info_from_memory(bytes, byte_count, &width, &height, &source_channels)) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "Failed to inspect image");
            return std::nullopt;
        }

        SourcePrecision precision = SourcePrecision::U8;
        if (stbi_is_hdr_from_memory(bytes, byte_count)) {
            precision = SourcePrecision::F32;
        } else if (stbi_is_16_bit_from_memory(bytes, byte_count)) {
            precision = SourcePrecision::U16;
        }

        const bool srgb = options.encoding == ColorEncoding::Srgb;
        const bool reduce_in_linear = srgb && options.desired_channels != 0
            && options.desired_channels < source_channels;
        const int requested = reduce_in_linear ? 0 : options.desired_channels;

        void* decoded = nullptr;
        switch (precision) {
        case SourcePrecision::U8:
            decoded = stbi_load_from_memory(bytes, byte_count,
                &width, &height, &source_channels, requested);
            break;
        case SourcePrecision::U16:
            decoded = stbi_load_16_from_memory(bytes, byte_count,
                &width, &height, &source_channels, requested);
            break;
        case SourcePrecision::F32:
            decoded = stbi_loadf_from_memory(bytes, byte_count,
                &width, &height, &source_channels, requested);
            break;
        }

        if (!decoded) {
            const auto* reason = stbi_failure_reason();
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "Failed to decode image: {}", reason ? reason : "failure details unavailable");
            return std::nullopt;
        }
        if (width <= 0 || height <= 0 || source_channels <= 0) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "Decoded image has unsupported dimensions");
            stbi_image_free(decoded);
            return std::nullopt;
        }

        const int channels = requested != 0 ? requested : source_channels;
        const auto w = static_cast<uint32_t>(width);
        const auto h = static_cast<uint32_t>(height);
        const auto c = static_cast<uint32_t>(channels);

        std::optional<ImageData> result;
        if (!srgb) {
            result = copy_native(decoded, precision, w, h, c);
        } else if (!reduce_in_linear && precision == SourcePrecision::U8 && c == 4) {
            result = ImageData::allocate(w, h, 4, Kakshya::ImageFormat::RGBA8_SRGB);
            if (result) {
                std::memcpy(result->data(), decoded, result->byte_size());
            }
        } else {
            result = decode_srgb_to_float(decoded, precision, w, h, c);
        }
        stbi_image_free(decoded);

        if (!result) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "Decoded image has unsupported channel layout");
            return std::nullopt;
        }
        if (reduce_in_linear) {
            return reshape_float(*result, static_cast<uint32_t>(options.desired_channels));
        }
        return result;
    }

    std::optional<ImageData> decode_exr_from_memory(
        const unsigned char* bytes, size_t size, ImageDecodeOptions options)
    {
        auto image = load_exr_from_memory(bytes, size);
        if (!image) {
            return std::nullopt;
        }
        if (options.encoding == ColorEncoding::Srgb) {
            auto& pixels = std::get<std::vector<float>>(image->pixels);
            Kinesis::srgb_decode_f32(pixels, pixels, image->channels);
        }
        if (options.desired_channels != 0
            && static_cast<uint32_t>(options.desired_channels) != image->channels) {
            return reshape_float(*image, static_cast<uint32_t>(options.desired_channels));
        }
        return image;
    }

    std::optional<ImageData> decode_image_from_memory(
        const unsigned char* bytes, size_t size, ImageDecodeOptions options)
    {
        if (!bytes || size == 0) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "Invalid memory buffer for image loading");
            return std::nullopt;
        }
        if (size >= 4 && bytes[0] == 0x76 && bytes[1] == 0x2F
            && bytes[2] == 0x31 && bytes[3] == 0x01) {
            return decode_exr_from_memory(bytes, size, options);
        }
        return decode_stb_from_memory(bytes, size, options);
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

    static const std::vector<std::string> supported = {
        "png", "jpg", "jpeg", "bmp", "tga", "psd", "gif", "hdr", "pic", "pnm",
        "exr"
    };

    return std::ranges::find(supported, ext) != supported.end();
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

    m_image_data = load(resolved, m_decode_options, m_region);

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
    return { "png", "jpg", "jpeg", "bmp", "tga", "psd", "gif", "hdr", "pic", "pnm",
        "exr" };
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
// Static Utility Methods
//==============================================================================

std::optional<ImageData> ImageReader::load(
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

    auto result = decode_image_from_memory(file_buffer.data(), file_buffer.size(), options);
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

std::optional<ImageData> ImageReader::load(
    const std::string& path, ImageDecodeOptions options,
    std::optional<Kakshya::Region> region)
{
    return load(std::filesystem::path(path), options, std::move(region));
}

std::optional<ImageData> ImageReader::load_from_memory(
    const void* data, size_t size, ImageDecodeOptions options)
{
    return decode_image_from_memory(static_cast<const unsigned char*>(data), size, options);
}

std::shared_ptr<Core::VKImage> ImageReader::load_texture(
    const std::string& path, ImageDecodeOptions options,
    std::optional<Kakshya::Region> region)
{
    auto image_data = load(path, options, std::move(region));
    if (!image_data) {
        return nullptr;
    }

    auto& mgr = Portal::Graphics::get_texture_manager();
    auto texture = mgr.create_2d(
        image_data->width,
        image_data->height,
        image_data->format,
        image_data->data());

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
