#ifdef MAYAFLUX_PLATFORM_LINUX

#include "DBusBackend.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"

#include <csignal>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#if __has_include(<dbus/dbus.h>)
#include <dbus/dbus.h>
#elif __has_include(<dbus-1.0/dbus/dbus.h>)
#include <dbus-1.0/dbus/dbus.h>
#else
#error "dbus/dbus.h not found"
#endif

namespace MayaFlux::Core {

namespace {

    constexpr const char* k_portal_service = "org.freedesktop.portal.Desktop";
    constexpr const char* k_portal_path = "/org/freedesktop/portal/desktop";
    constexpr const char* k_portal_iface = "org.freedesktop.portal.FileChooser";
    constexpr const char* k_request_iface = "org.freedesktop.portal.Request";
    constexpr const char* k_signal_response = "Response";
    constexpr const char* k_inhibit_iface = "org.freedesktop.portal.Inhibit";
    constexpr dbus_uint32_t k_inhibit_idle = 8;

    constexpr std::array<std::pair<int, SystemMessage>, 6> k_signal_messages { {
        { SIGINT, SystemMessage::QUIT },
        { SIGTERM, SystemMessage::QUIT },
        { SIGHUP, SystemMessage::QUIT },
        { SIGUSR1, SystemMessage::USER1 },
        { SIGUSR2, SystemMessage::USER2 },
        { SIGCONT, SystemMessage::RESUMED },
    } };

    void absorb_broken_pipe(int /*signal_number*/) { }

    /**
     * @brief Catch SIGPIPE where nothing else handles it, so a write to a closed
     *        pipe fails with EPIPE. Caught and not ignored, so that a program
     *        started from this one gets the default back.
     * @return True if this call installed the handler.
     */
    bool take_broken_pipe()
    {
        struct sigaction current {};
        if (sigaction(SIGPIPE, nullptr, &current) != 0 || current.sa_handler != SIG_DFL) {
            return false;
        }
        struct sigaction action {};
        sigemptyset(&action.sa_mask);
        action.sa_handler = absorb_broken_pipe;
        action.sa_flags = SA_RESTART;
        return sigaction(SIGPIPE, &action, nullptr) == 0;
    }

    void return_broken_pipe()
    {
        struct sigaction current {};
        if (sigaction(SIGPIPE, nullptr, &current) == 0 && current.sa_handler == absorb_broken_pipe) {
            struct sigaction original {};
            sigemptyset(&original.sa_mask);
            original.sa_handler = SIG_DFL;
            sigaction(SIGPIPE, &original, nullptr);
        }
    }

    /**
     * @brief For each message, one more than the descriptor the signal handler
     *        reports to, or 0 when nobody listens. A handler is given nothing
     *        else to find its listener by.
     */
    std::array<std::atomic<int>, Reflect::enum_count<SystemMessage>()> s_listening {};
    std::atomic<uint32_t> s_handlers_running { 0 };

    /** @brief For each message, the signal last heard, or 0. Read by pass_on(). */
    std::array<std::atomic<int>, Reflect::enum_count<SystemMessage>()> s_last_heard {};

    void count_up(int fd)
    {
        const uint64_t one { 1 };
        [[maybe_unused]] const auto written = ::write(fd, &one, sizeof(one));
    }

    void report_signal(int signal_number)
    {
        const int saved_errno = errno;
        s_handlers_running.fetch_add(1);
        for (const auto& [number, message] : k_signal_messages) {
            if (number != signal_number) {
                continue;
            }
            if (const int held = s_listening[static_cast<size_t>(message)].load(); held != 0) {
                s_last_heard[static_cast<size_t>(message)].store(signal_number);
                count_up(held - 1);
            }
        }
        s_handlers_running.fetch_sub(1);
        errno = saved_errno;
    }

    void append_string_variant(DBusMessageIter& arr, const char* key, const char* value)
    {
        DBusMessageIter entry, variant;
        dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, static_cast<const void*>(&key));
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &variant);
        dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, static_cast<const void*>(&value));
        dbus_message_iter_close_container(&entry, &variant);
        dbus_message_iter_close_container(&arr, &entry);
    }

    /**
     * @brief Append a NUL terminated byte array option (type ay) to an open options dict iter.
     */
    void append_path_variant(DBusMessageIter& arr, const char* key, const std::string& path)
    {
        DBusMessageIter entry, variant, bytes;
        dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, static_cast<const void*>(&key));
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "ay", &variant);
        dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY, "y", &bytes);
        const char* data = path.c_str();
        dbus_message_iter_append_fixed_array(&bytes, DBUS_TYPE_BYTE, &data, static_cast<int>(path.size() + 1));
        dbus_message_iter_close_container(&variant, &bytes);
        dbus_message_iter_close_container(&entry, &variant);
        dbus_message_iter_close_container(&arr, &entry);
    }

    void append_true_variant(DBusMessageIter& arr, const char* key)
    {
        DBusMessageIter entry, variant;
        const dbus_bool_t value = TRUE;
        dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, static_cast<const void*>(&key));
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &variant);
        dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &value);
        dbus_message_iter_close_container(&entry, &variant);
        dbus_message_iter_close_container(&arr, &entry);
    }

    /**
     * @brief Append the filters option as a(sa(us)) to an open options dict iter.
     *
     * XDG portal filter format: array of (label, array of (type, pattern)).
     * Type 0 = glob, type 1 = MIME type.
     */
    void append_filters(DBusMessageIter& opts, const std::vector<SystemFileFilter>& filters)
    {
        if (filters.empty()) {
            return;
        }

        DBusMessageIter entry, variant, outer, filter_struct, pattern_arr, pattern_struct;
        const char* key = "filters";

        dbus_message_iter_open_container(&opts, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, static_cast<const void*>(&key));
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "a(sa(us))", &variant);
        dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY, "(sa(us))", &outer);

        for (const auto& f : filters) {
            dbus_message_iter_open_container(&outer, DBUS_TYPE_STRUCT, nullptr, &filter_struct);
            const char* label = f.name.c_str();
            dbus_message_iter_append_basic(&filter_struct, DBUS_TYPE_STRING, static_cast<const void*>(&label));
            dbus_message_iter_open_container(&filter_struct, DBUS_TYPE_ARRAY, "(us)", &pattern_arr);

            for (const auto& ext : f.extensions) {
                std::string glob = (ext == "*") ? "*" : "*." + ext;
                const char* glob_cstr = glob.c_str();
                dbus_uint32_t type = 0;
                dbus_message_iter_open_container(&pattern_arr, DBUS_TYPE_STRUCT, nullptr, &pattern_struct);
                dbus_message_iter_append_basic(&pattern_struct, DBUS_TYPE_UINT32, &type);
                dbus_message_iter_append_basic(&pattern_struct, DBUS_TYPE_STRING, static_cast<const void*>(&glob_cstr));
                dbus_message_iter_close_container(&pattern_arr, &pattern_struct);
            }

            dbus_message_iter_close_container(&filter_struct, &pattern_arr);
            dbus_message_iter_close_container(&outer, &filter_struct);
        }

        dbus_message_iter_close_container(&variant, &outer);
        dbus_message_iter_close_container(&entry, &variant);
        dbus_message_iter_close_container(&opts, &entry);
    }

    /**
     * @brief Percent-decode a URI component, in-place.
     *
     * Only decodes valid %XX sequences; leaves invalid ones as-is.
     */
    std::string percent_decode(std::string_view sv)
    {
        std::string out;
        out.reserve(sv.size());
        for (size_t i = 0; i < sv.size(); ++i) {
            if (sv[i] == '%' && i + 2 < sv.size()) {
                auto hex = [](char c) -> int {
                    if (c >= '0' && c <= '9')
                        return c - '0';
                    if (c >= 'A' && c <= 'F')
                        return c - 'A' + 10;
                    if (c >= 'a' && c <= 'f')
                        return c - 'a' + 10;
                    return -1;
                };
                int hi = hex(sv[i + 1]);
                int lo = hex(sv[i + 2]);
                if (hi >= 0 && lo >= 0) {
                    out += static_cast<char>((hi << 4) | lo);
                    i += 2;
                    continue;
                }
            }
            out += sv[i];
        }
        return out;
    }

    /**
     * @brief Block on @p conn until the portal Request signal arrives,
     *        then fire @p callback and return.
     *
     * Runs on a dedicated thread. Does not touch the backend's m_conn;
     * receives its own private connection pointer allocated per-call.
     */
    void dispatch_loop(DBusConnection* conn, std::string request_path, FilesDialogCallback callback)
    {
        while (true) {
            const bool connected = dbus_connection_read_write(conn, 100);
            DBusMessage* msg = dbus_connection_pop_message(conn);
            if (!msg) {
                if (!connected) {
                    dbus_connection_close(conn);
                    dbus_connection_unref(conn);
                    callback(std::unexpected(SystemDialogError::BackendError));
                    return;
                }
                continue;
            }

            const bool is_signal = dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_SIGNAL;
            const bool on_request = (dbus_message_get_path(msg) == request_path);
            const bool is_response = dbus_message_has_member(msg, k_signal_response);

            if (is_signal && on_request && is_response) {
                dbus_uint32_t response_code = 0;
                DBusMessageIter iter;
                dbus_message_iter_init(msg, &iter);
                dbus_message_iter_get_basic(&iter, &response_code);

                if (response_code != 0) {
                    dbus_message_unref(msg);
                    dbus_connection_close(conn);
                    dbus_connection_unref(conn);
                    callback(std::unexpected(
                        response_code == 1
                            ? SystemDialogError::Cancelled
                            : SystemDialogError::BackendError));
                    return;
                }

                dbus_message_iter_next(&iter);
                DBusMessageIter results;
                dbus_message_iter_recurse(&iter, &results);

                std::vector<std::filesystem::path> chosen;

                while (dbus_message_iter_get_arg_type(&results) == DBUS_TYPE_DICT_ENTRY) {
                    DBusMessageIter kv;
                    dbus_message_iter_recurse(&results, &kv);

                    const char* key = nullptr;
                    dbus_message_iter_get_basic(&kv, static_cast<void*>(&key));

                    if (key && std::string_view(key) == "uris") {
                        dbus_message_iter_next(&kv);
                        DBusMessageIter variant, arr;
                        dbus_message_iter_recurse(&kv, &variant);
                        dbus_message_iter_recurse(&variant, &arr);

                        while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRING) {
                            const char* uri = nullptr;
                            dbus_message_iter_get_basic(&arr, static_cast<void*>(&uri));
                            if (uri) {
                                std::string_view sv(uri);
                                if (sv.starts_with("file://")) {
                                    sv.remove_prefix(7);
                                }
                                if (auto path = percent_decode(sv); !path.empty()) {
                                    chosen.emplace_back(std::move(path));
                                }
                            }
                            dbus_message_iter_next(&arr);
                        }
                        break;
                    }
                    dbus_message_iter_next(&results);
                }

                dbus_message_unref(msg);
                dbus_connection_close(conn);
                dbus_connection_unref(conn);

                if (chosen.empty()) {
                    callback(std::unexpected(SystemDialogError::BackendError));
                } else {
                    callback(std::move(chosen));
                }
                return;
            }

            dbus_message_unref(msg);
        }
    }

} // namespace

// =============================================================================
// Lifecycle
// =============================================================================

struct DBusBackend::Listener {
    SystemMessage message;
    int fd;
    std::array<std::optional<struct sigaction>, k_signal_messages.size()> previous_actions;
    std::jthread thread;

    Listener(SystemMessage listened_for, int listening_fd)
        : message(listened_for)
        , fd(listening_fd)
    {
    }

    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    ~Listener()
    {
        for (size_t i = 0; i < k_signal_messages.size(); ++i) {
            if (previous_actions[i]) {
                sigaction(k_signal_messages[i].first, &*previous_actions[i], nullptr);
            }
        }
        s_listening[static_cast<size_t>(message)].store(0);
        while (s_handlers_running.load() != 0) {
            std::this_thread::yield();
        }
        thread = {};
        ::close(fd);
    }
};

struct DBusBackend::Awake {
    DBusConnection* connection;
    std::string request;

    Awake(DBusConnection* held_by, std::string request_path)
        : connection(held_by)
        , request(std::move(request_path))
    {
    }

    Awake(const Awake&) = delete;
    Awake& operator=(const Awake&) = delete;

    ~Awake()
    {
        DBusMessage* close = dbus_message_new_method_call(
            k_portal_service, request.c_str(), k_request_iface, "Close");
        if (!close) {
            return;
        }
        dbus_message_set_no_reply(close, TRUE);
        dbus_connection_send(connection, close, nullptr);
        dbus_connection_flush(connection);
        dbus_message_unref(close);
    }
};

DBusBackend::DBusBackend() = default;

DBusBackend::DBusBackend(DBusBackend&& other) noexcept
    : m_listeners(std::move(other.m_listeners))
    , m_awake(std::move(other.m_awake))
    , m_conn(std::exchange(other.m_conn, nullptr))
    , m_initialized(std::exchange(other.m_initialized, false))
    , m_takes_broken_pipe(std::exchange(other.m_takes_broken_pipe, false))
{
}

DBusBackend& DBusBackend::operator=(DBusBackend&& other) noexcept
{
    if (this != &other) {
        shutdown();
        m_listeners = std::move(other.m_listeners);
        m_awake = std::move(other.m_awake);
        m_conn = std::exchange(other.m_conn, nullptr);
        m_initialized = std::exchange(other.m_initialized, false);
        m_takes_broken_pipe = std::exchange(other.m_takes_broken_pipe, false);
    }
    return *this;
}

DBusBackend::~DBusBackend()
{
    m_listeners.clear();
    shutdown();
}

bool DBusBackend::watch(SystemMessage message, std::function<void()> on_message)
{
    unwatch(message);

    const int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd < 0) {
        MF_ERROR(Journal::Component::Core, Journal::Context::API,
            "DBusBackend: eventfd failed, errno {}", errno);
        return false;
    }

    int nobody { 0 };
    if (!s_listening[static_cast<size_t>(message)].compare_exchange_strong(nobody, fd + 1)) {
        ::close(fd);
        return false;
    }

    s_last_heard[static_cast<size_t>(message)].store(0);
    auto listener = std::make_unique<Listener>(message, fd);

    listener->thread = std::jthread([fd, on_message = std::move(on_message)](const std::stop_token& stop) {
        const std::stop_callback wake(stop, [fd] { count_up(fd); });
        pollfd waited { .fd = fd, .events = POLLIN, .revents = 0 };

        while (!stop.stop_requested()) {
            if (::poll(&waited, 1, -1) < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            uint64_t count {};
            if (::read(fd, &count, sizeof(count)) == sizeof(count) && !stop.stop_requested()) {
                on_message();
            }
        }
    });

    struct sigaction action {};
    sigemptyset(&action.sa_mask);
    action.sa_handler = report_signal;
    action.sa_flags = SA_RESTART;

    bool heard {};
    for (size_t i = 0; i < k_signal_messages.size(); ++i) {
        const auto [signal_number, carried] = k_signal_messages[i];
        struct sigaction previous {};
        if (carried != message || sigaction(signal_number, nullptr, &previous) != 0
            || previous.sa_handler == SIG_IGN) {
            continue;
        }
        if (sigaction(signal_number, &action, nullptr) == 0) {
            listener->previous_actions[i] = previous;
            heard = true;
        }
    }

    if (heard) {
        m_listeners[message] = std::move(listener);
    }
    return heard;
}

void DBusBackend::unwatch(SystemMessage message)
{
    m_listeners.erase(message);
}

void DBusBackend::pass_on(SystemMessage message)
{
    const int heard = s_last_heard[static_cast<size_t>(message)].exchange(0);
    unwatch(message);
    if (heard != 0) {
        ::raise(heard);
    }
}

bool DBusBackend::initialize()
{
    if (m_initialized) {
        return true;
    }

    if (!m_takes_broken_pipe) {
        m_takes_broken_pipe = take_broken_pipe();
    }

    DBusError err;
    dbus_error_init(&err);

    m_conn = dbus_bus_get_private(DBUS_BUS_SESSION, &err);

    if (!m_conn || dbus_error_is_set(&err)) {
        MF_ERROR(Journal::Component::Core, Journal::Context::API,
            "DBusBackend: session bus connection failed: {}",
            dbus_error_is_set(&err) ? err.message : "unknown");
        dbus_error_free(&err);
        return false;
    }

    dbus_connection_set_exit_on_disconnect(m_conn, FALSE);

    m_initialized = true;
    MF_INFO(Journal::Component::Core, Journal::Context::API,
        "DBusBackend initialized");
    return true;
}

void DBusBackend::shutdown()
{
    if (std::exchange(m_takes_broken_pipe, false)) {
        return_broken_pipe();
    }

    if (!m_initialized) {
        return;
    }

    m_awake.reset();
    dbus_connection_close(m_conn);
    dbus_connection_unref(m_conn);
    m_conn = nullptr;
    m_initialized = false;

    MF_INFO(Journal::Component::Core, Journal::Context::API,
        "DBusBackend shutdown");
}

// =============================================================================
// Staying awake
// =============================================================================

bool DBusBackend::keep_awake(const std::string& reason)
{
    if (!m_initialized) {
        return false;
    }
    if (m_awake) {
        return true;
    }

    DBusMessage* call = dbus_message_new_method_call(
        k_portal_service, k_portal_path, k_inhibit_iface, "Inhibit");
    if (!call) {
        return false;
    }

    const char* parent = "";
    DBusMessageIter args, opts;
    dbus_message_iter_init_append(call, &args);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, static_cast<const void*>(&parent));
    dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &k_inhibit_idle);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &opts);
    append_string_variant(opts, "reason", reason.c_str());
    dbus_message_iter_close_container(&args, &opts);

    DBusError err;
    dbus_error_init(&err);
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(m_conn, call, 5000, &err);
    dbus_message_unref(call);

    if (!reply) {
        MF_ERROR(Journal::Component::Core, Journal::Context::API,
            "DBusBackend: portal inhibit failed: {}",
            dbus_error_is_set(&err) ? err.message : "no reply");
        dbus_error_free(&err);
        return false;
    }

    DBusMessageIter result;
    if (dbus_message_iter_init(reply, &result)
        && dbus_message_iter_get_arg_type(&result) == DBUS_TYPE_OBJECT_PATH) {
        const char* request_path = nullptr;
        dbus_message_iter_get_basic(&result, static_cast<void*>(&request_path));
        m_awake = std::make_unique<Awake>(m_conn, request_path);
    }
    dbus_message_unref(reply);
    return m_awake != nullptr;
}

void DBusBackend::allow_sleep()
{
    m_awake.reset();
}

// =============================================================================
// Dialog operations
// =============================================================================

void DBusBackend::open_file(
    FileDialogCallback callback,
    std::vector<SystemFileFilter> filters,
    std::filesystem::path start_dir)
{
    invoke_portal("OpenFile", "Open File", nullptr, first_of(std::move(callback)), filters, start_dir, {});
}

void DBusBackend::open_files(
    FilesDialogCallback callback,
    std::vector<SystemFileFilter> filters,
    std::filesystem::path start_dir)
{
    invoke_portal("OpenFile", "Open Files", "multiple", std::move(callback), filters, start_dir, {});
}

void DBusBackend::open_folder(
    FileDialogCallback callback,
    std::filesystem::path start_dir)
{
    invoke_portal("OpenFile", "Open Folder", "directory", first_of(std::move(callback)), {}, start_dir, {});
}

void DBusBackend::save_file(
    FileDialogCallback callback,
    std::string suggested_name,
    std::vector<SystemFileFilter> filters,
    std::filesystem::path start_dir)
{
    invoke_portal("SaveFile", "Save File", nullptr, first_of(std::move(callback)), filters, start_dir, suggested_name);
}

void DBusBackend::invoke_portal(
    const char* method,
    const char* title,
    const char* option,
    FilesDialogCallback callback,
    const std::vector<SystemFileFilter>& filters,
    const std::filesystem::path& start_dir,
    const std::string& suggested) const
{
    if (!m_initialized) {
        callback(std::unexpected(SystemDialogError::BackendError));
        return;
    }

    DBusError err;
    dbus_error_init(&err);

    // Each dialog call gets its own private connection for the dispatch thread
    DBusConnection* call_conn = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!call_conn || dbus_error_is_set(&err)) {
        MF_ERROR(Journal::Component::Core, Journal::Context::API,
            "DBusBackend: failed to open per-call connection: {}",
            dbus_error_is_set(&err) ? err.message : "unknown");
        dbus_error_free(&err);
        callback(std::unexpected(SystemDialogError::BackendError));
        return;
    }

    dbus_connection_set_exit_on_disconnect(call_conn, FALSE);

    const std::string response_match = std::string("type='signal',interface='") + k_request_iface
        + "',member='" + k_signal_response + "'";

    dbus_bus_add_match(call_conn, response_match.c_str(), &err);
    if (dbus_error_is_set(&err)) {
        MF_ERROR(Journal::Component::Core, Journal::Context::API,
            "DBusBackend: add_match failed: {}", err.message);
        dbus_error_free(&err);
        dbus_connection_close(call_conn);
        dbus_connection_unref(call_conn);
        callback(std::unexpected(SystemDialogError::BackendError));
        return;
    }

    DBusMessage* call_msg = dbus_message_new_method_call(
        k_portal_service, k_portal_path, k_portal_iface, method);

    if (!call_msg) {
        dbus_connection_close(call_conn);
        dbus_connection_unref(call_conn);
        callback(std::unexpected(SystemDialogError::BackendError));
        return;
    }

    const char* parent = "";

    DBusMessageIter args, opts;
    dbus_message_iter_init_append(call_msg, &args);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, static_cast<const void*>(&parent));
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, static_cast<const void*>(&title));
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &opts);

    if (!start_dir.empty()) {
        append_path_variant(opts, "current_folder", start_dir.string());
    }
    if (!suggested.empty()) {
        append_string_variant(opts, "current_name", suggested.c_str());
    }

    if (option) {
        append_true_variant(opts, option);
    }

    append_filters(opts, filters);

    dbus_message_iter_close_container(&args, &opts);

    DBusMessage* reply = dbus_connection_send_with_reply_and_block(call_conn, call_msg, 5000, &err);
    dbus_message_unref(call_msg);

    if (!reply || dbus_error_is_set(&err)) {
        MF_ERROR(Journal::Component::Core, Journal::Context::API,
            "DBusBackend: portal method call failed: {}",
            dbus_error_is_set(&err) ? err.message : "no reply");
        dbus_error_free(&err);
        dbus_connection_close(call_conn);
        dbus_connection_unref(call_conn);
        callback(std::unexpected(SystemDialogError::BackendError));
        return;
    }

    const char* request_path_cstr = nullptr;
    DBusMessageIter reply_iter;
    dbus_message_iter_init(reply, &reply_iter);
    dbus_message_iter_get_basic(&reply_iter, static_cast<void*>(&request_path_cstr));
    std::string request_path = request_path_cstr ? request_path_cstr : "";
    dbus_message_unref(reply);

    if (request_path.empty()) {
        dbus_connection_close(call_conn);
        dbus_connection_unref(call_conn);
        callback(std::unexpected(SystemDialogError::BackendError));
        return;
    }

    std::thread(dispatch_loop, call_conn, std::move(request_path), std::move(callback)).detach();
}

} // namespace MayaFlux::Core

#endif // MAYAFLUX_PLATFORM_LINUX
