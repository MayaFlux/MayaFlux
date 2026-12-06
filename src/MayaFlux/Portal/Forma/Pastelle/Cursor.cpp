#include "Cursor.hpp"

#include "MayaFlux/Portal/Text/GlyphBitmap.hpp"
#include "MayaFlux/Portal/Text/Icons.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::Forma::Pastelle {

namespace {

    [[nodiscard]] uint8_t byte_of(float value)
    {
        return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0F, 1.0F) * 255.0F));
    }

    void check(glm::vec2 hotspot, uint32_t size, uint32_t scale)
    {
        if (size < 8 || size > 128 || scale < 1 || scale > 4) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::Runtime,
                std::source_location::current(), "cursor_image: size {} and scale {} are outside 8 to 128 and 1 to 4", size, scale);
        }
        if (std::abs(hotspot.x) > 1.0F || std::abs(hotspot.y) > 1.0F) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::Runtime,
                std::source_location::current(), "cursor_image: the hotspot ({}, {}) is outside the square from -1 to 1", hotspot.x, hotspot.y);
        }
    }

    /** The margin that an edge is grown into, around a shape of a side inside it. */
    [[nodiscard]] uint32_t margin_of(uint32_t side)
    {
        return std::max<uint32_t>(side / 16, 1);
    }

    /** A picture from the coverage of a shape, a square of the side that is left inside the margin. */
    [[nodiscard]] std::shared_ptr<const Core::CursorImage> compose(const std::vector<uint8_t>& shape, glm::vec2 hotspot,
        uint32_t size, uint32_t scale, const glm::vec4& fill, const glm::vec4& edge)
    {
        const uint32_t side = size * scale;
        const uint32_t margin = margin_of(side);
        const uint32_t inner = side - 2 * margin;
        std::vector<uint8_t> coverage(static_cast<size_t>(side) * side, 0);
        for (uint32_t y = 0; y < inner; ++y) {
            for (uint32_t x = 0; x < inner; ++x) {
                coverage[static_cast<size_t>(y + margin) * side + x + margin] = shape[static_cast<size_t>(y) * inner + x];
            }
        }
        const auto reach = static_cast<int32_t>(margin);
        const auto at = [&](int32_t x, int32_t y) -> uint8_t {
            if (x < 0 || y < 0 || x >= static_cast<int32_t>(side) || y >= static_cast<int32_t>(side)) {
                return 0;
            }
            return coverage[static_cast<size_t>(y) * side + static_cast<size_t>(x)];
        };

        auto image = std::make_shared<Core::CursorImage>();
        image->width = side;
        image->height = side;
        image->scale = scale;
        image->rgba.resize(static_cast<size_t>(side) * side * 4);
        for (int32_t y = 0; y < static_cast<int32_t>(side); ++y) {
            for (int32_t x = 0; x < static_cast<int32_t>(side); ++x) {
                uint8_t grown = 0;
                for (int32_t dy = -reach; dy <= reach; ++dy) {
                    for (int32_t dx = -reach; dx <= reach; ++dx) {
                        if (dx * dx + dy * dy <= reach * reach) {
                            grown = std::max(grown, at(x + dx, y + dy));
                        }
                    }
                }
                const float inside = fill.a * static_cast<float>(at(x, y)) / 255.0F;
                const float around = edge.a * static_cast<float>(grown) / 255.0F;
                const float alpha = inside + around * (1.0F - inside);
                glm::vec3 color { 0.0F };
                if (alpha > 0.0F) {
                    color = (glm::vec3(fill) * inside + glm::vec3(edge) * around * (1.0F - inside)) / alpha;
                }
                uint8_t* out = &image->rgba[(static_cast<size_t>(y) * side + static_cast<size_t>(x)) * 4];
                out[0] = byte_of(color.r);
                out[1] = byte_of(color.g);
                out[2] = byte_of(color.b);
                out[3] = byte_of(alpha);
            }
        }

        const auto place = [&](float along, bool flip) {
            const float unit = (flip ? 1.0F - along : along + 1.0F) * 0.5F;
            const float pixel = static_cast<float>(margin) + unit * static_cast<float>(inner);
            return static_cast<uint32_t>(std::clamp(pixel, 0.0F, static_cast<float>(side - 1)));
        };
        image->hotspot_x = place(hotspot.x, false);
        image->hotspot_y = place(hotspot.y, true);
        return image;
    }

}

std::shared_ptr<const Core::CursorImage> cursor_image(
    std::initializer_list<std::span<const glm::vec2>> outlines,
    glm::vec2 hotspot,
    uint32_t size,
    uint32_t scale,
    const glm::vec4& fill,
    const glm::vec4& edge)
{
    check(hotspot, size, scale);
    const uint32_t side = size * scale;
    const auto shape = Text::glyph_from_outlines(outlines, side - 2 * margin_of(side));
    return compose(shape.coverage, hotspot, size, scale, fill, edge);
}

std::shared_ptr<const Core::CursorImage> cursor_image(
    Text::Icon which,
    glm::vec2 hotspot,
    uint32_t size,
    uint32_t scale,
    const glm::vec4& fill,
    const glm::vec4& edge)
{
    check(hotspot, size, scale);
    const uint32_t side = size * scale;
    const auto shape = Text::icon_bitmap(which, side - 2 * margin_of(side));
    if (!shape) {
        return nullptr;
    }
    return compose(shape->coverage, hotspot, size, scale, fill, edge);
}

} // namespace MayaFlux::Portal::Forma::Pastelle
