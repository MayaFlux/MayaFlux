#pragma once

#include "SubsystemManager.hpp"

#include "GlobalGraphicsInfo.hpp"
#include "GlobalInputConfig.hpp"
#include "GlobalNetworkConfig.hpp"
#include "GlobalStreamInfo.hpp"
#include "MayaFlux/Journal/JournalEntry.hpp"
#include "MayaFlux/Nodes/NodeSpec.hpp"
#include "MayaFlux/Transitive/Reflect/Describe.hpp"

namespace MayaFlux::Kinesis::Stochastic {
class Stochastic;
}

namespace MayaFlux::Vruta {
class EventManager;
}

namespace MayaFlux::IO {
class IOManager;
}

namespace MayaFlux::Nexus {
class Gallery;
}

namespace MayaFlux::Core {

class WindowManager;
class InputManager;
class SystemBackend;

/**
 * @struct ConfigFileSchema
 * @brief The contents of a config file: stream, graphics, input, network and journal sections.
 *
 * Its member names are the keys of the file, read by JSONSerializer. It is the
 * file format only; the settings in force live in the Engine's own Global* configs.
 */
struct ConfigFileSchema {
    GlobalStreamInfo stream;
    GlobalGraphicsConfig graphics;
    GlobalInputConfig input;
    GlobalNetworkConfig network;
    Journal::Settings journal;
};

MF_DESCRIBE(ConfigFileSchema)

/**
 * @class Engine
 * @brief Central lifecycle manager and component orchestrator for the MayaFlux processing system
 *
 * The Engine serves as the primary entry point and lifecycle coordinator for MayaFlux, acting as:
 * - **Lifecycle Manager**: Controls initialization, startup, pause/resume, and shutdown sequences
 * - **Component Initializer**: Creates and configures core system components with proper dependencies
 * - **Access Router**: Provides centralized access to all major subsystems and managers
 * - **Reference Holder**: Maintains shared ownership of core components to ensure proper lifetime management
 *
 * **Core Responsibilities:**
 * 1. **System Initialization**: Orchestrates the creation and configuration of all core components
 * 2. **Lifecycle Control**: Manages the start/stop/pause/resume cycle of the entire processing system
 * 3. **Component Access**: Provides unified access to subsystems (audio, scheduling, node graph, buffers)
 * 4. **Resource Management**: Ensures proper construction/destruction order and shared ownership
 *
 * **Architecture Philosophy:**
 * The Engine follows a "batteries included but replaceable" approach:
 * - Provides sensible defaults and automatic component wiring for ease of use
 * - Allows advanced users to access individual components directly for custom workflows
 * - Enables completely custom component instantiation when needed
 *
 * **Usage Patterns:**
 *
 * *Simple Usage (Recommended):*
 * ```cpp
 * Engine engine;
 * engine.Init(48000, 512, 2, 0);  // 48kHz, 512 samples, stereo out
 * engine.Start();
 * // Use engine.get_scheduler(), engine.get_node_graph_manager(), etc.
 * ```
 *
 * *Advanced Usage:*
 * ```cpp
 * Engine engine;
 * auto custom_scheduler = std::make_shared<CustomScheduler>();
 * engine.Init(stream_info);
 * // Replace default scheduler with custom implementation
 * engine.get_scheduler() = custom_scheduler;
 * ```
 *
 * *Offline Processing:*
 * ```cpp
 * // Engine components can be used without hardware I/O
 * auto scheduler = engine.get_scheduler();
 * auto node_graph = engine.get_node_graph_manager();
 * // Process manually without Start()
 * ```
 *
 * The Engine does not perform direct signal processing or scheduling - it delegates these
 * responsibilities to specialized subsystems while ensuring they work together coherently.
 */
class MAYAFLUX_API Engine {
public:
    //-------------------------------------------------------------------------
    // Initialization and Lifecycle
    //-------------------------------------------------------------------------

    /**
     * @brief Constructs a new Engine instance
     * @param type The type of audio backend to use
     *
     * Creates a new Engine instance with the specified audio backend.
     * The backend type determines the underlying audio API used for device management
     * and stream processing.
     */
    Engine();

    /**
     * @brief Destroys the Engine instance and cleans up resources
     *
     * Stops and closes any active streams and frees allocated resources.
     */
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    /**
     * @brief Move constructor
     * @param other Engine instance to move from
     */
    Engine(Engine&& other) noexcept;

    /**
     * @brief Move assignment operator
     * @param other Engine instance to move from
     * @return Reference to this Engine
     */
    Engine& operator=(Engine&& other) noexcept;

    /**
     * @brief Initializes all system components and prepares for processing
     *
     * Orchestrates the initialization sequence for all core components:
     * - Creates and configures the task scheduler with the specified sample rate
     * - Initializes the node graph manager and buffer manager
     * - Sets up subsystem managers and audio backend
     * - Establishes proper component interconnections
     *
     * This method must be called before Start().
     */
    void Init();

    /**
     * @brief Initializes the processing engine with a custom stream configuration
     * @param streamInfo Configuration for sample rate, buffer size, and channels
     *
     * Configures the processing engine with the specified stream information.
     * This method must be called before starting the engine.
     */
    void Init(const GlobalStreamInfo& streamInfo);

    /**
     * @brief Initializes the processing engine with custom stream and graphics configurations
     * @param streamInfo Configuration for sample rate, buffer size, and channels
     * @param graphics_config Configuration for graphics/windowing backend
     * @param input_config Configuration for input handling
     * @param network_config Configuration for network subsystem
     *
     * Configures the processing engine with the specified stream and graphics information.
     * This method must be called before starting the engine.
     */
    void Init(const GlobalStreamInfo& streamInfo, const GlobalGraphicsConfig& graphics_config, const GlobalInputConfig& input_config, const GlobalNetworkConfig& network_config);

    /**
     * @brief Starts the coordinated processing of all subsystems
     *
     * Initiates the processing lifecycle by:
     * - Starting the audio backend and opening streams
     * - Beginning task scheduler execution
     * - Activating node graph processing
     * - Enabling real-time audio I/O
     *
     * Init() must be called first to prepare all components.
     *
     * From here to End() the engine hears the OS asking the process to quit,
     * until such a request has ended a wait in await_shutdown().
     * While a thread is in await_shutdown() a request releases it. With none, the
     * engine is ended, the persistent store released and the journal shut down,
     * and the request then takes the course it would have taken unheard.
     */
    void Start();

    /**
     * @brief Pauses all processing while maintaining system state
     *
     * Temporarily halts processing activities:
     * - Pauses the audio stream
     * - Suspends task scheduler execution
     * - Holds network delivery, leaving connections and listeners open
     * - Closes MIDI input ports until Resume()
     * - Maintains all component state for later resumption
     */
    void Pause();

    /**
     * @brief Resumes processing from paused state
     *
     * Restarts all processing activities:
     * - Resumes the audio stream
     * - Reactivates task scheduler
     * - Hands over the network data that arrived meanwhile
     * - Reopens the MIDI ports Pause() closed
     * - Continues from the exact state when paused
     */
    void Resume();

    /**
     * @brief Stops all processing and performs clean shutdown
     *
     * Orchestrates the shutdown sequence:
     * - Terminates all active tasks and coroutines
     * - Stops and closes audio streams
     * - Releases all resources and buffers
     * - Resets components to uninitialized state
     *
     * A call from another thread while one is running waits for it to finish, so
     * it must not come from a thread End() itself waits on, such as one running a
     * subsystem's stop(). A repeated call on the same thread returns at once.
     */
    void End();

    /**
     * @brief Checks if the coordinated processing system is currently active
     * @return true if all subsystems are running and processing, false otherwise
     *
     * This reflects the overall system state - true only when the audio stream
     * is active, schedulers are running, and the system is processing data.
     */
    bool is_running() const;

    /**
     * @brief Checks if the engine has been initialized and configured
     * @return true if the engine is initialized and configured, false otherwise
     *
     * This indicates whether Init() has been successfully called and the system
     * is ready for processing. Note that is_running() may still return false if
     * the system is paused or not started yet.
     */
    bool is_configured() const { return m_is_initialized; }

    //-------------------------------------------------------------------------
    // Configuration Access
    //-------------------------------------------------------------------------

    /**
     * @brief Gets the current stream configuration
     * @return Reference to the GlobalStreamInfo struct
     */
    inline GlobalStreamInfo& get_stream_info() { return m_stream_info; }

    /**
     * @brief Gets the current graphics configuration
     * @return Reference to the GlobalGraphicsConfig struct
     */
    inline GlobalGraphicsConfig& get_graphics_config() { return m_graphics_config; }

    /**
     * @brief Gets the current input configuration
     * @return Reference to the GlobalInputConfig struct
     */
    inline GlobalInputConfig& get_input_config() { return m_input_config; }

    /**
     * @brief Gets the current network configuration
     * @return Reference to the GlobalNetworkConfig struct
     */
    inline GlobalNetworkConfig& get_network_config() { return m_network_config; }

    /**
     * @brief Gets the current node processing configuration
     * @return Reference to the Nodes::NodeConfig struct
     */
    Nodes::NodeConfig& get_node_config();

    /**
     * @brief Sets the node processing configuration
     * @param config The new node configuration to apply
     */
    void set_node_config(const Nodes::NodeConfig& config);

    //-------------------------------------------------------------------------
    // Component Access - Engine acts as access router to all subsystems
    //-------------------------------------------------------------------------

    /**
     * @brief Gets the node graph manager
     * @return Shared pointer to the NodeGraphManager for node-based processing
     *
     * The NodeGraphManager handles the computational graph of processing nodes.
     * Access through Engine ensures proper initialization and lifetime management.
     */
    inline std::shared_ptr<Nodes::NodeGraphManager> get_node_graph_manager() { return m_node_graph_manager; }

    /**
     * @brief Gets the task scheduler
     * @return Shared pointer to the TaskScheduler for coroutine-based timing
     *
     * The TaskScheduler manages sample-accurate timing and coroutine execution.
     * Access through Engine ensures proper clock synchronization with audio.
     */
    inline std::shared_ptr<Vruta::TaskScheduler> get_scheduler() { return m_scheduler; }

    /**
     * @brief Gets the buffer manager
     * @return Shared pointer to the BufferManager for memory management
     *
     * The BufferManager handles efficient allocation and reuse of audio buffers.
     * Access through Engine ensures buffers are sized correctly for the stream.
     */
    inline std::shared_ptr<Buffers::BufferManager> get_buffer_manager() { return m_buffer_manager; }

    /**
     * @brief Gets the window manager
     * @return Shared pointer to the WindowManager for windowing operations
     *
     * The WindowManager handles creation and management of application windows.
     * Access through Engine ensures proper graphics backend initialization.
     */
    inline std::shared_ptr<WindowManager> get_window_manager() { return m_window_manager; }

    /**
     * @brief Gets the event manager
     * @return Shared pointer to the EventManager for input/event handling
     *
     * The EventManager processes input events (keyboard, mouse, etc.).
     * Access through Engine ensures events are routed correctly to windows.
     */
    inline std::shared_ptr<Vruta::EventManager> get_event_manager() { return m_event_manager; }

    /**
     * @brief Gets the input manager
     * @return Shared pointer to the InputManager for handling user input
     *
     * The InputManager manages various input devices (HID, MIDI, etc.).
     * Access through Engine ensures proper device initialization and event routing.
     */
    inline std::shared_ptr<InputManager> get_input_manager() { return m_input_manager; }

    /**
     * @brief Gets the IO manager
     * @return Shared pointer to the IOManager for media loading and dispatch
     *
     * The IOManager provides high-level functions for loading video/audio files
     * and manages the dispatch of decode requests to background threads.
     * Access through Engine ensures proper initialization and integration with buffers.
     */
    inline std::shared_ptr<IO::IOManager> get_io_manager() { return m_io_manager; }

    /**
     * @brief Gets the Nexus gallery
     * @return Shared pointer to the Gallery that creates and lists Tapestries and Fabrics
     *
     * End() shuts down what the Gallery still lists, even if the caller holds it.
     */
    inline std::shared_ptr<Nexus::Gallery> get_gallery() { return m_gallery; }

    /**
     * @brief Gets the stochastic signal generator engine
     * @return Pointer to the Stochastic engine for random/procedural generation
     *
     * The Stochastic engine provides a unified interface for generating random values
     * and procedural signals across all domains. Access through Engine ensures a
     * single shared instance is used throughout the system for consistent behavior and state management.
     */
    inline Kinesis::Stochastic::Stochastic* get_stochastic_engine() { return m_stochastic_engine.get(); }

    /**
     * @brief Gets the subsystem manager for advanced component access
     * @return Shared pointer to SubsystemManager for subsystem coordination
     *
     * The SubsystemManager provides access to specialized subsystems like
     * audio backends, graphics systems, and custom processing domains.
     */
    inline std::shared_ptr<SubsystemManager> get_subsystem_manager() { return m_subsystem_manager; }

    /**
     * @brief Get typed access to a specific subsystem
     * @tparam SubsystemType Expected type of the subsystem
     * @param tokens Token configuration identifying the subsystem
     * @return Shared pointer to subsystem or nullptr if not found
     */
    std::shared_ptr<ISubsystem> get_subsystem(SubsystemType type)
    {
        return m_subsystem_manager->get_subsystem(type);
    }

    /**
     * @brief Blocks until a shutdown is requested after the call began
     *
     * While it blocks it also listens for the OS asking the process to quit,
     * through the engine's system backend. On macOS it runs the CFRunLoop,
     * which AppKit needs, and should be called on the main thread.
     *
     * A wait the OS ended stops listening, so a second request takes its own
     * course and can end a slow shutdown. A wait ended by request_shutdown()
     * leaves a started engine listening until End().
     */
    void await_shutdown();

    /**
     * @brief Request shutdown from any thread
     *
     * Releases an await_shutdown() that is waiting. Thread-safe. A request made
     * before a wait began does not end that wait.
     */
    void request_shutdown();

    /**
     * @brief Check if shutdown has been requested
     * @return true if shutdown was requested
     */
    bool is_shutdown_requested() const;

private:
    //-------------------------------------------------------------------------
    // System Components
    //-------------------------------------------------------------------------

    GlobalStreamInfo m_stream_info {}; ///< Stream configuration
    GlobalGraphicsConfig m_graphics_config {}; ///< Graphics/windowing configuration
    GlobalInputConfig m_input_config {}; ///< Input configuration
    GlobalNetworkConfig m_network_config {}; ///< Network configuration
    Nodes::NodeConfig m_node_config {}; ///< Node processing configuration

    bool m_is_paused {}; ///< Pause state flag
    bool m_is_initialized {};

    std::atomic<bool> m_should_shutdown { false };
    std::atomic<bool> m_listening { false }; ///< Held by the one await_shutdown() that listens for QUIT
    std::atomic<uint32_t> m_awaiting { 0 }; ///< Threads inside await_shutdown()
    std::atomic<bool> m_released_by_quit { false }; ///< The OS, not the program, ended the wait in progress
    std::atomic<bool> m_quitting { false }; ///< A quit with no waiter is being carried out
    std::atomic<bool> m_ending { false }; ///< Held by the thread inside End()
    std::atomic<std::thread::id> m_ender {}; ///< Which thread that is
    std::atomic<uint64_t> m_shutdown_requests { 0 }; ///< Calls to request_shutdown(); await_shutdown() waits for it to move

    //-------------------------------------------------------------------------
    // Core Components
    //-------------------------------------------------------------------------

    std::shared_ptr<Vruta::TaskScheduler> m_scheduler; ///< Task scheduler
    std::shared_ptr<Nodes::NodeGraphManager> m_node_graph_manager; ///< Node graph manager
    std::shared_ptr<Buffers::BufferManager> m_buffer_manager; ///< Buffer manager
    std::shared_ptr<SubsystemManager> m_subsystem_manager;
    std::shared_ptr<WindowManager> m_window_manager; ///< Window manager (Windowing subsystem)
    std::shared_ptr<Vruta::EventManager> m_event_manager; ///< Event manager
    std::shared_ptr<InputManager> m_input_manager; ///< Input manager (HID/MIDI/etc.)
    std::shared_ptr<IO::IOManager> m_io_manager; ///< IO manager for video/audio loading and dispatch
    std::shared_ptr<Nexus::Gallery> m_gallery; ///< Creates and lists Tapestries and Fabrics
    std::unique_ptr<Kinesis::Stochastic::Stochastic> m_stochastic_engine; ///< Core stochastic engine for random generation
    std::shared_ptr<SystemBackend> m_system_backend; ///< Hears quit requests; shared with Portal::System once started

    /**
     * @brief Stops subsystems while servicing required main thread work on macOS.
     */
    void stop_subsystems();

    /** @brief The body of End(), run by one thread at a time. */
    void teardown();

    /** @brief Listen for QUIT, replacing any callback the backend held for it. */
    bool watch_quit();

    /** @brief Release the waiter, or with none, carry the quit out. */
    void on_quit();

#ifdef MAYAFLUX_PLATFORM_MACOS
    void run_macos_event_loop(uint64_t seen);
#endif

    std::jthread m_quit_thread; ///< Carries out a quit nobody waits for; last, so it is joined first
};

} // namespace MayaFlux::Core
#include "Engine.describe.hpp"
