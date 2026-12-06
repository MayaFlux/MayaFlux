#include "GlyphBitmap.hpp"

#include "TypeFaceFoundry.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/NDData/ImageData.hpp"
#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

namespace MayaFlux::Portal::Text {

namespace {

    constexpr uint32_t k_largest = 2048;

    [[noreturn]] void refuse(const char* why)
    {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "GlyphBitmap: {}", why);
    }

    [[noreturn]] void fail(const char* why)
    {
        error<std::runtime_error>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "GlyphBitmap: {}", why);
    }

    /** One coverage value a pixel in 0 to 1, from whatever the pixels hold. */
    std::vector<float> coverage_of(const Kakshya::ImageData& pixels)
    {
        const size_t count = static_cast<size_t>(pixels.width) * pixels.height;
        const uint32_t channels = pixels.channels;
        const bool blue_first = pixels.format == Kakshya::ImageFormat::BGRA8
            || pixels.format == Kakshya::ImageFormat::BGRA8_SRGB;

        std::vector<float> out(count);
        std::visit(
            [&](const auto& held) {
                using Value = typename std::decay_t<decltype(held)>::value_type;
                const float scale = std::is_floating_point_v<Value>
                    ? 1.0F
                    : 1.0F / static_cast<float>(std::numeric_limits<Value>::max());
                for (size_t i = 0; i < count; ++i) {
                    const Value* at = held.data() + i * channels;
                    const auto read = [&](uint32_t c) { return static_cast<float>(at[c]) * scale; };
                    float value = 0.0F;
                    if (channels == 3) {
                        const float red = read(blue_first ? 2 : 0);
                        const float blue = read(blue_first ? 0 : 2);
                        value = 0.2126F * red + 0.7152F * read(1) + 0.0722F * blue;
                    } else {
                        value = read(channels - 1);
                    }
                    out[i] = value > 0.0F ? std::min(value, 1.0F) : 0.0F;
                }
            },
            pixels.pixels);
        return out;
    }

    /** Each pixel of the result is the mean of the area of the source it covers. */
    std::vector<float> area_resample(const std::vector<float>& source, uint32_t from_w, uint32_t from_h,
        uint32_t to_w, uint32_t to_h)
    {
        const double step_x = static_cast<double>(from_w) / to_w;
        const double step_y = static_cast<double>(from_h) / to_h;
        std::vector<float> out(static_cast<size_t>(to_w) * to_h);

        for (uint32_t row = 0; row < to_h; ++row) {
            const double top = row * step_y;
            const double bottom = std::min((row + 1) * step_y, static_cast<double>(from_h));
            for (uint32_t column = 0; column < to_w; ++column) {
                const double left = column * step_x;
                const double right = std::min((column + 1) * step_x, static_cast<double>(from_w));
                double sum = 0.0;
                double area = 0.0;
                for (auto y = static_cast<uint32_t>(top); y < from_h && y < bottom; ++y) {
                    const double tall = std::min<double>(y + 1, bottom) - std::max<double>(y, top);
                    for (auto x = static_cast<uint32_t>(left); x < from_w && x < right; ++x) {
                        const double share = tall * (std::min<double>(x + 1, right) - std::max<double>(x, left));
                        sum += share * source[static_cast<size_t>(y) * from_w + x];
                        area += share;
                    }
                }
                out[static_cast<size_t>(row) * to_w + column] = area > 0.0 ? static_cast<float>(sum / area) : 0.0F;
            }
        }
        return out;
    }

} // namespace

GlyphBitmap glyph_from_outlines(std::initializer_list<std::span<const glm::vec2>> outlines, uint32_t size)
{
    if (outlines.size() == 0 || size == 0 || size > k_largest) {
        refuse("outlines need at least one polygon and a side from 1 to 2048");
    }

    std::vector<FT_Vector> points;
    std::vector<char> tags;
    std::vector<unsigned short> ends;
    const float scale = static_cast<float>(size) * 32.0F;

    for (const auto& outline : outlines) {
        if (outline.size() < 3) {
            refuse("an outline needs three points");
        }
        for (const auto& point : outline) {
            if (!(std::abs(point.x) <= 1.0F && std::abs(point.y) <= 1.0F)) {
                refuse("an outline's points lie from -1 to 1");
            }
            points.push_back({ .x = static_cast<FT_Pos>(std::lround((point.x + 1.0F) * scale)),
                .y = static_cast<FT_Pos>(std::lround((point.y + 1.0F) * scale)) });
            tags.push_back(FT_CURVE_TAG_ON);
        }
        if (points.size() > std::numeric_limits<short>::max()) {
            refuse("too many points for one glyph");
        }
        ends.push_back(static_cast<unsigned short>(points.size() - 1));
    }

    const FT_Library library = TypeFaceFoundry::instance().get_library();
    if (!library) {
        fail("Portal::Text is not running");
    }

    FT_Outline shape {};
    shape.n_points = static_cast<decltype(shape.n_points)>(points.size());
    shape.n_contours = static_cast<decltype(shape.n_contours)>(ends.size());
    shape.points = points.data();
    shape.tags = reinterpret_cast<decltype(shape.tags)>(tags.data());
    shape.contours = reinterpret_cast<decltype(shape.contours)>(ends.data());
    shape.flags = FT_OUTLINE_NONE;

    GlyphBitmap out;
    out.width = size;
    out.height = size;
    out.coverage.assign(static_cast<size_t>(size) * size, 0);

    FT_Bitmap bitmap {};
    bitmap.rows = size;
    bitmap.width = size;
    bitmap.pitch = static_cast<int>(size);
    bitmap.buffer = out.coverage.data();
    bitmap.num_grays = 256;
    bitmap.pixel_mode = FT_PIXEL_MODE_GRAY;

    if (FT_Outline_Get_Bitmap(library, &shape, &bitmap) != 0) {
        fail("FreeType could not rasterize these outlines");
    }
    return out;
}

GlyphBitmap glyph_from_pixels(const Kakshya::ImageData& pixels, std::optional<uint32_t> size)
{
    const size_t count = static_cast<size_t>(pixels.width) * pixels.height;
    if (count == 0 || pixels.channels < 1 || pixels.channels > 4 || pixels.format >= Kakshya::ImageFormat::BC1
        || !pixels.is_consistent() || pixels.element_count() != count * pixels.channels) {
        refuse("these pixels are empty, block compressed, or do not match their size");
    }
    const uint32_t longest = std::max(pixels.width, pixels.height);
    const uint32_t wanted = size.value_or(longest);
    if (wanted == 0 || wanted > k_largest) {
        refuse("a glyph's longest side is from 1 to 2048");
    }

    const auto scaled = [&](uint32_t side) {
        return std::max<uint32_t>(1, static_cast<uint32_t>((static_cast<uint64_t>(side) * wanted + longest / 2) / longest));
    };

    GlyphBitmap out;
    out.width = scaled(pixels.width);
    out.height = scaled(pixels.height);

    auto values = coverage_of(pixels);
    if (out.width != pixels.width || out.height != pixels.height) {
        values = area_resample(values, pixels.width, pixels.height, out.width, out.height);
    }
    out.coverage.resize(values.size());
    std::ranges::transform(values, out.coverage.begin(),
        [](float value) { return static_cast<uint8_t>(std::lround(value * 255.0F)); });
    return out;
}

GlyphBitmap glyph_from_image(const std::shared_ptr<Core::VKImage>& image, std::optional<uint32_t> size)
{
    if (!image) {
        refuse("there is no image to make a glyph of");
    }
    const auto pixels = Portal::Graphics::get_texture_manager().download_image(image);
    if (!pixels) {
        fail("the image could not be read back");
    }
    return glyph_from_pixels(*pixels, size);
}

} // namespace MayaFlux::Portal::Text
