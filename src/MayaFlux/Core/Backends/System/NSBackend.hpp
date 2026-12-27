#pragma once

#ifdef MAYAFLUX_PLATFORM_MACOS

#include "SystemBackend.hpp"

namespace MayaFlux::Core {

/**
 * @class NSBackend
 * @brief macOS SystemBackend via NSOpenPanel / NSSavePanel (AppKit).
 *
 * AppKit panel calls must run on the main thread. Each dialog operation
 * marshals onto the main dispatch queue via Parallel::dispatch_main_sync
 * and blocks the calling thread until the user completes or dismisses.
 * The result is delivered via callback before returning to the caller.
 *
 * Messages arrive through dispatch signal sources on a queue of their own, so
 * no run loop is needed to deliver them. Listening for QUIT also answers
 * Cmd-Q, Dock quit and logout, as the application delegate, when the program
 * has set none. Such a request is cancelled, so a logout stops until the
 * program has ended. From initialize() to shutdown() a
 * SIGPIPE left at its default is caught.
 *
 * Implementation lives in NSBackend.mm (Objective-C++) to access AppKit.
 */
class MAYAFLUX_API NSBackend final : public SystemBackend {
public:
    NSBackend();
    ~NSBackend() override;

    NSBackend(const NSBackend&) = delete;
    NSBackend& operator=(const NSBackend&) = delete;
    NSBackend(NSBackend&&) noexcept;
    NSBackend& operator=(NSBackend&&) noexcept;

    [[nodiscard]] bool initialize() override;
    void shutdown() override;
    [[nodiscard]] bool is_initialized() const override { return m_initialized; }

    bool watch(SystemMessage message, std::function<void()> on_message) override;

    void unwatch(SystemMessage message) override;

    void pass_on(SystemMessage message) override;

    bool keep_awake(const std::string& reason) override;

    void allow_sleep() override;

    void open_file(
        FileDialogCallback callback,
        std::vector<SystemFileFilter> filters,
        std::filesystem::path start_dir) override;

    void open_files(
        FilesDialogCallback callback,
        std::vector<SystemFileFilter> filters,
        std::filesystem::path start_dir) override;

    void open_folder(
        FileDialogCallback callback,
        std::filesystem::path start_dir) override;

    void save_file(
        FileDialogCallback callback,
        std::string suggested_name,
        std::vector<SystemFileFilter> filters,
        std::filesystem::path start_dir) override;

private:
    struct Listener;
    struct Awake;

    std::unordered_map<SystemMessage, std::unique_ptr<Listener>> m_listeners;
    std::unique_ptr<Awake> m_awake; ///< Held from keep_awake() to allow_sleep()
    bool m_initialized { false };
    bool m_takes_broken_pipe { false }; ///< Whether this backend installed the SIGPIPE handler
};

} // namespace MayaFlux::Core

#endif // MAYAFLUX_PLATFORM_MACOS
