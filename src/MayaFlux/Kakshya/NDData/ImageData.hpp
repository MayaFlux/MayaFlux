#pragma once

namespace MayaFlux::Kakshya {

/**
 * @enum ImageFormat
 * @brief User-friendly image format enum
 *
 * Abstracts Vulkan formats for API convenience. Portal maps it to
 * vk::Format; this layer carries no Vulkan types.
 */
enum class ImageFormat : uint8_t {
    // Normalized formats
    R8, ///< Single channel 8-bit
    RG8, ///< Two channel 8-bit
    RGB8, ///< Three channel 8-bit
    RGBA8, ///< Four channel 8-bit
    RGBA8_SRGB, ///< Four channel 8-bit sRGB

    BGRA8, ///< 8-bit BGRA unsigned normalized
    BGRA8_SRGB, ///< 8-bit BGRA sRGB

    // Floating point formats
    R16F, ///< Single channel 16-bit float
    RG16F, ///< Two channel 16-bit float
    RGBA16F, ///< Four channel 16-bit float
    R32F, ///< Single channel 32-bit float
    RG32F, ///< Two channel 32-bit float
    RGBA32F, ///< Four channel 32-bit float

    R16, ///< Single channel 16-bit unsigned integer
    RG16, ///< Two channel 16-bit unsigned integer
    RGBA16, ///< Four channel 16-bit unsigned integer
    RGB16, ///< Three channel 16-bit unsigned integer
    RGB32F, ///< Three channel 32-bit float

    // Depth/stencil formats
    DEPTH16, ///< 16-bit depth
    DEPTH24, ///< 24-bit depth
    DEPTH32F, ///< 32-bit float depth
    DEPTH24_STENCIL8, ///< 24-bit depth + 8-bit stencil

    // Block compressed formats, 4x4 pixel blocks
    BC1, ///< RGB with 1-bit alpha, 8 bytes per block
    BC1_SRGB, ///< BC1 sRGB
    BC2, ///< RGB with 4-bit alpha, 16 bytes per block
    BC2_SRGB, ///< BC2 sRGB
    BC3, ///< RGB with interpolated alpha, 16 bytes per block
    BC3_SRGB, ///< BC3 sRGB
    BC4, ///< Single channel, 8 bytes per block
    BC4_SNORM, ///< BC4 signed
    BC5, ///< Two channels, 16 bytes per block
    BC5_SNORM, ///< BC5 signed
    BC6H_UFLOAT, ///< Unsigned half float RGB, 16 bytes per block
    BC6H_SFLOAT, ///< Signed half float RGB, 16 bytes per block
    BC7, ///< RGBA, 16 bytes per block
    BC7_SRGB ///< BC7 sRGB
};

/**
 * @struct ImageData
 * @brief Raw image data loaded from file or read back from a GPU image.
 *
 * Pixel storage is a variant over uint8, uint16, and float. The image reader
 * follows the decoder's source precision: 8-bit sources are uint8, 16-bit
 * sources are uint16, and float sources (Radiance HDR, EXR) are float. sRGB
 * RGBA8 is uint8 with format RGBA8_SRGB; other sRGB sources are decoded to float.
 *
 * Block compressed formats hold their blocks as uint8, every mip level packed
 * one after another from the largest.
 *
 * The declared ImageFormat must match the active variant. Accessors below
 * enforce this; direct member access is permitted but callers are
 * responsible for consistency.
 */
struct MAYAFLUX_API ImageData {
    using PixelStorage = std::variant<
        std::vector<uint8_t>,
        std::vector<uint16_t>,
        std::vector<float>>;

    PixelStorage pixels;
    uint32_t width { 0 };
    uint32_t height { 0 };
    uint32_t channels { 0 };
    ImageFormat format { ImageFormat::RGBA8 };
    uint32_t mip_levels { 1 }; ///< Levels held; more than one only for block compressed formats

    /**
     * @brief Total byte size of pixel storage, dispatched on variant.
     */
    [[nodiscard]] size_t byte_size() const
    {
        return std::visit(
            [](const auto& vec) { return vec.size() * sizeof(typename std::decay_t<decltype(vec)>::value_type); },
            pixels);
    }

    /**
     * @brief Raw data pointer, dispatched on variant. For upload paths.
     */
    [[nodiscard]] const void* data() const
    {
        return std::visit(
            [](const auto& vec) -> const void* { return vec.data(); },
            pixels);
    }

    /**
     * @brief Writable raw data pointer, dispatched on variant. For download paths.
     */
    [[nodiscard]] void* data()
    {
        return std::visit(
            [](auto& vec) -> void* { return vec.data(); },
            pixels);
    }

    /**
     * @brief Allocate zeroed pixel storage of the variant @p format calls for.
     *
     * The variant matches what is_consistent() expects: uint8 for the 8-bit
     * formats, uint16 for the 16-bit and half-float formats, float for the
     * 32-bit float formats. Holds width * height * channels elements.
     *
     * A block compressed format is sized by its blocks over @p levels mip levels
     * instead.
     *
     * @return The sized ImageData, or nullopt when any dimension or the
     *         channel count is zero, the format has no storage mapping, or an
     *         uncompressed format asks for more than one level.
     */
    [[nodiscard]] static std::optional<ImageData> allocate(
        uint32_t width,
        uint32_t height,
        uint32_t channels,
        ImageFormat format,
        uint32_t levels = 1);

    /**
     * @brief Build an ImageData from raw pixel bytes in @p format's layout.
     *
     * Allocates as allocate() does and copies @p bytes in.
     *
     * @return The populated ImageData, or nullopt when allocate() would fail
     *         or @p bytes is not exactly width * height * channels elements.
     */
    [[nodiscard]] static std::optional<ImageData> from_bytes(
        uint32_t width,
        uint32_t height,
        uint32_t channels,
        ImageFormat format,
        std::span<const uint8_t> bytes);

    /**
     * @brief Number of pixel elements (not bytes), dispatched on variant.
     */
    [[nodiscard]] size_t element_count() const
    {
        return std::visit(
            [](const auto& vec) { return vec.size(); },
            pixels);
    }

    /**
     * @brief Check that the active variant matches the declared format.
     *
     * Callers producing ImageData should invoke this to validate before
     * handing the data to downstream consumers.
     */
    [[nodiscard]] bool is_consistent() const;

    /**
     * @brief Typed accessors. Return nullptr if variant does not match.
     */
    [[nodiscard]] const std::vector<uint8_t>* as_uint8() const { return std::get_if<std::vector<uint8_t>>(&pixels); }
    [[nodiscard]] const std::vector<uint16_t>* as_uint16() const { return std::get_if<std::vector<uint16_t>>(&pixels); }
    [[nodiscard]] const std::vector<float>* as_float() const { return std::get_if<std::vector<float>>(&pixels); }

    [[nodiscard]] std::vector<uint8_t>* as_uint8() { return std::get_if<std::vector<uint8_t>>(&pixels); }
    [[nodiscard]] std::vector<uint16_t>* as_uint16() { return std::get_if<std::vector<uint16_t>>(&pixels); }
    [[nodiscard]] std::vector<float>* as_float() { return std::get_if<std::vector<float>>(&pixels); }
};

} // namespace MayaFlux::Kakshya
