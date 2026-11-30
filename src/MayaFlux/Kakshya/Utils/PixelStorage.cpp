#include "PixelStorage.hpp"

#include "MayaFlux/Kakshya/NDData/SmallFloat.hpp"
#include "MayaFlux/Kinesis/ColorSpace.hpp"
#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"

namespace MayaFlux::Kakshya {

size_t storage_element_size(ImageFormat format)
{
    switch (format) {
    case ImageFormat::R8:
    case ImageFormat::RG8:
    case ImageFormat::RGB8:
    case ImageFormat::RGBA8:
    case ImageFormat::RGBA8_SRGB:
    case ImageFormat::BGRA8:
    case ImageFormat::BGRA8_SRGB:
    case ImageFormat::DEPTH24:
    case ImageFormat::DEPTH24_STENCIL8:
        return 1;

    case ImageFormat::R16:
    case ImageFormat::RG16:
    case ImageFormat::RGB16:
    case ImageFormat::RGBA16:
    case ImageFormat::R16F:
    case ImageFormat::RG16F:
    case ImageFormat::RGBA16F:
    case ImageFormat::DEPTH16:
        return 2;

    case ImageFormat::R32F:
    case ImageFormat::RG32F:
    case ImageFormat::RGB32F:
    case ImageFormat::RGBA32F:
    case ImageFormat::DEPTH32F:
        return 4;

    default:
        return 1;
    }
}

size_t block_bytes(ImageFormat format)
{
    switch (format) {
    case ImageFormat::BC1:
    case ImageFormat::BC1_SRGB:
    case ImageFormat::BC4:
    case ImageFormat::BC4_SNORM:
        return 8;

    case ImageFormat::BC2:
    case ImageFormat::BC2_SRGB:
    case ImageFormat::BC3:
    case ImageFormat::BC3_SRGB:
    case ImageFormat::BC5:
    case ImageFormat::BC5_SNORM:
    case ImageFormat::BC6H_UFLOAT:
    case ImageFormat::BC6H_SFLOAT:
    case ImageFormat::BC7:
    case ImageFormat::BC7_SRGB:
        return 16;

    default:
        return 0;
    }
}

size_t compressed_image_bytes(ImageFormat format, uint32_t width, uint32_t height, uint32_t levels)
{
    const size_t block = block_bytes(format);
    size_t total = 0;
    for (uint32_t level = 0; level < levels; ++level) {
        const size_t columns = (static_cast<size_t>(std::max(width >> level, 1U)) + 3) / 4;
        const size_t rows = (static_cast<size_t>(std::max(height >> level, 1U)) + 3) / 4;
        total += columns * rows * block;
    }
    return total;
}

ImageFormat with_srgb(ImageFormat format, bool srgb)
{
    constexpr std::array<std::pair<ImageFormat, ImageFormat>, 6> pairs { {
        { ImageFormat::RGBA8, ImageFormat::RGBA8_SRGB },
        { ImageFormat::BGRA8, ImageFormat::BGRA8_SRGB },
        { ImageFormat::BC1, ImageFormat::BC1_SRGB },
        { ImageFormat::BC2, ImageFormat::BC2_SRGB },
        { ImageFormat::BC3, ImageFormat::BC3_SRGB },
        { ImageFormat::BC7, ImageFormat::BC7_SRGB },
    } };
    for (const auto& [linear, encoded] : pairs) {
        if (format == linear || format == encoded) {
            return srgb ? encoded : linear;
        }
    }
    return format;
}

ImageFormat decompressed_format(ImageFormat format)
{
    switch (format) {
    case ImageFormat::BC1_SRGB:
    case ImageFormat::BC2_SRGB:
    case ImageFormat::BC3_SRGB:
    case ImageFormat::BC7_SRGB:
        return ImageFormat::RGBA8_SRGB;

    case ImageFormat::BC4_SNORM:
    case ImageFormat::BC5_SNORM:
    case ImageFormat::BC6H_UFLOAT:
    case ImageFormat::BC6H_SFLOAT:
        return ImageFormat::RGBA16F;

    case ImageFormat::BC1:
    case ImageFormat::BC2:
    case ImageFormat::BC3:
    case ImageFormat::BC4:
    case ImageFormat::BC5:
    case ImageFormat::BC7:
        return ImageFormat::RGBA8;

    default:
        return format;
    }
}

bool is_float_format(ImageFormat format)
{
    switch (format) {
    case ImageFormat::R16F:
    case ImageFormat::RG16F:
    case ImageFormat::RGBA16F:
    case ImageFormat::R32F:
    case ImageFormat::RG32F:
    case ImageFormat::RGB32F:
    case ImageFormat::RGBA32F:
    case ImageFormat::DEPTH32F:
        return true;
    default:
        return false;
    }
}

namespace {

    template <typename T>
    void blend_typed(std::span<const uint8_t> a, std::span<const uint8_t> b, uint8_t* out, double weight)
    {
        const auto* from = reinterpret_cast<const T*>(a.data());
        const auto* to = reinterpret_cast<const T*>(b.data());
        auto* dest = reinterpret_cast<T*>(out);
        const size_t count = a.size() / sizeof(T);
        const double rounding = std::is_integral_v<T> ? 0.5 : 0.0;

        for (size_t i = 0; i < count; ++i) {
            const auto x = static_cast<double>(from[i]);
            dest[i] = static_cast<T>(x + (static_cast<double>(to[i]) - x) * weight + rounding);
        }
    }

}

bool blend_frames(ImageFormat format, std::span<const uint8_t> a, std::span<const uint8_t> b,
    uint8_t* out, double weight)
{
    if (a.size() != b.size()) {
        return false;
    }

    if (format == ImageFormat::RGBA8_SRGB || format == ImageFormat::BGRA8_SRGB) {
        if (a.size() % 4 != 0)
            return false;
        const float second_weight = static_cast<float>(weight);
        const float first_weight = 1.0F - second_weight;
        for (size_t pixel = 0; pixel < a.size(); pixel += 4) {
            const auto decode = [pixel](std::span<const uint8_t> source) {
                return Kinesis::srgb_to_linear(glm::vec3 {
                    static_cast<float>(source[pixel]),
                    static_cast<float>(source[pixel + 1]),
                    static_cast<float>(source[pixel + 2]) }
                    / 255.0F);
            };
            const glm::vec3 linear_a = decode(a);
            const glm::vec3 linear_b = decode(b);
            const glm::vec3 encoded = Kinesis::linear_to_srgb(
                linear_a * first_weight + linear_b * second_weight);
            for (size_t channel = 0; channel < 3; ++channel) {
                out[pixel + channel] = static_cast<uint8_t>(std::lround(
                    std::clamp(encoded[static_cast<int>(channel)], 0.0F, 1.0F) * 255.0F));
            }
            out[pixel + 3] = static_cast<uint8_t>(std::lround(
                static_cast<double>(a[pixel + 3]) * (1.0 - weight)
                + static_cast<double>(b[pixel + 3]) * weight));
        }
        return true;
    }

    switch (storage_element_size(format)) {
    case 1:
        blend_typed<uint8_t>(a, b, out, weight);
        return true;
    case 4:
        blend_typed<float>(a, b, out, weight);
        return true;
    default:
        return false;
    }
}

DataVariant make_empty_storage(ImageFormat format, size_t element_count)
{
    switch (storage_element_size(format)) {
    case 2:
        return std::vector<uint16_t>(element_count, 0U);
    case 4:
        return std::vector<float>(element_count, 0.0F);
    default:
        return std::vector<uint8_t>(element_count, 0U);
    }
}

double read_normalized_at(const DataVariant& v,
    ImageFormat format,
    const std::optional<DataDimension::ValueRange>& range,
    size_t elem_index)
{
    return std::visit(
        [&](const auto& vec) -> double {
            using T = typename std::decay_t<decltype(vec)>::value_type;

            if constexpr (std::is_same_v<T, uint8_t>
                || std::is_same_v<T, uint16_t>
                || std::is_same_v<T, float>) {

                if (elem_index >= vec.size())
                    return 0.0;

                double raw {};
                double type_max = 1.0;

                if constexpr (std::is_same_v<T, uint8_t>) {
                    raw = static_cast<double>(vec[elem_index]);
                    type_max = 255.0;
                } else if constexpr (std::is_same_v<T, uint16_t>) {
                    if (is_float_format(format)) {
                        raw = static_cast<double>(half_to_float(vec[elem_index]));
                    } else {
                        raw = static_cast<double>(vec[elem_index]);
                        type_max = 65535.0;
                    }
                } else {
                    raw = static_cast<double>(vec[elem_index]);
                }

                if (!range)
                    return raw / type_max;

                if (range->invalid && raw == *range->invalid)
                    return std::numeric_limits<double>::quiet_NaN();

                const double span = range->max - range->min;
                if (span <= 0.0)
                    return 0.0;

                return std::clamp((raw - range->min) / span, 0.0, 1.0);
            } else {
                return 0.0;
            }
        },
        v);
}

double read_normalized_at(const DataVariant& v, ImageFormat format, size_t elem_index)
{
    return read_normalized_at(v, format, std::nullopt, elem_index);
}

void write_normalized_at(DataVariant& v,
    ImageFormat format,
    const std::optional<DataDimension::ValueRange>& range,
    size_t elem_index,
    double value)
{
    std::visit(
        [&](auto& vec) {
            using T = typename std::decay_t<decltype(vec)>::value_type;

            if constexpr (std::is_same_v<T, uint8_t>
                || std::is_same_v<T, uint16_t>
                || std::is_same_v<T, float>) {

                if (elem_index >= vec.size())
                    return;

                double raw {};

                if (range) {
                    if (std::isnan(value)) {
                        if (!range->invalid)
                            return;
                        raw = *range->invalid;
                    } else {
                        raw = range->min
                            + std::clamp(value, 0.0, 1.0) * (range->max - range->min);
                    }
                } else if constexpr (std::is_same_v<T, uint8_t>) {
                    raw = std::clamp(value * 255.0, 0.0, 255.0);
                } else if constexpr (std::is_same_v<T, uint16_t>) {
                    raw = is_float_format(format)
                        ? value
                        : std::clamp(value * 65535.0, 0.0, 65535.0);
                } else {
                    raw = value;
                }

                if constexpr (std::is_same_v<T, uint8_t>) {
                    vec[elem_index] = static_cast<uint8_t>(std::clamp(raw, 0.0, 255.0));
                } else if constexpr (std::is_same_v<T, uint16_t>) {
                    if (is_float_format(format)) {
                        vec[elem_index] = float_to_half(static_cast<float>(raw));
                    } else {
                        vec[elem_index] = static_cast<uint16_t>(std::clamp(raw, 0.0, 65535.0));
                    }
                } else {
                    vec[elem_index] = static_cast<float>(raw);
                }
            }
        },
        v);
}

void write_normalized_at(DataVariant& v, ImageFormat format,
    size_t elem_index, double value)
{
    write_normalized_at(v, format, std::nullopt, elem_index, value);
}

bool format_has_variant_storage(ImageFormat format)
{
    const uint32_t channels = Portal::Graphics::TextureLoom::get_channel_count(format);
    return channels > 0
        && storage_element_size(format) * channels
        == Portal::Graphics::TextureLoom::get_bytes_per_pixel(format);
}

bool is_depth_format(ImageFormat format)
{
    switch (format) {
    case ImageFormat::DEPTH16:
    case ImageFormat::DEPTH24:
    case ImageFormat::DEPTH32F:
    case ImageFormat::DEPTH24_STENCIL8:
        return true;
    default:
        return false;
    }
}

} // namespace MayaFlux::Kakshya
