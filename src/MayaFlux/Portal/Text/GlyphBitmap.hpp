#pragma once

#include <glm/vec2.hpp>

/**
 * @file GlyphBitmap.hpp
 * @brief A glyph of your own as coverage, made from outlines, pixels or a texture.
 *
 * Give one to GlyphAtlas::add_glyph() and it is a character like any other: it
 * lays out inline, takes the text's colour and spans, and draws wherever text
 * does.
 */

namespace MayaFlux::Core {
class VKImage;
}

namespace MayaFlux::Kakshya {
struct ImageData;
}

namespace MayaFlux::Portal::Text {

/**
 * @struct GlyphBitmap
 * @brief One glyph's coverage, rows from the top, with where it sits if that matters.
 */
struct GlyphBitmap {
    uint32_t width { 0 };
    uint32_t height { 0 };
    std::vector<uint8_t> coverage; ///< width * height values, 0 clear to 255 covered

    /** @brief Pen to left edge, and baseline up to top edge. Unset centres it on a line. */
    std::optional<glm::ivec2> bearing;

    /** @brief How far the pen moves on. Unset leaves the left bearing again on the right. */
    std::optional<int32_t> advance;
};

/**
 * @brief Rasterize outlines with FreeType, anti-aliased, into a square.
 *
 * Each outline is a closed polygon in a square from -1 to 1, y up. They fill by
 * nonzero winding, so one wound against another that encloses it cuts a hole.
 * Needs Portal::Text running.
 *
 * @param size Side of the bitmap in pixels, 1 to 2048.
 * @throws std::invalid_argument When there is no outline, one has under three
 *         points or a point outside the square, or the size is out of range.
 * @throws std::runtime_error When Portal::Text is not running or FreeType fails.
 *
 * @code
 * auto* atlas = Portal::Text::TypeFaceFoundry::instance().get_default_glyph_atlas();
 * const uint32_t folder = atlas->add_glyph(
 *     Portal::Text::glyph_from_outlines({ Portal::Text::k_folder_shape }, atlas->ascender()));
 * const std::string label = Portal::Text::encode_utf8(folder) + " open";
 * @endcode
 */
[[nodiscard]] MAYAFLUX_API GlyphBitmap glyph_from_outlines(
    std::initializer_list<std::span<const glm::vec2>> outlines, uint32_t size);

/**
 * @brief Coverage from pixels.
 *
 * One channel is the coverage. Two and four take their last, the opacity: art
 * with no opacity of its own should be given as one or three. Three take how
 * light the colour is. Eight bit, sixteen bit and float pixels are taken.
 *
 * @param size Longest side wanted in pixels, keeping proportions, 1 to 2048.
 *             Unset keeps the size of the pixels.
 * @throws std::invalid_argument When the pixels are empty, block compressed or
 *         do not match their own size, or the size is out of range.
 */
[[nodiscard]] MAYAFLUX_API GlyphBitmap glyph_from_pixels(
    const Kakshya::ImageData& pixels, std::optional<uint32_t> size = std::nullopt);

/**
 * @brief As glyph_from_pixels(), reading a texture back from the device.
 *
 * @throws std::invalid_argument When there is no image, or as glyph_from_pixels().
 * @throws std::runtime_error When it cannot be read back.
 */
[[nodiscard]] MAYAFLUX_API GlyphBitmap glyph_from_image(
    const std::shared_ptr<Core::VKImage>& image, std::optional<uint32_t> size = std::nullopt);

} // namespace MayaFlux::Portal::Text
