#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"

#include "chrono"
#include "source_location"
#include "string_view"

#ifdef MAYAFLUX_PLATFORM_WINDOWS
#ifdef ERROR
#undef ERROR
#endif // ERROR
#endif // MAYAFLUX_PLATFORM_WINDOWS

namespace MayaFlux::Journal {

/**
 * @enum Log Severity
 * @brief Severity levels for log messages.
 */
enum class Severity : uint8_t {
    TRACE,
    DEBUG,
    INFO,
    WARN,
    ERROR,
    FATAL,
    NONE
};

/**
 * @enum Namespace Component
 * @brief Components of the system for categorizing log messages.
 */
enum class Component : uint8_t {
    API, ///< MayaFlux/API Wrapper and convenience functions
    Buffers, ///< Buffers, Managers, processors and processing chains
    Core, ///< Core engine, backend, subsystems
    Kakshya, ///< Containers[Signalsource, Stream, File], Regions, DataProcessors
    Kriya, ///< Automatable tasks and fluent scheduling api for Nodes and Buffers
    Nodes, ///< DSP Generator and Filter Nodes, graph pipeline, node management
    Vruta, ///< Coroutines, schedulers, clocks, task management
    Yantra, ///< DSP algorithms, computational units, matrix operations, Grammar
    IO, ///< Networking, file handling, streaming
    Registry, ///< Backend and service registry
    Portal, ///< High-level user-facing API layer
    Kinesis, ///< General mathematical and physics algorithns.
    Nexus, ///< Spatial indexing and scheduling for user-defined behaviour
    USER, ///< User code, scripts, plugins
    Unknown
};

/**
 * @enum Context
 * @brief Execution contexts for log messages.
 *
 * Represents the computational domain and thread context where a log message originates.
 * This enables context-aware filtering, real-time safety validation, and performance analysis.
 */
enum class Context : uint8_t {
    // ============================================================================
    // REAL-TIME CONTEXTS (must never block, allocate, or throw)
    // ============================================================================

    AudioCallback, ///< Audio callback thread - strictest real-time requirements
    GraphicsCallback, ///< Graphics/visual rendering callback - frame-rate real-time
    Realtime, ///< Any real-time processing context (generic)

    // ============================================================================
    // BACKEND CONTEXTS
    // ============================================================================

    AudioBackend, ///< Audio processing backend (Pipewire, wasapi, coreaudio)
    GraphicsBackend, ///< Graphics/visual rendering backend (Vulkan, OpenGL)
    InputBackend, ///< Input device backend (HID, MIDI, OSC)
    NetworkBackend, ///< Network transport backend (UDP, TCP, SHM)
    CustomBackend, ///< Custom user-defined backend

    // ============================================================================
    // GPU CONTEXTS
    // ============================================================================
    GPUCompute, ///< GPU compute operations (shaders, GPGPU tasks)
    Rendering, ///< GPU rendering operations (graphics pipeline, frame rendering)
    Validation,

    // ============================================================================
    // SUBSYSTEM CONTEXTS
    // ============================================================================

    AudioSubsystem, ///< Audio subsystem operations (backend, device, stream management)
    WindowingSubsystem, ///< Windowing system operations (Win32, Wayland, Cocoa)
    GraphicsSubsystem, ///< Graphics subsystem operations (Vulkan, rendering pipeline)
    InputSubsystem, ///< Input subsystem operations (device management, event dispatch)
    NetworkSubsystem, ///< Network subsystem operations (endpoint management, data routing)
    CustomSubsystem, ///< Custom user-defined subsystem

    // ============================================================================
    // PROCESSING CONTEXTS
    // ============================================================================

    NodeProcessing, ///< Node graph processing (Nodes::NodeGraphManager)
    BufferProcessing, ///< Buffer processing (Buffers::BufferManager, processing chains)
    BufferManagement, ///< Buffer Management (Buffers::BufferManager, creating buffers)
    InputManagement, ///< Input management (Core::InputManager)
    CoroutineScheduling, ///< Coroutine scheduling and temporal coordination (Vruta::TaskScheduler)
    ContainerProcessing, ///< Container operations (Kakshya - file/stream/region processing)
    ComputeMatrix, ///< Compute operations (Yantra - algorithms, matrices, DSP)
    ImageProcessing, ///< Image processing tasks (filters, transformations)
    ShaderCompilation, ///< Shader compilation tasks (Portal::Graphics::ShaderCompiler)

    // ============================================================================
    // WORKER CONTEXTS
    // ============================================================================

    Worker, ///< Background worker thread (non-real-time scheduled tasks)
    AsyncIO, ///< Async I/O operations ( network, streaming)
    FileIO, ///< Filesystem I/O operations
    BackgroundCompile, ///< Background compilation/optimization tasks
    Networking, ///< Network operations (data transfer, protocol handling)

    // ============================================================================
    // LIFECYCLE CONTEXTS
    // ============================================================================

    Init, ///< Engine/subsystem initialization
    Shutdown, ///< Engine/subsystem shutdown and cleanup
    Configuration, ///< Configuration and parameter updates

    // ============================================================================
    // USER INTERACTION CONTEXTS
    // ============================================================================

    UI, ///< User interface thread (UI events, rendering)
    UserCode, ///< User script/plugin execution
    Interactive, ///< Interactive shell/REPL

    // ============================================================================
    // COORDINATION CONTEXTS
    // ============================================================================

    CrossSubsystem, ///< Cross-subsystem data sharing and synchronization
    ClockSync, ///< Clock synchronization (SampleClock, FrameClock coordination)
    EventDispatch, ///< Event dispatching and coordination

    // ============================================================================
    // SPECIAL CONTEXTS
    // ============================================================================

    Runtime, ///< General runtime operations (default fallback)
    Testing, ///< Testing/benchmarking context
    API, ///< API calls from external code
    Unknown ///< Unknown or unspecified context
};

/**
 * @struct Settings
 * @brief Journal settings as a config file spells them.
 *
 * Severity and the component and context lists are enumerator names, resolved
 * to Severity, Component and Context by whoever applies the settings.
 */
struct Settings {
    std::string severity; ///< Severity enumerator name, empty to leave it unchanged; a log_file sets TRACE over it
    bool sink_to_console { false };
    std::string log_file; ///< Empty for no file sink; a file sink sets the severity to TRACE
    std::vector<std::string> disable_components; ///< Component enumerator names to silence
    std::vector<std::string> disable_contexts; ///< Context enumerator names to silence
    std::vector<std::string> include_components; ///< Component enumerator names to keep, others are dropped
    std::vector<std::string> include_contexts; ///< Context enumerator names to keep, others are dropped
};

MF_DESCRIBE(Settings)

/**
 * @brief A log entry structure to encapsulate log message details.
 */
struct MAYAFLUX_API JournalEntry {
    Severity severity;
    Component component;
    Context context;
    std::string_view message;
    std::source_location location;
    std::chrono::steady_clock::time_point timestamp;

    JournalEntry(Severity sev, Component comp, Context ctx,
        std::string_view msg,
        std::source_location loc = std::source_location::current())
        : severity(sev)
        , component(comp)
        , context(ctx)
        , message(msg)
        , location(loc)
        , timestamp(std::chrono::steady_clock::now())
    {
    }

    static inline std::string severity_to_string(Severity sev)
    {
        return std::string(Reflect::enum_to_string(sev));
    }

    static inline std::string component_to_string(Component comp)
    {
        return std::string(Reflect::enum_to_string(comp));
    }

    static inline std::string context_to_string(Context ctx)
    {
        return std::string(Reflect::enum_to_string(ctx));
    }
};

}
#include "JournalEntry.describe.hpp"
