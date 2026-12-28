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
