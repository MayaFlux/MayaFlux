#include "Mantle.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kinesis/GeometryPrimitives.hpp"
#include "MayaFlux/Kinesis/Morphology.hpp"
#include "MayaFlux/Nexus/Pheme/Survey.hpp"

namespace MayaFlux::Nexus {

namespace {

    constexpr float k_epsilon = 1.0e-6F;

    float uniform_scale(const glm::vec3& from, const glm::vec3& to, bool largest)
    {
        const std::array<std::pair<float, float>, 3> axes { {
            { from.x, to.x },
            { from.y, to.y },
            { from.z, to.z },
        } };

        bool any = false;
        float scale = 1.0F;
        for (const auto& [source, target] : axes) {
            if (source <= k_epsilon) {
                continue;
            }
            const float ratio = target / source;
            scale = !any ? ratio : (largest ? std::max(scale, ratio) : std::min(scale, ratio));
            any = true;
        }
        return scale;
    }

    /** The box around @p box once @p placement has moved it, or nothing where that hides it. */
    std::optional<Kinesis::AABB3D> moved_box(const glm::mat4& placement, const Kinesis::AABB3D& box)
    {
        std::array<glm::vec3, 8> corners {};
        for (size_t corner = 0; corner < corners.size(); ++corner) {
            const glm::vec4 at = placement
                * glm::vec4((corner & 1U) != 0 ? box.max.x : box.min.x,
                    (corner & 2U) != 0 ? box.max.y : box.min.y,
                    (corner & 4U) != 0 ? box.max.z : box.min.z, 1.0F);
            if (at.w == 0.0F || !std::isfinite(at.x + at.y + at.z + at.w)) {
                return std::nullopt;
            }
            corners.at(corner) = glm::vec3(at);
        }
        return Kinesis::aabb(std::span<const glm::vec3>(corners));
    }

    Kinesis::AABB3D resolve(
        const Kinesis::AABB3D& source,
        const Kinesis::AABB3D& target,
        Portal::Graphics::FitMode mode)
    {
        using Portal::Graphics::FitMode;

        const glm::vec3 from = source.extent();
        const glm::vec3 to = target.extent();

        switch (mode) {
        case FitMode::CONTAIN:
            return Kinesis::AABB3D::from_center(target.center(), from * uniform_scale(from, to, false) * 0.5F);
        case FitMode::COVER:
            return Kinesis::AABB3D::from_center(target.center(), from * uniform_scale(from, to, true) * 0.5F);
        case FitMode::CENTER:
            return Kinesis::AABB3D::from_center(target.center(), from * 0.5F);
        case FitMode::STRETCH:
        case FitMode::TILE:
        case FitMode::TILE_MIRRORED:
            break;
        }
        return target;
    }

}

Mantle::Mantle(const Kinesis::AABB3D& bounds,
    std::shared_ptr<Buffers::VKBuffer> buf,
    Portal::Graphics::FitMode fit,
    CrossingFn on_enter,
    CrossingFn on_exit)
    : Expanse(bounds, std::move(on_enter), std::move(on_exit))
    , m_look { .buf = std::move(buf), .transform = std::make_shared<glm::mat4>(1.0F) }
{
    m_mantle.fit.observe(fit);

    if (!m_look.buf) {
        MF_ERROR(Journal::Component::Nexus, Journal::Context::Init,
            "Mantle needs a buffer");
        return;
    }

    if (fit == Portal::Graphics::FitMode::TILE || fit == Portal::Graphics::FitMode::TILE_MIRRORED) {
        MF_WARN(Journal::Component::Nexus, Journal::Context::Init,
            "Mantle fits tiling modes as STRETCH: tiling has no meaning for geometry");
    }

    const auto local = read_bounds(m_look.buf);
    if (!local) {
        MF_WARN(Journal::Component::Nexus, Journal::Context::Init,
            "Mantle leaves the buffer where it is: no geometry could be read from it");
        return;
    }

    m_mantle.local.observe(*local);
    refresh();
}

Mantle::~Mantle()
{
    release_attachment(m_look);
}

void Mantle::refit()
{
    if (!m_look.buf) {
        return;
    }

    if (const auto local = read_bounds(m_look.buf)) {
        set(MantleControls { .local = *local });
    } else {
        MF_WARN(Journal::Component::Nexus, Journal::Context::Runtime,
            "Mantle::refit kept the previous geometry: no geometry could be read from the buffer");
    }
}

void Mantle::begin_evaluate()
{
    const bool moved = m_controls.bounds.pending<Kinesis::AABB3D>().has_value();
    const bool refitted = m_mantle.local.pending<Kinesis::AABB3D>().has_value();
    const bool refit_mode = m_mantle.fit.pending<Portal::Graphics::FitMode>().has_value();

    if (moved || refitted || refit_mode || read_inner_placement(m_look) != m_inner) {
        refresh();
    } else if (m_mantle.local.has_value()) {
        place_attachment(m_look);
    }
}

void Mantle::refresh()
{
    const auto local = quantity_value<Kinesis::AABB3D>(m_mantle.local);
    const auto box = bounds();
    if (!local || !box) {
        return;
    }

    const auto fit = quantity_value<Portal::Graphics::FitMode>(m_mantle.fit)
                         .value_or(Portal::Graphics::FitMode::STRETCH);
    m_inner = read_inner_placement(m_look);
    const auto drawn = moved_box(m_inner, *local);
    if (!drawn) {
        return;
    }
    *m_look.transform = Kinesis::box_transform(*drawn, resolve(*drawn, *box, fit));
    place_attachment(m_look);
}

} // namespace MayaFlux::Nexus
