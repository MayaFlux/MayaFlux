#pragma once

#include "MayaFlux/Kakshya/NDData/ImageData.hpp"
#include "MayaFlux/Kakshya/NDData/NDData.hpp"

namespace MayaFlux::Kakshya {

/**
 * @brief Byte width of the DataVariant element backing a given ImageFormat.
 *
 * Returns 1 for uint8 storage, 2 for uint16, 4 for float. Defaults to 1
 * for any format without an explicit mapping.
 *
 * Size determines the alternative unambiguously only because DataVariant's
 * pixel alternatives are uint8, uint16, and float: 4 means float, not
 * uint32. Half-float formats return 2, since the uint16 bits are the
 * IEEE-754 binary16 encoding rather than a UNORM value; consumers needing
 * the decoded magnitude must check is_float_format().
 *
 * @param format Pixel format.
 * @return Element size in bytes.
 */
[[nodiscard]] MAYAFLUX_API size_t storage_element_size(ImageFormat format);

/** @brief Bytes of one 4x4 block of a block compressed format, zero for any other format. */
[[nodiscard]] MAYAFLUX_API size_t block_bytes(ImageFormat format);

/** @brief Bytes of a block compressed image over its first @p levels mip levels, zero for any other format. */
[[nodiscard]] MAYAFLUX_API size_t compressed_image_bytes(
    ImageFormat format, uint32_t width, uint32_t height, uint32_t levels = 1);

/** @brief The sRGB or linear variant of a format that has both, otherwise the format itself. */
[[nodiscard]] MAYAFLUX_API ImageFormat with_srgb(ImageFormat format, bool srgb);

/**
 * @brief The four channel format that holds what a block compressed format samples as.
 *
 * sRGB formats give RGBA8_SRGB, signed and half float formats RGBA16F, the rest
 * RGBA8. Any other format is returned as it is.
 */
[[nodiscard]] MAYAFLUX_API ImageFormat decompressed_format(ImageFormat format);

/**
 * @brief Linearly blend two frames of the same size and format.
 *
 * Works on 8-bit and 32-bit float storage. Returns false, leaving @p out
 * untouched, for any other element size or when the frames differ in size.
 *
 * @param format Pixel format of both frames.
 * @param a      Frame at weight 0.
 * @param b      Frame at weight 1.
 * @param out    Destination for a.size() bytes.
 * @param weight Blend factor from @p a to @p b.
 * @return True if @p out holds the blend.
 */
MAYAFLUX_API bool blend_frames(ImageFormat format, std::span<const uint8_t> a, std::span<const uint8_t> b,
    uint8_t* out, double weight);

/**
 * @brief True when the format's numeric interpretation is floating point.
 *
 * Distinguishes R16F from R16: both occupy U16 storage, but only the
 * former holds half-float bits rather than a normalised integer.
 *
 * @param format Pixel format.
 */
[[nodiscard]] MAYAFLUX_API bool is_float_format(ImageFormat format);

/**
 * @brief Allocate a zeroed DataVariant of the alternative backing a format.
 * @param format        Pixel format determining the element type.
 * @param element_count Number of elements, not bytes. Typically
 *                      width * height * channel_count.
 * @return Zero-filled variant of the matching alternative.
 */
[[nodiscard]] MAYAFLUX_API DataVariant make_empty_storage(
    ImageFormat format, size_t element_count);

/**
 * @brief Read one element as a normalised double.
 *
 * uint8 divided by 255. uint16 divided by 65535 unless the format is
 * half-float, in which case the raw bits are returned uninterpreted.
 * float returned unchanged.
 *
 * @param v          Source variant.
 * @param format     Pixel format governing the uint16 interpretation.
 * @param elem_index Element index. Returns 0.0 when out of range.
 */
[[nodiscard]] MAYAFLUX_API double read_normalized_at(
    const DataVariant& v, ImageFormat format, size_t elem_index);

/**
 * @brief Read one element as a normalised double, with optional range remapping.
 *
 * Same as read_normalized_at, but if @p range is provided, the value is
 * linearly remapped from [range.min, range.max] to [0.0, 1.0]. Values
 * outside the range are clamped to 0.0 or 1.0.
 *
 * @param v          Source variant.
 * @param format     Pixel format governing the uint16 interpretation.
 * @param range      Optional value range for remapping.
 * @param elem_index Element index. Returns 0.0 when out of range.
 */
[[nodiscard]]
MAYAFLUX_API double read_normalized_at(const DataVariant& v,
    ImageFormat format,
    const std::optional<DataDimension::ValueRange>& range,
    size_t elem_index);

/**
 * @brief Write one element from a normalised double.
 *
 * Inverse of read_normalized_at, with clamping on the integer paths.
 * Out-of-range indices are ignored.
 *
 * @param v          Destination variant.
 * @param format     Pixel format governing the uint16 interpretation.
 * @param elem_index Element index.
 * @param value      Normalised value.
 */
MAYAFLUX_API void write_normalized_at(
    DataVariant& v, ImageFormat format, size_t elem_index, double value);

/**
 * @brief Write one element from a normalised double, with optional range remapping.
 *
 * Inverse of read_normalized_at, with clamping on the integer paths.
 * If @p range is provided, the value is linearly remapped from [0.0, 1.0]
 * to [range.min, range.max] before writing. Out-of-range indices are ignored.
 *
 * @param v          Destination variant.
 * @param format     Pixel format governing the uint16 interpretation.
 * @param range      Optional value range for remapping.
 * @param elem_index Element index.
 * @param value      Normalised value.
 */
MAYAFLUX_API void write_normalized_at(DataVariant& v,
    ImageFormat format,
    const std::optional<DataDimension::ValueRange>& range,
    size_t elem_index,
    double value);

/**
 * @brief True when a format decomposes into whole DataVariant elements.
 *
 * False for DEPTH24 and DEPTH24_STENCIL8: both occupy 4 bytes per pixel in
 * a packed layout that is not a whole number of uint8, uint16, or float
 * elements. A container allocating storage_element_size * channels * pixels
 * for either will not match what a bytes_per_pixel-sized write path produces.
 *
 * Derived from the format tables rather than enumerated, so it stays
 * correct if a format is added.
 *
 * @param format Pixel format.
 */
[[nodiscard]] MAYAFLUX_API bool format_has_variant_storage(ImageFormat format);

/**
 * @brief True when the format's values are range measurements rather than colour.
 *
 * Governs whether a container declares VIDEO_COLOR or VIDEO_DEPTH, and
 * therefore whether its component axis carries Role::CHANNEL or Role::DEPTH.
 *
 * @param format Pixel format.
 */
[[nodiscard]] MAYAFLUX_API bool is_depth_format(ImageFormat format);

} // namespace MayaFlux::Kakshya
