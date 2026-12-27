#include "System.hpp"

#include "MayaFlux/Core/Backends/System/SystemBackend.hpp"

#ifdef MAYAFLUX_PLATFORM_LINUX
#include "MayaFlux/Core/Backends/System/DBusBackend.hpp"
#elif defined(MAYAFLUX_PLATFORM_WINDOWS)
#include "MayaFlux/Core/Backends/System/COMBackend.hpp"
#elif defined(MAYAFLUX_PLATFORM_MACOS)
#include "MayaFlux/Core/Backends/System/NSBackend.hpp"
#endif

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::System {

namespace {
    bool g_initialized {};
    std::shared_ptr<Core::SystemBackend> g_backend;
    std::set<Core::SystemMessage> g_watched;
}

bool watch(Core::SystemMessage message, std::function<void()> on_message)
{
    if (!g_backend) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
            "Portal::System::watch: not initialized");
        return false;
    }
    if (!g_backend->watch(message, std::move(on_message))) {
        g_watched.erase(message);
        return false;
    }
    g_watched.insert(message);
    return true;
}

void unwatch(Core::SystemMessage message)
{
    if (g_backend && g_watched.erase(message) > 0) {
        g_backend->unwatch(message);
    }
}

bool keep_awake(const std::string& reason)
{
    if (!g_backend) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
            "Portal::System::keep_awake: not initialized");
        return false;
    }
    return g_backend->keep_awake(reason);
}

void allow_sleep()
{
    if (g_backend) {
        g_backend->allow_sleep();
    }
}

Core::SystemBackend* get_backend()
{
    return g_backend.get();
}

std::shared_ptr<Core::SystemBackend> create_backend()
{
#ifdef MAYAFLUX_PLATFORM_LINUX
    return std::make_shared<Core::DBusBackend>();
#elif defined(MAYAFLUX_PLATFORM_WINDOWS)
    return std::make_shared<Core::COMBackend>();
#elif defined(MAYAFLUX_PLATFORM_MACOS)
    return std::make_shared<Core::NSBackend>();
#endif
}

bool initialize(std::shared_ptr<Core::SystemBackend> backend)
{
    if (g_initialized) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Portal::System already initialized");
        return true;
    }

    MF_INFO(Journal::Component::Portal, Journal::Context::API,
        "Initializing Portal::System...");

    if (!backend) {
        backend = create_backend();
    }

    if (!backend->initialize()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
            "Portal::System: backend initialization failed");
        return false;
    }

    g_backend = std::move(backend);
    g_initialized = true;
    MF_INFO(Journal::Component::Portal, Journal::Context::API,
        "Portal::System initialized");
    return true;
}

void stop()
{
    if (!g_initialized) {
        return;
    }

    MF_INFO(Journal::Component::Portal, Journal::Context::API,
        "Portal::System stopped");
}

void shutdown()
{
    if (!g_initialized) {
        return;
    }

    for (const auto message : g_watched) {
        g_backend->unwatch(message);
    }
    g_watched.clear();

    g_backend->shutdown();
    g_backend.reset();

    g_initialized = false;
    MF_INFO(Journal::Component::Portal, Journal::Context::API,
        "Portal::System shutdown complete");
}

bool is_initialized()
{
    return g_initialized;
}

} // namespace MayaFlux::Portal::System
