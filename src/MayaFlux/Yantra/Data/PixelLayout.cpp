#include "PixelLayout.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Portal/Graphics/SamplerForge.hpp"

namespace MayaFlux::Yantra {

Kinesis::Lattice2D pixel_cells(const PixelLayout& layout, uint32_t width, uint32_t height)
{
    const auto refuse = [](std::string_view why) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "PixelLayout: {}", why);
    };
    if (width == 0 || height == 0) {
        refuse("the picture has no pixels");
    }
    if (layout.multiple == 0 || !glm::all(glm::greaterThan(layout.deviation, glm::vec3(0.0F)))) {
        refuse("the multiple and the deviation have to be above 0");
    }

    const auto snapped = [&](double side) {
        return static_cast<uint32_t>(std::max<double>(std::round(side / layout.multiple), 1.0)) * layout.multiple;
    };
    const double aspect = static_cast<double>(width) / height;
    const glm::uvec2 size {
        layout.width != 0 ? layout.width : snapped(layout.height != 0 ? layout.height * aspect : width),
        layout.height != 0 ? layout.height : snapped(layout.width != 0 ? layout.width / aspect : height),
    };

    const auto plan = Portal::Graphics::SamplerForge::plan_fit(width, height, size.x, size.y, layout.fit);
    if (plan.blits.size() != 1 || layout.fit == Portal::Graphics::FitMode::TILE || layout.fit == Portal::Graphics::FitMode::TILE_MIRRORED) {
        refuse("a model is not given a picture in tiles; use STRETCH, CONTAIN, COVER or CENTER");
    }
    const auto& [from, to] = std::pair { plan.blits.front().src, plan.blits.front().dst };
    const glm::vec2 cell = glm::vec2(from.extent.width, from.extent.height) / glm::vec2(to.extent.width, to.extent.height);
    const glm::vec2 first = glm::vec2(from.offset.x, from.offset.y) - glm::vec2(to.offset.x, to.offset.y) * cell;
    return { .resolution = size, .bounds = { .min = first, .max = first + glm::vec2(size) * cell } };
}

} // namespace MayaFlux::Yantra
