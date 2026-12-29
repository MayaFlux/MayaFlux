#include "Gallery.hpp"

#include "Tapestry.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Nexus {

namespace {

    template <typename T>
    void take_down(std::vector<std::shared_ptr<T>>& listed, const std::shared_ptr<T>& object)
    {
        const auto it = std::ranges::find(listed, object);
        if (!object || it == listed.end()) {
            return;
        }
        const auto removed = std::move(*it);
        listed.erase(it);
        removed->shutdown();
    }

} // namespace

Gallery::Gallery(
    std::shared_ptr<Vruta::TaskScheduler> scheduler,
    std::shared_ptr<Vruta::EventManager> event_manager,
    std::shared_ptr<Buffers::BufferManager> buffers)
    : m_scheduler(std::move(scheduler))
    , m_event_manager(std::move(event_manager))
    , m_buffers(std::move(buffers))
{
}

Gallery::~Gallery()
{
    shutdown();
}

void Gallery::shutdown()
{
    if (std::exchange(m_shut_down, true)) {
        return;
    }

    const auto tapestries = std::exchange(m_tapestries, {});
    const auto fabrics = std::exchange(m_fabrics, {});

    for (const auto& tapestry : tapestries) {
        tapestry->shutdown();
    }
    for (const auto& fabric : fabrics) {
        fabric->shutdown();
    }
}

std::shared_ptr<Tapestry> Gallery::create_tapestry()
{
    if (m_shut_down) {
        MF_ERROR(Journal::Component::Nexus, Journal::Context::Init,
            "Gallery::create_tapestry: the Gallery has shut down");
        return nullptr;
    }
    auto tapestry = std::make_shared<Tapestry>(m_scheduler, m_event_manager, m_buffers);
    m_tapestries.push_back(tapestry);
    return tapestry;
}

void Gallery::remove_tapestry(const std::shared_ptr<Tapestry>& tapestry)
{
    take_down(m_tapestries, tapestry);
}

std::vector<std::shared_ptr<Tapestry>> Gallery::all_tapestries() const
{
    return m_tapestries;
}

std::shared_ptr<Fabric> Gallery::create_fabric(std::string name, float cell_size)
{
    if (m_shut_down) {
        MF_ERROR(Journal::Component::Nexus, Journal::Context::Init,
            "Gallery::create_fabric: the Gallery has shut down");
        return nullptr;
    }
    auto fabric = std::make_shared<Fabric>(m_scheduler, m_event_manager, m_buffers, cell_size);
    fabric->set_name(std::move(name));
    m_fabrics.push_back(fabric);
    return fabric;
}

void Gallery::remove_fabric(const std::shared_ptr<Fabric>& fabric)
{
    take_down(m_fabrics, fabric);
}

std::vector<std::shared_ptr<Fabric>> Gallery::loose_fabrics() const
{
    return m_fabrics;
}

} // namespace MayaFlux::Nexus
