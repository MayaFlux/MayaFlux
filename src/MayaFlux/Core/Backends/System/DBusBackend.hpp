#pragma once

#ifdef MAYAFLUX_PLATFORM_LINUX

#include "SystemBackend.hpp"

struct DBusConnection;

namespace MayaFlux::Core {

/**
 * @class DBusBackend
 * @brief Linux SystemBackend via the XDG Desktop Portal over D-Bus.
 *
 * Uses org.freedesktop.portal.FileChooser for file open and save dialogs.
 * The portal works correctly inside Flatpak sandboxes and across all
 * desktop environments that ship a portal implementation (GNOME, KDE, etc.).
 *
 * Messages arrive as signals. The handler only writes to an eventfd, one for
 * each message watched, which a thread reads and reports.
 * From initialize() to shutdown() a SIGPIPE left at its default is caught.
 *
 * A private session bus connection is opened during initialize() and held
 * for the lifetime of the backend. Each dialog operation spawns a short-lived
 * thread that blocks on dbus_connection_read_write() until the portal's
 * Request object signals its Response, then fires the callback and exits.
 */
class MAYAFLUX_API DBusBackend final : public SystemBackend {
public:
    DBusBackend();
    ~DBusBackend() override;

    DBusBackend(const DBusBackend&) = delete;
    DBusBackend& operator=(const DBusBackend&) = delete;
    DBusBackend(DBusBackend&&) noexcept;
    DBusBackend& operator=(DBusBackend&&) noexcept;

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
    DBusConnection* m_conn { nullptr };
    bool m_initialized { false };
    bool m_takes_broken_pipe { false }; ///< Whether this backend installed the SIGPIPE handler

    void invoke_portal(
        const char* method,
        const char* title,
        const char* option,
        FilesDialogCallback callback,
        const std::vector<SystemFileFilter>& filters,
        const std::filesystem::path& start_dir,
        const std::string& suggested) const;
};

} // namespace MayaFlux::Core

#endif // MAYAFLUX_PLATFORM_LINUX
