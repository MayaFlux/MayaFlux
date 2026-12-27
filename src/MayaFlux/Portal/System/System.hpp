#pragma once

#include "MayaFlux/Core/Backends/System/SystemBackend.hpp"

namespace MayaFlux::Portal::System {

/**
 * @brief Access the active platform backend.
 *
 * Returns nullptr if Portal::System has not been initialized.
 * Intended for use by Portal::System sub-modules only.
 */
MAYAFLUX_API Core::SystemBackend* get_backend();

/**
 * @brief A new backend for this platform, not yet initialized.
 */
MAYAFLUX_API std::shared_ptr<Core::SystemBackend> create_backend();

/**
 * @brief Call @p on_message each time the OS sends @p message.
 *
 * Needs initialize(), which Engine::Start() does, and lasts until unwatch() or
 * shutdown(). Calling again for the same message replaces the callback. The
 * engine listens for QUIT from Start() and Await() listens again while it
 * blocks, so a QUIT callback given here after Start() replaces the engine's
 * until Await() takes it back.
 *
 * @code
 * Portal::System::watch(Core::SystemMessage::USER1, [] { });
 * @endcode
 *
 * @param on_message Runs on a thread of the backend's choosing. It must not
 *                   block or throw, and must not call watch(), unwatch() or
 *                   End().
 * @return True if the OS will now be heard. False before initialize(), for a
 *         signal the process ignores, and where the platform has no such message.
 */
MAYAFLUX_API bool watch(Core::SystemMessage message, std::function<void()> on_message);

/**
 * @brief Stop a watch() made here. Does nothing for a message not watched here.
 *
 * Once this returns the callback is neither running nor called again.
 */
MAYAFLUX_API void unwatch(Core::SystemMessage message);

/**
 * @brief Ask the OS not to put the machine or its screen to sleep for being
 *        idle, until allow_sleep() or shutdown().
 *
 * For a long recording or a show nobody touches. A sleep the user asks for,
 * by closing the lid or choosing Sleep, still happens. Needs initialize(),
 * which Engine::Start() does. A second call keeps the first hold. Not to be
 * called while allow_sleep() runs.
 *
 * @code
 * Portal::System::keep_awake("Recording");
 * @endcode
 *
 * @param reason A short line saying why, shown where the OS lists what keeps
 *               it awake.
 * @return True if the OS took the request. False before initialize() and
 *         where the desktop has no way to ask.
 */
MAYAFLUX_API bool keep_awake(const std::string& reason);

/**
 * @brief Give up what keep_awake() took. Does nothing when nothing is held.
 */
MAYAFLUX_API void allow_sleep();

/**
 * @brief Initialize Portal::System.
 *
 * Must be called before any Portal::System free functions are used.
 * No subsystem dependency is required; call at any point after engine
 * construction and before the first dialog or OS interaction.
 *
 * Initializes, in order:
 *   - Portal::System::Dialog (file chooser, save, folder picker)
 *
 * @param backend The backend to use, shared with the caller. One is created
 *                when null.
 * @return True if initialization succeeded.
 */
MAYAFLUX_API bool initialize(std::shared_ptr<Core::SystemBackend> backend = nullptr);

/**
 * @brief Stop active Portal::System operations.
 *
 * Cancels any in-progress dialog if the platform backend supports it.
 * Call before shutdown().
 */
MAYAFLUX_API void stop();

/**
 * @brief Shutdown Portal::System and release all resources.
 *
 * Must be called after stop().
 */
MAYAFLUX_API void shutdown();

/**
 * @brief Return true if Portal::System has been initialized.
 */
MAYAFLUX_API bool is_initialized();

} // namespace MayaFlux::Portal::System
