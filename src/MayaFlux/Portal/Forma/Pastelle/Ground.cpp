#include "Ground.hpp"

#include "MayaFlux/Buffers/Forma/FormaBuffer.hpp"
#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Kinesis/GeometryPrimitives.hpp"
#include "MayaFlux/Portal/Forma/Element.hpp"
#include "MayaFlux/Portal/Forma/Internal/Atelier.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::Forma::Pastelle {

uint32_t ground(Surface& surface, std::string_view shader, std::span<const std::byte> constants)
{
    if (shader.empty() || constants.size() > k_ground_constants) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(),
            "Pastelle: a ground needs a shader and at most {} bytes of constants, given {}",
            k_ground_constants, constants.size());
    }

    auto render = surface.render_config({ .fragment_shader = std::string(shader) });
    render.draw_priority = -1;
    const auto buffer = internal::atelier().create_buffer(std::move(render));

    if (const auto processor = buffer->get_render_processor()) {
        if (!constants.empty()) {
            processor->set_push_constant_size(constants.size());
            processor->set_push_constant_data_raw(constants.data(), constants.size());
        }
        if (surface.image()) {
            processor->set_target_area(surface.image(), surface.area());
        }
    }

    Element element;
    element.with_buffer(buffer).non_interactive();
    element.buffer.submit(Kinesis::textured_mesh_rect({ .min = glm::vec2(-1.0F), .max = glm::vec2(1.0F) }, 0.0F));
    return surface.layer().add(std::move(element)).id();
}

} // namespace MayaFlux::Portal::Forma::Pastelle
