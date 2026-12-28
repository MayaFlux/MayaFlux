#include "Tapestry.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Vruta/EventManager.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

namespace MayaFlux::Nexus {

Tapestry::Tapestry(
    std::shared_ptr<Vruta::TaskScheduler> scheduler,
    std::shared_ptr<Vruta::EventManager> event_manager,
    std::shared_ptr<Buffers::BufferManager> buffers)
    : m_scheduler(std::move(scheduler))
    , m_event_manager(std::move(event_manager))
    , m_buffers(std::move(buffers))
{
}

Tapestry::~Tapestry()
{
    shutdown();
}

void Tapestry::shutdown()
{
    if (std::exchange(m_shut_down, true)) {
        return;
    }
    stop_commits();

    const auto fabrics = std::exchange(m_fabrics, {});
    m_named_fabrics.clear();
    for (const auto& fabric : fabrics) {
        fabric->shutdown();
    }
    m_expanses.clear();
}

std::shared_ptr<Fabric> Tapestry::create_fabric(float cell_size)
{
    if (m_shut_down) {
        MF_ERROR(Journal::Component::Nexus, Journal::Context::Init,
            "Tapestry::create_fabric: the Tapestry has shut down");
        return nullptr;
    }
    auto fabric = std::make_shared<Fabric>(m_scheduler, m_event_manager, m_buffers, cell_size);
    m_fabrics.push_back(fabric);
    return fabric;
}

std::shared_ptr<Fabric> Tapestry::create_fabric(std::string name, float cell_size)
{
    if (m_shut_down) {
        MF_ERROR(Journal::Component::Nexus, Journal::Context::Init,
            "Tapestry::create_fabric: the Tapestry has shut down");
        return nullptr;
    }
    if (m_named_fabrics.contains(name)) {
        MF_WARN(Journal::Component::Nexus, Journal::Context::Init,
            "Tapestry::create_fabric: name '{}' already registered, returning existing", name);
        return m_named_fabrics[name].lock();
    }

    auto fabric = std::make_shared<Fabric>(m_scheduler, m_event_manager, m_buffers, cell_size);
    fabric->set_name(name);
    m_fabrics.push_back(fabric);
    m_named_fabrics.emplace(std::move(name), fabric);
    return fabric;
}

void Tapestry::remove_fabric(const std::shared_ptr<Fabric>& fabric)
{
    auto it = std::ranges::find(m_fabrics, fabric);
    if (it == m_fabrics.end()) {
        return;
    }
    const auto removed = *it;
    m_fabrics.erase(it);

    for (auto nit = m_named_fabrics.begin(); nit != m_named_fabrics.end();) {
        if (nit->second.lock() == removed) {
            nit = m_named_fabrics.erase(nit);
        } else {
            ++nit;
        }
    }
    removed->shutdown();
}

void Tapestry::remove_fabric(std::string_view name)
{
    auto nit = m_named_fabrics.find(std::string(name));
    if (nit == m_named_fabrics.end()) {
        return;
    }
    auto fabric = nit->second.lock();
    m_named_fabrics.erase(nit);
    if (fabric) {
        std::erase(m_fabrics, fabric);
        fabric->shutdown();
    }
}

std::shared_ptr<Fabric> Tapestry::get_fabric(std::string_view name) const
{
    auto it = m_named_fabrics.find(std::string(name));
    return it != m_named_fabrics.end() ? it->second.lock() : nullptr;
}

const std::vector<std::shared_ptr<Fabric>>& Tapestry::all_fabrics() const
{
    return m_fabrics;
}

std::shared_ptr<Expanse> Tapestry::create_expanse(
    std::string name,
    Expanse::ContainsFn contains,
    Expanse::CrossingFn on_enter,
    Expanse::CrossingFn on_exit)
{
    auto expanse = std::make_shared<Expanse>(
        name,
        std::move(contains),
        std::move(on_enter),
        std::move(on_exit));
    return claim(std::move(name), std::move(expanse));
}

std::shared_ptr<Expanse> Tapestry::create_expanse(
    std::string name,
    Expanse::ContainsFn contains)
{
    return create_expanse(std::move(name), std::move(contains), {}, {});
}

std::shared_ptr<Expanse> Tapestry::create_expanse(
    std::string name,
    const Kinesis::AABB3D& bounds)
{
    return claim(std::move(name), std::make_shared<Expanse>(bounds));
}

std::shared_ptr<Expanse> Tapestry::claim(std::string name, std::shared_ptr<Expanse> expanse)
{
    if (m_shut_down) {
        MF_ERROR(Journal::Component::Nexus, Journal::Context::Init,
            "Tapestry::create_expanse: the Tapestry has shut down");
        return nullptr;
    }
    const auto [it, inserted] = m_expanses.try_emplace(std::move(name), std::move(expanse));
    if (!inserted) {
        MF_WARN(Journal::Component::Nexus, Journal::Context::Init,
            "Tapestry::create_expanse: name '{}' already registered, returning existing", it->first);
    }
    return it->second;
}

std::shared_ptr<Expanse> Tapestry::get_expanse(std::string_view name) const
{
    auto it = m_expanses.find(std::string(name));
    return it != m_expanses.end() ? it->second : nullptr;
}

void Tapestry::remove_expanse(std::string_view name)
{
    const auto found = m_expanses.find(std::string(name));
    if (found == m_expanses.end()) {
        return;
    }
    const auto expanse = found->second;
    m_expanses.erase(found);
    if (std::ranges::any_of(m_expanses, [&expanse](const auto& entry) { return entry.second == expanse; })) {
        return;
    }

    const auto fabrics = m_fabrics;
    for (const auto& fabric : fabrics) {
        fabric->remove_expanse(expanse->id());
    }
}

void Tapestry::commit_all()
{
    const auto fabrics = m_fabrics;
    for (const auto& fabric : fabrics) {
        fabric->commit();
    }
}

void Tapestry::commit_every(Vruta::ProcessingToken token)
{
    commit_every(0.0, token);
}

void Tapestry::commit_every(double interval_seconds, Vruta::ProcessingToken token)
{
    if (m_shut_down) {
        return;
    }
    Fabric::schedule_commits(*m_scheduler, m_commits, interval_seconds, token, [this, token] {
        const auto fabrics = m_fabrics;
        for (const auto& fabric : fabrics) {
            fabric->commit_by(token);
        }
    });
}

void Tapestry::stop_commits()
{
    Fabric::cancel_commits(*m_scheduler, m_commits);
}

} // namespace MayaFlux::Nexus
