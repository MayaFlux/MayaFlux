#pragma once

/**
 * @file API/Core.hpp
 * @brief Core engine lifecycle and configuration API
 *
 * This header provides the fundamental engine control and configuration
 * functions that form the foundation of the MayaFlux framework. All other
 * subsystems depend on the engine being properly initialized and configured.
 *
 * The Core API handles:
 * - Engine initialization with various stream configurations
 * - Engine lifecycle management (Start, Pause, Resume, End)
 * - Access to core engine context and configuration
 * - Global stream information queries
 *
 * This is typically the first API users interact with when setting up
 * a MayaFlux application, and other API modules depend on these functions
 * for accessing engine subsystems.
 */

#include "MayaFlux/Core/SessionManager.hpp"

namespace MayaFlux {

namespace Core {
    struct GlobalStreamInfo;
    struct GlobalGraphicsConfig;
    struct GlobalInputConfig;
    struct GlobalNetworkConfig;
    class Engine;
}

//-------------------------------------------------------------------------
// Engine Management
//-------------------------------------------------------------------------

/**
 * @brief Checks if the default engine has been initialized
 * @return true if the engine is initialized, false otherwise
 */
MAYAFLUX_API bool is_initialized();

/**
 * @brief Checks if the default engine has currently accepted all configurations and initialized all managers
 * @return true if the engine is fully configured and ready for processing, false otherwise
 */
MAYAFLUX_API bool is_configured();

/**
 * @brief Gets the default engine instance
 * @return Reference to the default Engine
 *
 * Creates the engine if it doesn't exist yet. This is the centrally managed
 * engine instance that all convenience functions in this namespace operate on.
 */
MAYAFLUX_API Core::Engine& get_context();

/**
 * @brief Initializes the default engine with specified parameters
 * @param sample_rate Audio sample rate in Hz
 * @param buffer_size Size of audio processing buffer in frames
 * @param num_out_channels Number of output channels
 * @param num_in_channels Number of input channels
 *
 * Convenience wrapper for Engine::Init() on the default engine.
 */
MAYAFLUX_API void Init(uint32_t sample_rate, uint32_t buffer_size = 512, uint32_t num_out_channels = 2, uint32_t num_in_channels = 0);

/**
 * @brief Initializes the default engine with default settings
 *
 * Convenience wrapper for Engine::Init() on the default engine.
 */
MAYAFLUX_API void Init();

/**
 * @brief Initializes the default engine with specified stream and graphics info
 * @param stream_info Configuration for sample rate, buffer size, and channels
 * @param graphics_info Configuration for graphics/windowing backend
 * @param input_config Configuration for input handling
 * @param network_config Configuration for network subsystem
 *
 * Convenience wrapper for Engine::Init() on the default engine.
 */
MAYAFLUX_API void Init(Core::GlobalStreamInfo stream_info, Core::GlobalGraphicsConfig graphics_config, Core::GlobalInputConfig input_config, Core::GlobalNetworkConfig network_config);

/**
 * @brief Starts audio processing on the default engine
 *
 * Convenience wrapper for Engine::Start() on the default engine.
 *
 * A quit request from the OS while nothing is waiting in Await() ends the
 * engine and then takes its course, which by default ends the process.
 */
MAYAFLUX_API void Start();

/**
 * @brief Pauses audio processing on the default engine
 *
 * Convenience wrapper for Engine::Pause() on the default engine.
 */
MAYAFLUX_API void Pause();

/**
 * @brief Resumes audio processing on the default engine
 *
 * Convenience wrapper for Engine::Resume() on the default engine.
 */
MAYAFLUX_API void Resume();

/**
 * @brief Blocks the calling thread until a quit request or Unblock() ends the wait
 *
 * Returns on Ctrl-C, on SIGINT, SIGTERM or SIGHUP (a closed terminal), on
 * Ctrl-Break or a closed console on Windows, or when Unblock() is called
 * during the wait. Other threads keep running. Never reads
 * stdin, so stdin-driven backends remain free to use it while this call blocks.
 *
 * Usage (optional):
 * ```cpp
 * MayaFlux::Start();
 * std::cout << "Press Ctrl-C to stop...\n";
 * MayaFlux::Await();
 * MayaFlux::End();
 * ```
 */
MAYAFLUX_API void Await();

/**
 * @brief Releases a blocked Await() so the application can proceed to End()
 *
 * Does not stop processing or release resources, and does not allow restarting.
 * Call End() afterwards to shut down. Does nothing if no engine exists.
 */
MAYAFLUX_API void Unblock();

/**
 * @brief Stops and cleans up the default engine
 *
 * Convenience wrapper for Engine::End() on the default engine.
 */
MAYAFLUX_API void End();

//-------------------------------------------------------------------------
// Sessions
//-------------------------------------------------------------------------

/**
 * @brief The session manager over the managers of the default engine
 * @return Null before Init(), and after End()
 */
MAYAFLUX_API std::shared_ptr<Core::SessionManager> get_session_manager();

/**
 * @brief Make a session: whatever is registered between open_session() and close_session()
 *
 * Nodes, networks, buffers, tasks, events, windows, Nexus objects, what is stored and what
 * state<T>() makes, whichever code registers it.
 *
 * @code
 * auto first = create_session("first");
 *
 * open_session(first);
 * auto tone = vega.Sine(220.0) | Audio;
 * schedule_metro(0.5, [] { state<Stage>().turn += 0.1F; });
 * close_session(first);
 *
 * on_key_pressed(window, IO::Keys::Space, [first] { release_session(first); });
 * @endcode
 *
 * @param name For telling sessions apart. Need not be unique.
 * @return Null before Init()
 */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::Session> create_session(std::string name = {});

/**
 * @brief Make a session and add its first function, which run_session() runs
 *
 * @code
 * auto tones = create_session([] { auto tone = vega.Sine(220.0) | Audio; }, "tones");
 * run_session(tones);
 *
 * tones->add([] { schedule_metro(0.5, [] { state<Stage>().turn += 0.1F; }); });
 * run_session(tones);      // only what was added since
 *
 * release_session(tones);
 * run_session(tones);      // both again
 * @endcode
 *
 * See Core::Session::add() for what a function may capture.
 *
 * @return Null before Init()
 */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::Session> create_session(std::function<void()> code, std::string name = {});

/**
 * @brief Run the code of a session that has not run since its last release, in the order it was added
 *
 * When a function throws, what it registered is released and the exception carries on.
 */
MAYAFLUX_API void run_session(const std::shared_ptr<Core::Session>& session);

/** @brief From now on, what is registered is this session's. Another one that is open goes on when it is closed. */
MAYAFLUX_API void open_session(const std::shared_ptr<Core::Session>& session);

/** @brief Stop adding to a session. What it has keeps running, and it can be opened again to add more. */
MAYAFLUX_API void close_session(const std::shared_ptr<Core::Session>& session);

/** @brief Remove everything a session has, as End() does for the whole program. Its code stays and can run again. */
MAYAFLUX_API void release_session(const std::shared_ptr<Core::Session>& session);

/** @brief Release every session, the last one first. What is outside any session stays. */
MAYAFLUX_API void release_all_sessions();

/**
 * @brief Release every session, then run this one, so that it is the only one
 *
 * One that is up starts over. What is outside any session stays.
 */
MAYAFLUX_API void run_exclusive_session(const std::shared_ptr<Core::Session>& session);

/** @brief Release a session, let go of its code and forget it. */
MAYAFLUX_API void remove_session(const std::shared_ptr<Core::Session>& session);

}
