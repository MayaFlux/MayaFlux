#pragma once

#include <expected>

namespace MayaFlux::Core {

/**
 * @enum SystemDialogError
 * @brief Failure modes for OS dialog operations.
 */
enum class SystemDialogError : uint8_t {
    Cancelled, ///< User dismissed the dialog without completing it.
    BackendError, ///< Platform backend failed to open or communicate.
    NotSupported, ///< No implementation available on this platform build.
};

/**
 * @enum SystemMessage
 * @brief What the OS tells a process that carries nothing and expects no answer.
 */
enum class SystemMessage : uint8_t {
    QUIT, ///< Asked to end: SIGINT, SIGTERM and SIGHUP; on macOS also Cmd-Q, Dock quit and logout; on Windows Ctrl-C, Ctrl-Break, console close, logoff and shutdown.
    USER1, ///< SIGUSR1, for the program's own use. Not on Windows.
    USER2, ///< SIGUSR2, for the program's own use. Not on Windows.
    RESUMED, ///< SIGCONT: the process was stopped and runs again. Not on Windows.
};

/**
 * @struct SystemFileFilter
 * @brief A named group of accepted file extensions for dialog filters.
 */
struct SystemFileFilter {
    std::string name;
    std::vector<std::string> extensions;
};

/**
 * @brief Result type delivered to all file dialog callbacks.
 */
using FileDialogResult = std::expected<std::filesystem::path, SystemDialogError>;

/**
 * @brief Callback type for all file dialog operations.
 */
using FileDialogCallback = std::function<void(FileDialogResult)>;

/**
 * @brief Result of a dialog that takes several files. On success it holds at
 *        least one path, in the order the dialog gave them.
 */
using FilesDialogResult = std::expected<std::vector<std::filesystem::path>, SystemDialogError>;

/**
 * @brief Callback type for dialogs that take several files.
 */
using FilesDialogCallback = std::function<void(FilesDialogResult)>;

/**
 * @class SystemBackend
 * @brief Abstract interface for native OS service backends.
 *
 * Implemented per platform: DBusBackend (Linux), COMBackend (Windows),
 * NSBackend (macOS). Portal::System owns a single instance and routes
 * all OS surface calls through it.
 *
 * Lifecycle is minimal: initialize() acquires any persistent platform
 * resource (e.g. a D-Bus session connection); shutdown() releases it.
 * Dialog operations are self-contained. Two things last: listening for a
 * SystemMessage, from watch() to unwatch(), which needs no initialize(), and
 * staying awake, from keep_awake() to allow_sleep() or shutdown().
 *
 * All dialog operations are non-blocking at the interface level.
 * The callback is invoked exactly once per call, on whichever thread
 * the platform backend uses to deliver its response. Callers that need
 * thread affinity must marshal the result themselves.
 */
class MAYAFLUX_API SystemBackend {
public:
    virtual ~SystemBackend() = default;

    SystemBackend() = default;
    SystemBackend(const SystemBackend&) = delete;
    SystemBackend& operator=(const SystemBackend&) = delete;
    SystemBackend(SystemBackend&&) noexcept = default;
    SystemBackend& operator=(SystemBackend&&) noexcept = default;

    /**
     * @brief Acquire any persistent platform resources required by this backend.
     * @return True if the backend is ready for use.
     */
    [[nodiscard]] virtual bool initialize() = 0;

    /**
     * @brief Release all platform resources held by this backend.
     */
    virtual void shutdown() = 0;

    /**
     * @brief Return true if initialize() has completed successfully.
     */
    [[nodiscard]] virtual bool is_initialized() const = 0;

    /**
     * @brief Call @p on_message each time the OS sends @p message.
     *
     * Calling again for the same message replaces this backend's callback. A
     * message is heard by one listener per process, so this fails while another
     * backend has it. A signal the process already ignores is left ignored.
     *
     * Signals that arrive together may be reported once. watch() and unwatch()
     * of one backend are not to be called from two threads at once.
     *
     * @param message    What to listen for.
     * @param on_message Runs on a thread of the backend's choosing. It must not
     *                   block or throw, and must not call watch() or unwatch().
     * @return True if the OS will now be heard.
     */
    virtual bool watch(SystemMessage message, std::function<void()> on_message) = 0;

    /**
     * @brief Stop listening for @p message and put back what handled it before.
     *
     * Once this returns the callback is neither running nor called again.
     * Does nothing when not watching.
     */
    virtual void unwatch(SystemMessage message) = 0;

    /**
     * @brief Stop listening for @p message and let the last one heard take
     *        effect as if nobody had listened.
     *
     * It goes to whatever handled it before, which for QUIT by default ends the
     * process. Does nothing when none was heard. Not to be called from the
     * message's own callback.
     */
    virtual void pass_on(SystemMessage message) = 0;

    /**
     * @brief Ask the OS not to put the machine or its screen to sleep for being
     *        idle, until allow_sleep().
     *
     * A sleep the user asks for is not held off. A hold already taken is kept
     * with its first reason. Not to be called while allow_sleep() runs.
     *
     * @param reason A short line saying why, shown where the OS lists what
     *               keeps it awake.
     * @return True if the OS took the request. False before initialize() and
     *         where the desktop has no way to ask.
     */
    virtual bool keep_awake(const std::string& reason) = 0;

    /**
     * @brief Give up what keep_awake() took. Does nothing when nothing is held.
     */
    virtual void allow_sleep() = 0;

    /**
     * @brief Present a native open-file dialog.
     *
     * @param callback    Invoked with the chosen path or a SystemDialogError.
     * @param filters     Extension filter groups shown in the dialog.
     * @param start_dir   Directory the dialog opens in. Platform default if empty.
     */
    virtual void open_file(
        FileDialogCallback callback,
        std::vector<SystemFileFilter> filters,
        std::filesystem::path start_dir) = 0;

    /**
     * @brief Present a native open-file dialog that takes several files.
     *
     * @param callback    Invoked with the chosen paths or a SystemDialogError.
     * @param filters     Extension filter groups shown in the dialog.
     * @param start_dir   Directory the dialog opens in. Platform default if empty.
     */
    virtual void open_files(
        FilesDialogCallback callback,
        std::vector<SystemFileFilter> filters,
        std::filesystem::path start_dir) = 0;

    /**
     * @brief Present a native dialog that takes one directory.
     *
     * @param callback    Invoked with the chosen directory or a SystemDialogError.
     * @param start_dir   Directory the dialog opens in. Platform default if empty.
     */
    virtual void open_folder(
        FileDialogCallback callback,
        std::filesystem::path start_dir) = 0;

    /**
     * @brief Present a native save-file dialog.
     *
     * @param callback        Invoked with the chosen path or a SystemDialogError.
     * @param suggested_name  Filename pre-filled in the dialog name field.
     * @param filters         Extension filter groups shown in the dialog.
     * @param start_dir       Directory the dialog opens in. Platform default if empty.
     */
    virtual void save_file(
        FileDialogCallback callback,
        std::string suggested_name,
        std::vector<SystemFileFilter> filters,
        std::filesystem::path start_dir) = 0;

protected:
    /** @brief A several path callback that hands @p callback the first one. */
    [[nodiscard]] static FilesDialogCallback first_of(FileDialogCallback callback)
    {
        return [callback = std::move(callback)](FilesDialogResult result) {
            if (result) {
                callback(std::move(result->front()));
            } else {
                callback(std::unexpected(result.error()));
            }
        };
    }
};

} // namespace MayaFlux::Core
