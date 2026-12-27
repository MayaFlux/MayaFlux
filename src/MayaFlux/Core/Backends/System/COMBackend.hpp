#pragma once

#ifdef MAYAFLUX_PLATFORM_WINDOWS

#include "SystemBackend.hpp"

namespace MayaFlux::Core {

/**
 * @class COMBackend
 * @brief Windows SystemBackend via IFileOpenDialog / IFileSaveDialog (Shell COM).
 *
 * Uses the modern Vista-era Shell COM interfaces from shobjidl_core.h.
 * CoInitializeEx is called once per call on the dispatch thread; the
 * dialog is modal and blocks until the user completes or dismisses it.
 * The result is delivered via callback before the thread exits.
 *
 * Messages arrive as console control events, and logoff and shutdown through a
 * hidden window on a thread of its own. Windows ends the
 * process when a console close handler returns, so after reporting one the
 * handler stays put until the program exits, for as long as Windows allows.
 * Passing a quit on, or a second one once nobody listens, ends the process
 * without running destructors, the program's own included.
 *
 * initialize() / shutdown() manage nothing persistent - COM is initialised
 * per-call on the dispatch thread. They exist to satisfy SystemBackend.
 */
class MAYAFLUX_API COMBackend final : public SystemBackend {
public:
    COMBackend();
    ~COMBackend() override;

    COMBackend(const COMBackend&) = delete;
    COMBackend& operator=(const COMBackend&) = delete;
    COMBackend(COMBackend&&) noexcept;
    COMBackend& operator=(COMBackend&&) noexcept;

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

    void invoke_dialog(
        bool is_save,
        unsigned long options,
        FilesDialogCallback callback,
        const std::vector<SystemFileFilter>& filters,
        const std::filesystem::path& start_dir,
        const std::string& suggested_name);
};

} // namespace MayaFlux::Core

#endif // MAYAFLUX_PLATFORM_WINDOWS
