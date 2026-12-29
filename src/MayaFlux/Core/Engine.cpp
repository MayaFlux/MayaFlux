#include "Engine.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Core/Backends/System/SystemBackend.hpp"
#include "MayaFlux/Core/Input/InputManager.hpp"
#include "MayaFlux/Core/Windowing/WindowManager.hpp"
#include "MayaFlux/IO/IOManager.hpp"
#include "MayaFlux/Kinesis/Stochastic/Stochastic.hpp"
#include "MayaFlux/Nexus/Gallery.hpp"
#include "MayaFlux/Nodes/NodeGraphManager.hpp"
#include "MayaFlux/Vruta/EventManager.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/System/System.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Transitive/Memory/Persist.hpp"

#ifdef MAYAFLUX_PLATFORM_MACOS
#include <CoreFoundation/CoreFoundation.h>
#include <future>
#endif

namespace MayaFlux::Core {

//-------------------------------------------------------------------------
// Initialization and Lifecycle
//-------------------------------------------------------------------------

Engine::Engine()
    : m_stochastic_engine(new Kinesis::Stochastic::Stochastic(Kinesis::Stochastic::Algorithm::UNIFORM))
    , m_system_backend(Portal::System::create_backend())
{
}

Engine::~Engine()
{
    End();
}

Engine::Engine(Engine&& other) noexcept
    : m_stream_info(other.m_stream_info)
    , m_graphics_config(other.m_graphics_config)
    , m_is_paused(other.m_is_paused)
    , m_is_initialized(other.m_is_initialized)
    , m_should_shutdown(other.m_should_shutdown.load())
    , m_scheduler(std::move(other.m_scheduler))
    , m_node_graph_manager(std::move(other.m_node_graph_manager))
    , m_buffer_manager(std::move(other.m_buffer_manager))
    , m_subsystem_manager(std::move(other.m_subsystem_manager))
    , m_window_manager(std::move(other.m_window_manager))
    , m_event_manager(std::move(other.m_event_manager))
    , m_input_manager(std::move(other.m_input_manager))
    , m_io_manager(std::move(other.m_io_manager))
    , m_gallery(std::move(other.m_gallery))
    , m_stochastic_engine(std::move(other.m_stochastic_engine))
    , m_system_backend(std::move(other.m_system_backend))
{
    if (m_system_backend) {
        m_system_backend->unwatch(SystemMessage::QUIT);
    }
    other.m_is_initialized = false;
    other.m_is_paused = false;
}

Engine& Engine::operator=(Engine&& other) noexcept
{
    if (this != &other) {
        End();

        m_stream_info = other.m_stream_info;
        m_graphics_config = other.m_graphics_config;

        m_subsystem_manager = std::move(other.m_subsystem_manager);
        m_node_graph_manager = std::move(other.m_node_graph_manager);
        m_buffer_manager = std::move(other.m_buffer_manager);
        m_scheduler = std::move(other.m_scheduler);
        m_window_manager = std::move(other.m_window_manager);
        m_event_manager = std::move(other.m_event_manager);
        m_input_manager = std::move(other.m_input_manager);
        m_io_manager = std::move(other.m_io_manager);
        m_gallery = std::move(other.m_gallery);
        m_stochastic_engine = std::move(other.m_stochastic_engine);
        m_system_backend = std::move(other.m_system_backend);
        if (m_system_backend) {
            m_system_backend->unwatch(SystemMessage::QUIT);
        }

        m_is_initialized = other.m_is_initialized;
        m_is_paused = other.m_is_paused;
        m_should_shutdown = other.m_should_shutdown.load();

        other.m_is_initialized = false;
        other.m_is_paused = false;
    }
    return *this;
}

void Engine::Init()
{
    Init(m_stream_info, m_graphics_config, m_input_config, m_network_config);
}

void Engine::Init(const GlobalStreamInfo& streamInfo)
{
    Init(streamInfo, m_graphics_config, m_input_config, m_network_config);
}

void Engine::Init(const GlobalStreamInfo& streamInfo, const GlobalGraphicsConfig& graphics_config, const GlobalInputConfig& input_config, const GlobalNetworkConfig& network_config)
{
    MF_LOG(Journal::Component::Core, Journal::Context::Init, "Engine initializing");
    m_stream_info = streamInfo;
    m_graphics_config = graphics_config;
    m_input_config = input_config;
    m_network_config = network_config;

    SubsystemManager::resolve_configs(m_stream_info);

    m_scheduler = std::make_shared<Vruta::TaskScheduler>(
        m_stream_info.sample_rate,
        m_graphics_config.target_frame_rate > 0 ? m_graphics_config.target_frame_rate : 60U);
    m_event_manager = std::make_shared<Vruta::EventManager>();
    m_input_manager = std::make_shared<InputManager>();

    m_buffer_manager = std::make_shared<Buffers::BufferManager>(
        m_stream_info.output.channels,
        m_stream_info.input.enabled ? m_stream_info.input.channels : 0,
        m_stream_info.sample_rate, m_stream_info.buffer_size, m_graphics_config.target_frame_rate);

    m_node_graph_manager = std::make_shared<Nodes::NodeGraphManager>(
        m_stream_info.sample_rate, m_stream_info.buffer_size, m_graphics_config.target_frame_rate);

    m_node_graph_manager->set_node_config(m_node_config);

    m_io_manager = std::make_shared<IO::IOManager>(
        m_stream_info, m_graphics_config.target_frame_rate, m_buffer_manager, m_scheduler);

    m_gallery = std::make_shared<Nexus::Gallery>(m_scheduler, m_event_manager, m_buffer_manager);

    if (m_graphics_config.windowing_backend != GlobalGraphicsConfig::WindowingBackend::NONE) {
        m_window_manager = std::make_shared<WindowManager>(m_graphics_config);
    } else {
        MF_WARN(Journal::Component::Core, Journal::Context::Init, "No windowing backend selected - running in audio-only mode");
    }

    m_subsystem_manager = std::make_shared<SubsystemManager>(
        m_node_graph_manager, m_buffer_manager, m_scheduler, m_window_manager, m_input_manager);

    m_subsystem_manager->create_audio_subsystem(m_stream_info);

    m_subsystem_manager->create_graphics_subsystem(m_graphics_config);

    m_subsystem_manager->create_network_subsystem(m_network_config);

    m_subsystem_manager->create_input_subsystem(m_input_config);

    m_buffer_manager->initialize_buffer_service();

    m_is_initialized = true;

    MF_LOG(Journal::Component::Core, Journal::Context::Init, "Audio backend: {}, Sample rate: {}", Reflect::enum_to_string(m_stream_info.backend), m_stream_info.sample_rate);
}

void Engine::Start()
{
    if (!m_is_initialized) {
        Init();
    }
    m_subsystem_manager->start_all_subsystems();
    Portal::Forma::initialize(m_node_graph_manager, m_buffer_manager, m_scheduler, m_event_manager, m_window_manager);
    Portal::System::initialize(m_system_backend);
    m_quitting.store(false, std::memory_order_release);
    watch_quit();
}

void Engine::Pause()
{
    if (m_is_paused || !m_is_initialized) {
        return;
    }

    m_subsystem_manager->pause_all_subsystems();
    m_is_paused = true;
}

void Engine::Resume()
{
    if (!m_is_paused || !m_is_initialized) {
        return;
    }

    m_subsystem_manager->resume_all_subsystems();
    m_is_paused = false;
}

bool Engine::is_running() const
{
    if (!m_is_initialized || m_is_paused) {
        return false;
    }

    if (m_is_initialized) {
        auto status = m_subsystem_manager->query_subsystem_status();
        for (const auto& [type, readiness] : status) {
            const auto& [is_ready, is_running] = readiness;
            if (is_ready && is_running) {
                return true;
            }
        }
    }
    return false;
}

bool Engine::watch_quit()
{
    return m_system_backend
        && m_system_backend->watch(SystemMessage::QUIT, [this] { on_quit(); });
}

void Engine::on_quit()
{
    if (m_awaiting.load(std::memory_order_acquire) > 0) {
        m_released_by_quit.store(true, std::memory_order_release);
        request_shutdown();
        return;
    }
    if (m_quitting.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    m_quit_thread = std::jthread([this] {
        End();
        Journal::Archivist::shutdown();
        MayaFlux::internal::cleanup_persistent_store();
        m_system_backend->pass_on(SystemMessage::QUIT);
    });
}

void Engine::await_shutdown()
{
    const uint64_t seen = m_shutdown_requests.load(std::memory_order_acquire);
    m_awaiting.fetch_add(1, std::memory_order_acq_rel);
    const bool listens = !m_listening.exchange(true, std::memory_order_acq_rel);

    if (listens && !watch_quit()) {
        MF_WARN(Journal::Component::Core, Journal::Context::Runtime,
            "Quit requests from the OS will not be heard; request_shutdown() still ends the wait");
    }

#ifdef MAYAFLUX_PLATFORM_MACOS
    run_macos_event_loop(seen);
#else
    m_shutdown_requests.wait(seen, std::memory_order_acquire);
#endif

    if (listens) {
        const bool by_quit = m_released_by_quit.exchange(false, std::memory_order_acq_rel);
        if (m_system_backend && (by_quit || !m_is_initialized)) {
            m_system_backend->unwatch(SystemMessage::QUIT);
        }
        m_listening.store(false, std::memory_order_release);
    }
    m_awaiting.fetch_sub(1, std::memory_order_acq_rel);

    MF_LOG(Journal::Component::Core, Journal::Context::Runtime,
        "Shutdown requested, awaiting all subsystem termination ......");
}

void Engine::request_shutdown()
{
    m_should_shutdown.store(true, std::memory_order_release);
    m_shutdown_requests.fetch_add(1, std::memory_order_acq_rel);
    m_shutdown_requests.notify_all();

#ifdef MAYAFLUX_PLATFORM_MACOS
    CFRunLoopStop(CFRunLoopGetMain());
#endif
}

bool Engine::is_shutdown_requested() const
{
    return m_should_shutdown.load(std::memory_order_acquire);
}

#ifdef MAYAFLUX_PLATFORM_MACOS
void Engine::run_macos_event_loop(uint64_t seen)
{
    double timeout_seconds = 1.0 / static_cast<double>(m_graphics_config.target_frame_rate);

    MF_INFO(Journal::Component::Core, Journal::Context::Runtime,
        "Main thread event loop running (polling at {}fps)",
        m_graphics_config.target_frame_rate);

    while (m_shutdown_requests.load(std::memory_order_acquire) == seen) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, timeout_seconds, false);
    }

    MF_INFO(Journal::Component::Core, Journal::Context::Runtime,
        "Main thread event loop exiting");
}
#endif

void Engine::stop_subsystems()
{
    if (!m_subsystem_manager) {
        return;
    }

#ifdef MAYAFLUX_PLATFORM_MACOS
    if (CFRunLoopGetCurrent() == CFRunLoopGetMain()) {
        auto stopped = std::async(std::launch::async, [this]() {
            m_subsystem_manager->stop();
        });
        while (stopped.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
        }
        stopped.get();
        return;
    }
#endif

    m_subsystem_manager->stop();
}

void Engine::End()
{
    const auto caller = std::this_thread::get_id();
    if (m_ender.load(std::memory_order_acquire) == caller) {
        return;
    }
    while (m_ending.exchange(true, std::memory_order_acq_rel)) {
        m_ending.wait(true, std::memory_order_acquire);
    }
    m_ender.store(caller, std::memory_order_release);

    teardown();

    m_ender.store(std::thread::id {}, std::memory_order_release);
    m_ending.store(false, std::memory_order_release);
    m_ending.notify_all();
}

void Engine::teardown()
{
    if (!m_is_initialized)
        return;

    if (m_system_backend) {
        m_system_backend->unwatch(SystemMessage::QUIT);
    }

    Portal::Forma::shutdown();

    Portal::System::shutdown();

    if (m_event_manager) {
        m_event_manager->terminate_all_events();
    }

    if (m_node_graph_manager) {
        m_node_graph_manager->terminate_active_processing();
    }

    if (m_io_manager) {
        m_io_manager->stop();
    }

    stop_subsystems();

    if (m_io_manager) {
        m_io_manager->shutdown();
    }

    if (m_scheduler) {
        m_scheduler->terminate_all_tasks();
    }

    if (m_gallery) {
        m_gallery->shutdown();
        m_gallery.reset();
    }

    if (m_buffer_manager) {
        m_buffer_manager->terminate_active_buffers();
        m_buffer_manager.reset();
    }

    if (m_window_manager) {
        m_window_manager->set_terminate();
        auto windows = m_window_manager->get_windows();
        for (auto& window : windows) {
            m_window_manager->destroy_window(window, true);
        }
        m_window_manager.reset();
    }

    if (m_node_graph_manager) {
        m_node_graph_manager.reset();
    }

    if (m_subsystem_manager) {
        m_subsystem_manager->shutdown();
    }

    m_is_initialized = false;
    m_is_paused = false;
}

Nodes::NodeConfig& Engine::get_node_config()
{
    if (m_node_graph_manager) {
        return m_node_graph_manager->get_node_config();
    }

    return m_node_config;
}

void Engine::set_node_config(const Nodes::NodeConfig& config)
{
    m_node_config = config;
    if (m_node_graph_manager) {
        m_node_graph_manager->set_node_config(config);
    }
}

} // namespace MayaFlux::Core
