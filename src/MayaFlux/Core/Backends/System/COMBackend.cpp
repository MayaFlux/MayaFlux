#ifdef MAYAFLUX_PLATFORM_WINDOWS

#include "COMBackend.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"

#include <windows.h>
#include <shobjidl_core.h>

#include <future>

#ifdef ERROR
#undef ERROR
#endif

namespace MayaFlux::Core {

namespace {

    constexpr std::array<std::pair<DWORD, SystemMessage>, 3> k_console_messages { {
        { CTRL_C_EVENT, SystemMessage::QUIT },
        { CTRL_BREAK_EVENT, SystemMessage::QUIT },
        { CTRL_CLOSE_EVENT, SystemMessage::QUIT },
    } };

    /**
     * @brief For each message, the callback of whoever listens. The console
     *        handler is given nothing else to find it by.
     */
    std::array<std::atomic<const std::function<void()>*>, Reflect::enum_count<SystemMessage>()> s_listening {};
    std::atomic<uint32_t> s_callers { 0 };

    /** @brief For each message, whether a console event has carried it. Read by pass_on(). */
    std::array<std::atomic<bool>, Reflect::enum_count<SystemMessage>()> s_heard {};

    /**
     * @brief Call whoever listens for @p message.
     * @return True if someone does.
     */
    bool report(SystemMessage message)
    {
        s_callers.fetch_add(1);
        const auto* on_message = s_listening[static_cast<size_t>(message)].load();
        if (on_message) {
            s_heard[static_cast<size_t>(message)].store(true);
            (*on_message)();
        }
        s_callers.fetch_sub(1);
        s_callers.notify_all();
        return on_message != nullptr;
    }

    /**
     * @brief End the process as a quit nobody heard does, without running any
     *        destructor, which is how the unhandled signal ends it elsewhere.
     *        ExitProcess would run them after stopping every other thread, with
     *        the engine they belong to possibly still live.
     */
    void end_process()
    {
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(STATUS_CONTROL_C_EXIT));
    }

    /**
     * @brief Console control handler. It does not return from a close event,
     *        which would end the process before shutdown could run. A quit that
     *        follows a heard one, with nobody listening any more, ends the
     *        process at once.
     */
    BOOL WINAPI report_console_event(DWORD type)
    {
        bool handled {};
        for (const auto& [event, message] : k_console_messages) {
            if (event != type) {
                continue;
            }
            if (report(message)) {
                handled = true;
            } else if (s_heard[static_cast<size_t>(message)].load()) {
                end_process();
            }
        }

        if (handled && type == CTRL_CLOSE_EVENT) {
            Sleep(INFINITE);
        }
        return handled ? TRUE : FALSE;
    }

    /**
     * @brief Install report_console_event, once per process, and never remove
     *        it. Windows holds the handler list while a handler runs, and a close
     *        is never returned from, so changing the list then would not return
     *        either. With nobody listening it passes every event on.
     * @return True if it is installed.
     */
    bool add_console_handler()
    {
        static const bool added = SetConsoleCtrlHandler(report_console_event, TRUE) != 0;
        return added;
    }

    constexpr const wchar_t* k_session_window_class = L"MayaFluxSessionWindow";

    /**
     * @brief Hears logoff and shutdown. As with a console close, it does not
     *        return from an end it has reported, or the process would go first.
     */
    LRESULT CALLBACK session_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
    {
        if (message == WM_QUERYENDSESSION) {
            return TRUE;
        }
        if (message == WM_ENDSESSION) {
            if (wparam && report(SystemMessage::QUIT)) {
                Sleep(INFINITE);
            }
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    /**
     * @brief Make the one hidden window that hears the session end, on a thread
     *        of its own. A process with user32 loaded gets no console logoff or
     *        shutdown event, and a message only window gets no broadcast, so it
     *        is a top level window. It lasts as long as the process.
     */
    void open_session_window()
    {
        static const bool opened = [] {
            std::promise<void> ready;
            auto waited = ready.get_future();

            std::thread([ready = std::move(ready)]() mutable {
                WNDCLASSEXW description {};
                description.cbSize = sizeof(description);
                description.lpfnWndProc = session_window_proc;
                description.hInstance = GetModuleHandleW(nullptr);
                description.lpszClassName = k_session_window_class;
                RegisterClassExW(&description);

                const HWND window = CreateWindowExW(0, k_session_window_class, L"", WS_OVERLAPPED,
                    0, 0, 0, 0, nullptr, nullptr, description.hInstance, nullptr);
                ready.set_value();
                if (!window) {
                    MF_ERROR(Journal::Component::Core, Journal::Context::API,
                        "COMBackend: no session window, error {}", GetLastError());
                    return;
                }

                MSG message {};
                while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                    DispatchMessageW(&message);
                }
            }).detach();

            return waited.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
        }();

        if (!opened) {
            MF_WARN(Journal::Component::Core, Journal::Context::API,
                "COMBackend: the session window is slow to open");
        }
    }

    /**
     * @brief Convert a UTF-8 std::string to a UTF-16 std::wstring.
     */
    std::wstring to_wide(const std::string& s)
    {
        if (s.empty()) {
            return {};
        }
        const int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
        std::wstring result(len - 1, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, result.data(), len);
        return result;
    }

    /**
     * @brief Convert a UTF-16 std::wstring to a UTF-8 std::string.
     */
    std::string to_narrow(const std::wstring& ws)
    {
        if (ws.empty()) {
            return {};
        }
        const int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, nullptr, 0, nullptr, nullptr);
        std::string result(len - 1, '\0');
        WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, result.data(), len, nullptr, nullptr);
        return result;
    }

    /**
     * @brief Build a COMDLG_FILTERSPEC array from SystemFileFilter entries.
     *
     * Both the name and pattern wstrings must outlive the COMDLG_FILTERSPEC array,
     * so they are returned as parallel vectors that the caller keeps alive.
     */
    void build_filter_specs(
        const std::vector<SystemFileFilter>& filters,
        std::vector<std::wstring>& names,
        std::vector<std::wstring>& patterns,
        std::vector<COMDLG_FILTERSPEC>& specs)
    {
        names.reserve(filters.size());
        patterns.reserve(filters.size());
        specs.reserve(filters.size());

        for (const auto& f : filters) {
            names.push_back(to_wide(f.name));

            std::wstring pattern;
            for (size_t i = 0; i < f.extensions.size(); ++i) {
                if (i > 0) {
                    pattern += L';';
                }
                pattern += (f.extensions[i] == "*") ? L"*.*" : L"*." + to_wide(f.extensions[i]);
            }
            patterns.push_back(std::move(pattern));

            specs.push_back({ names.back().c_str(), patterns.back().c_str() });
        }
    }

    std::optional<std::filesystem::path> path_of(IShellItem* item)
    {
        PWSTR raw = nullptr;
        if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) || !raw) {
            return std::nullopt;
        }
        std::filesystem::path path(raw);
        CoTaskMemFree(raw);
        return path;
    }

    /**
     * @brief What a shown dialog chose. Empty if any choice has no file system path.
     */
    std::vector<std::filesystem::path> chosen_paths(IFileDialog* dialog, bool multiple)
    {
        std::vector<std::filesystem::path> chosen;

        if (!multiple) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dialog->GetResult(&item)) && item) {
                if (auto path = path_of(item)) {
                    chosen.push_back(std::move(*path));
                }
                item->Release();
            }
            return chosen;
        }

        IShellItemArray* items = nullptr;
        if (FAILED(static_cast<IFileOpenDialog*>(dialog)->GetResults(&items)) || !items) {
            return chosen;
        }

        DWORD count = 0;
        items->GetCount(&count);
        for (DWORD i = 0; i < count; ++i) {
            IShellItem* item = nullptr;
            std::optional<std::filesystem::path> path;
            if (SUCCEEDED(items->GetItemAt(i, &item)) && item) {
                path = path_of(item);
                item->Release();
            }
            if (!path) {
                chosen.clear();
                break;
            }
            chosen.push_back(std::move(*path));
        }
        items->Release();
        return chosen;
    }

    /**
     * @brief Run one COM file dialog on the calling thread.
     *
     * CoInitializeEx / CoUninitialize are called here so the dispatch
     * thread owns its own COM apartment. Fires @p callback before returning.
     */
    void run_dialog(
        bool is_save,
        FILEOPENDIALOGOPTIONS options,
        FilesDialogCallback callback,
        const std::vector<SystemFileFilter>& filters,
        const std::filesystem::path& start_dir,
        const std::string& suggested_name)
    {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        if (FAILED(hr)) {
            MF_ERROR(Journal::Component::Core, Journal::Context::API,
                "COMBackend: CoInitializeEx failed: 0x{:08X}", static_cast<uint32_t>(hr));
            callback(std::unexpected(SystemDialogError::BackendError));
            return;
        }

        IFileDialog* dialog = nullptr;
        const CLSID clsid = is_save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
        const IID iid = is_save ? IID_IFileSaveDialog : IID_IFileOpenDialog;

        hr = CoCreateInstance(clsid, nullptr, CLSCTX_ALL, iid,
            reinterpret_cast<void**>(&dialog));

        if (FAILED(hr) || !dialog) {
            MF_ERROR(Journal::Component::Core, Journal::Context::API,
                "COMBackend: CoCreateInstance failed: 0x{:08X}", static_cast<uint32_t>(hr));
            CoUninitialize();
            callback(std::unexpected(SystemDialogError::BackendError));
            return;
        }

        if (options != 0) {
            FILEOPENDIALOGOPTIONS current {};
            dialog->GetOptions(&current);
            dialog->SetOptions(current | options);
        }

        std::vector<std::wstring> names, pattern_strings;
        std::vector<COMDLG_FILTERSPEC> specs;
        build_filter_specs(filters, names, pattern_strings, specs);
        if (!specs.empty()) {
            dialog->SetFileTypes(static_cast<UINT>(specs.size()), specs.data());
        }

        if (is_save && !suggested_name.empty()) {
            dialog->SetFileName(to_wide(suggested_name).c_str());
        }

        if (!start_dir.empty()) {
            IShellItem* folder = nullptr;
            hr = SHCreateItemFromParsingName(start_dir.wstring().c_str(), nullptr,
                IID_IShellItem, reinterpret_cast<void**>(&folder));
            if (SUCCEEDED(hr) && folder) {
                dialog->SetFolder(folder);
                folder->Release();
            }
        }

        hr = dialog->Show(nullptr);

        if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            dialog->Release();
            CoUninitialize();
            callback(std::unexpected(SystemDialogError::Cancelled));
            return;
        }

        if (FAILED(hr)) {
            MF_ERROR(Journal::Component::Core, Journal::Context::API,
                "COMBackend: dialog Show failed: 0x{:08X}", static_cast<uint32_t>(hr));
            dialog->Release();
            CoUninitialize();
            callback(std::unexpected(SystemDialogError::BackendError));
            return;
        }

        auto chosen = chosen_paths(dialog, (options & FOS_ALLOWMULTISELECT) != 0);
        dialog->Release();
        CoUninitialize();

        if (chosen.empty()) {
            callback(std::unexpected(SystemDialogError::BackendError));
        } else {
            callback(std::move(chosen));
        }
    }

} // namespace

// =============================================================================
// Lifecycle
// =============================================================================

struct COMBackend::Listener {
    SystemMessage message;
    std::function<void()> on_message;

    Listener(SystemMessage listened_for, std::function<void()> callback)
        : message(listened_for)
        , on_message(std::move(callback))
    {
    }

    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    ~Listener()
    {
        const std::function<void()>* mine = &on_message;
        if (!s_listening[static_cast<size_t>(message)].compare_exchange_strong(mine, nullptr)) {
            return;
        }
        for (auto inside = s_callers.load(); inside != 0; inside = s_callers.load()) {
            s_callers.wait(inside);
        }
    }
};

struct COMBackend::Awake {
    HANDLE request;

    explicit Awake(HANDLE held)
        : request(held)
    {
    }

    Awake(const Awake&) = delete;
    Awake& operator=(const Awake&) = delete;

    ~Awake()
    {
        PowerClearRequest(request, PowerRequestDisplayRequired);
        PowerClearRequest(request, PowerRequestSystemRequired);
        CloseHandle(request);
    }
};

COMBackend::COMBackend() = default;
COMBackend::COMBackend(COMBackend&&) noexcept = default;
COMBackend& COMBackend::operator=(COMBackend&&) noexcept = default;

COMBackend::~COMBackend()
{
    m_listeners.clear();
}

bool COMBackend::watch(SystemMessage message, std::function<void()> on_message)
{
    unwatch(message);

    if (std::ranges::none_of(k_console_messages, [message](const auto& row) { return row.second == message; })) {
        return false;
    }

    s_heard[static_cast<size_t>(message)].store(false);
    auto listener = std::make_unique<Listener>(message, std::move(on_message));

    const std::function<void()>* nobody { nullptr };
    if (!s_listening[static_cast<size_t>(message)].compare_exchange_strong(nobody, &listener->on_message)) {
        return false;
    }
    if (!add_console_handler()) {
        MF_ERROR(Journal::Component::Core, Journal::Context::API,
            "COMBackend: SetConsoleCtrlHandler failed, error {}", GetLastError());
        return false;
    }

    if (message == SystemMessage::QUIT) {
        open_session_window();
    }

    m_listeners[message] = std::move(listener);
    return true;
}

void COMBackend::unwatch(SystemMessage message)
{
    m_listeners.erase(message);
}

void COMBackend::pass_on(SystemMessage message)
{
    const bool heard = s_heard[static_cast<size_t>(message)].exchange(false);
    unwatch(message);
    if (heard && message == SystemMessage::QUIT) {
        std::fflush(nullptr);
        end_process();
    }
}

bool COMBackend::initialize()
{
    if (m_initialized) {
        return true;
    }
    m_initialized = true;
    MF_INFO(Journal::Component::Core, Journal::Context::API,
        "COMBackend initialized");
    return true;
}

void COMBackend::shutdown()
{
    if (!m_initialized) {
        return;
    }
    m_awake.reset();
    m_initialized = false;
    MF_INFO(Journal::Component::Core, Journal::Context::API,
        "COMBackend shutdown");
}

// =============================================================================
// Staying awake
// =============================================================================

bool COMBackend::keep_awake(const std::string& reason)
{
    if (!m_initialized) {
        return false;
    }
    if (m_awake) {
        return true;
    }

    std::wstring why = to_wide(reason);
    REASON_CONTEXT context {};
    context.Version = POWER_REQUEST_CONTEXT_VERSION;
    context.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
    context.Reason.SimpleReasonString = why.data();

    const HANDLE request = PowerCreateRequest(&context);
    if (request == INVALID_HANDLE_VALUE) {
        MF_ERROR(Journal::Component::Core, Journal::Context::API,
            "COMBackend: PowerCreateRequest failed: {}", GetLastError());
        return false;
    }

    m_awake = std::make_unique<Awake>(request);
    if (!PowerSetRequest(request, PowerRequestSystemRequired)
        || !PowerSetRequest(request, PowerRequestDisplayRequired)) {
        MF_ERROR(Journal::Component::Core, Journal::Context::API,
            "COMBackend: PowerSetRequest failed: {}", GetLastError());
        m_awake.reset();
        return false;
    }
    return true;
}

void COMBackend::allow_sleep()
{
    m_awake.reset();
}

// =============================================================================
// Dialog operations
// =============================================================================

void COMBackend::open_file(
    FileDialogCallback callback,
    std::vector<SystemFileFilter> filters,
    std::filesystem::path start_dir)
{
    invoke_dialog(false, 0, first_of(std::move(callback)), filters, start_dir, {});
}

void COMBackend::open_files(
    FilesDialogCallback callback,
    std::vector<SystemFileFilter> filters,
    std::filesystem::path start_dir)
{
    invoke_dialog(false, FOS_ALLOWMULTISELECT, std::move(callback), filters, start_dir, {});
}

void COMBackend::open_folder(
    FileDialogCallback callback,
    std::filesystem::path start_dir)
{
    invoke_dialog(false, FOS_PICKFOLDERS, first_of(std::move(callback)), {}, start_dir, {});
}

void COMBackend::save_file(
    FileDialogCallback callback,
    std::string suggested_name,
    std::vector<SystemFileFilter> filters,
    std::filesystem::path start_dir)
{
    invoke_dialog(true, 0, first_of(std::move(callback)), filters, start_dir, suggested_name);
}

void COMBackend::invoke_dialog(
    bool is_save,
    unsigned long options,
    FilesDialogCallback callback,
    const std::vector<SystemFileFilter>& filters,
    const std::filesystem::path& start_dir,
    const std::string& suggested_name)
{
    if (!m_initialized) {
        callback(std::unexpected(SystemDialogError::BackendError));
        return;
    }

    std::thread(run_dialog, is_save, options, std::move(callback), filters, start_dir, suggested_name).detach();
}

} // namespace MayaFlux::Core

#endif // MAYAFLUX_PLATFORM_WINDOWS
