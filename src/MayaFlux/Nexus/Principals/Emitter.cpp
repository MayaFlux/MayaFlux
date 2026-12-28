#include "Emitter.hpp"

#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"

#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Nexus {

PlacementControls& Emitter::open_placement(QuantityStore& store)
{
    return store.declare<PlacementControls>();
}

EmitterControls& Emitter::open(QuantityStore& store)
{
    auto& controls = store.extend<EmitterControls>();
    controls.intensity.observe(1.0F);
    controls.radius.observe(1.0F);
    return controls;
}

void Emitter::attach(const std::shared_ptr<Buffers::VKBuffer>& buf, const AttachConfig& config)
{
    if (!buf) {
        MF_ERROR(Journal::Component::Nexus, Journal::Context::Init,
            "Cannot attach null buffer");
        return;
    }

    detach();
    m_attachment = make_attachment(buf, config, orientation());
    follow_attachment();
}

void Emitter::attach(const std::shared_ptr<Agent>& holder, const AttachConfig& config)
{
    attach_to(holder, config);
}

void Emitter::attach(const std::shared_ptr<Emitter>& holder, const AttachConfig& config)
{
    attach_to(holder, config);
}

void Emitter::attach(std::nullptr_t, const AttachConfig& config)
{
    attach(std::shared_ptr<Buffers::VKBuffer> {}, config);
}

void Emitter::attach_to(const AttachmentHolder& holder, const AttachConfig& config)
{
    const bool gone = std::visit([](const auto& held) { return held.expired(); }, holder);
    if (gone || leads_to(holder, *this)) {
        MF_ERROR(Journal::Component::Nexus, Journal::Context::Init,
            "Cannot attach to a null object, to itself or to one that is attached to it");
        return;
    }

    detach();
    m_attachment = make_attachment(holder, config);
    follow_attachment();
}

void Emitter::detach()
{
    if (m_attachment) {
        release_attachment(*m_attachment);
        m_attachment.reset();
    }
}

void Emitter::recenter()
{
    if (!m_attachment) {
        return;
    }
    auto placed = position();
    recenter_attachment(*m_attachment, placed, orientation());
    if (placed) {
        m_placement.position.observe(*placed);
    }
}

void Emitter::follow_attachment()
{
    if (!m_attachment) {
        return;
    }
    auto placed = position();
    Nexus::follow_attachment(*m_attachment, placed, orientation());
    if (placed) {
        m_placement.position.observe(*placed);
    }
}

} // namespace MayaFlux::Nexus
