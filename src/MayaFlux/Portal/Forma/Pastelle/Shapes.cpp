#include "Shapes.hpp"

#include "MayaFlux/Buffers/Forma/FormaBuffer.hpp"
#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"
#include "MayaFlux/Kinesis/Geometry2D.hpp"
#include "MayaFlux/Kinesis/GeometryPrimitives.hpp"
#include "MayaFlux/Portal/Forma/Element.hpp"
#include "MayaFlux/Portal/Forma/Internal/Atelier.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Contoured.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"
#include "MayaFlux/Portal/Text/InkPress.hpp"
#include "MayaFlux/Portal/Text/TypeFaceFoundry.hpp"
#include "MayaFlux/Portal/Text/TypeSetter.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::Forma::Pastelle {

namespace {

    constexpr size_t k_corner_points = 8;
    constexpr size_t k_disc_points = 20;

    glm::vec2 pixel_of(const Surface& surface)
    {
        return 2.0F / glm::max(glm::vec2(surface.extent()), glm::vec2(1.0F));
    }

    uint32_t place(Surface& surface, std::span<const glm::vec2> ring,
        std::span<const Geometry::RingDraw> draws)
    {
        Element element;
        element.with_buffer(internal::atelier().batch_slice(surface, Graphics::PrimitiveTopology::TRIANGLE_LIST))
            .non_interactive();
        std::vector<uint8_t> bytes;
        Geometry::draw_contour(ring, draws, pixel_of(surface), bytes, element);
        element.buffer.submit(bytes);
        return surface.layer().add(std::move(element)).id();
    }

} // namespace

uint32_t framed(Surface& surface, const Kinesis::AABB2D& box,
    const glm::vec4& face, const glm::vec4& edge, float radius)
{
    const auto ring = Kinesis::rounded_rect_ring(box, radius * pixel_of(surface), k_corner_points);
    const std::array<Geometry::RingDraw, 2> draws {
        Geometry::filled(face),
        Geometry::banded(-1.0F, 0.0F, [edge](glm::vec2, float) { return edge; }),
    };
    return place(surface, ring, draws);
}

uint32_t disc(Surface& surface, glm::vec2 at, float radius, const glm::vec4& color)
{
    const glm::vec2 reach = radius * pixel_of(surface);
    std::array<glm::vec2, k_disc_points> ring {};
    for (size_t i = 0; i < ring.size(); ++i) {
        const float turn = glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(ring.size());
        ring[i] = at + reach * glm::vec2 { std::cos(turn), std::sin(turn) };
    }
    const std::array<Geometry::RingDraw, 1> draws { Geometry::filled(color) };
    return place(surface, ring, draws);
}

std::optional<uint32_t> place_glyph(Surface& surface, const Kinesis::AABB2D& box,
    uint32_t codepoint, const glm::vec4& tint, float share)
{
    auto* atlas = Text::TypeFaceFoundry::instance().get_default_glyph_atlas();
    const auto* metrics = atlas ? atlas->get_or_rasterize(static_cast<FT_ULong>(codepoint)) : nullptr;
    if (!metrics || metrics->width == 0 || metrics->height == 0) {
        return std::nullopt;
    }

    const glm::vec2 pixel = pixel_of(surface);
    const glm::vec2 size { static_cast<float>(metrics->width), static_cast<float>(metrics->height) };
    const float scale = 2.0F * share * (box.height() / pixel.y) / std::max(size.x, size.y);
    const glm::vec2 unit = scale * pixel;

    const glm::vec2 offset { static_cast<float>(metrics->bearing_x),
        static_cast<float>(static_cast<int32_t>(atlas->ascender()) - metrics->bearing_y) };
    const glm::uvec2 layout {
        static_cast<uint32_t>(2 * std::max({ metrics->advance_x, static_cast<int32_t>(offset.x + size.x), 1 })),
        std::max({ atlas->line_height(), static_cast<uint32_t>(std::max(offset.y + size.y, 1.0F)), 1U })
    };

    const glm::vec2 corner {
        box.center().x - (offset.x + 0.5F * size.x) * unit.x,
        box.center().y + (offset.y + 0.5F * size.y) * unit.y
    };
    const Kinesis::AABB2D region {
        .min = { corner.x, corner.y - static_cast<float>(layout.y) * unit.y },
        .max = { corner.x + static_cast<float>(layout.x) * unit.x, corner.y }
    };

    Text::PressParams params;
    params.color = tint;
    params.background = glm::vec4(0.0F);
    params.render_bounds = layout;

    Element element;
    element.with_buffer(internal::atelier().batch_slice(surface, Graphics::PrimitiveTopology::TRIANGLE_LIST))
        .with_bounds(box)
        .with_text(Text::encode_utf8(codepoint), params, region)
        .non_interactive();
    return surface.layer().add(std::move(element)).id();
}

uint32_t place_image(Surface& surface, const Kinesis::AABB2D& box,
    const std::shared_ptr<Core::VKImage>& image, const glm::vec4& tint, float share)
{
    if (!image) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "Pastelle: there is no image to place");
    }

    const glm::vec2 pixel = pixel_of(surface);
    const glm::vec2 size { static_cast<float>(image->get_width()), static_cast<float>(image->get_height()) };
    const glm::vec2 reach = size / std::max({ size.x, size.y, 1.0F }) * share * (box.height() / pixel.y) * pixel;
    const Kinesis::AABB2D place { .min = box.center() - reach, .max = box.center() + reach };

    auto render = surface.render_config();
    render.additional_textures.push_back({ .name = "image", .image = image });
    render.draw_priority = 1;
    const auto buffer = internal::atelier().create_buffer(std::move(render));
    if (const auto processor = buffer->get_render_processor(); processor && surface.image()) {
        processor->set_target_area(surface.image(), surface.area());
    }

    Element element;
    element.with_buffer(buffer).with_bounds(place).non_interactive();
    element.buffer.bind_texture(0, image);
    element.buffer.submit(Kinesis::textured_mesh_rect(place, 1.0F, tint));
    return surface.layer().add(std::move(element)).id();
}

std::vector<glm::vec2> branch_path(glm::vec2 from, glm::vec2 to, size_t steps)
{
    const glm::vec2 corner { from.x, to.y };
    const size_t count = std::max<size_t>(steps, 1);
    std::vector<glm::vec2> out;
    out.reserve(count + 1);
    for (size_t i = 0; i <= count; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(count);
        out.push_back(glm::mix(glm::mix(from, corner, t), glm::mix(corner, to, t), t));
    }
    return out;
}

} // namespace MayaFlux::Portal::Forma::Pastelle
