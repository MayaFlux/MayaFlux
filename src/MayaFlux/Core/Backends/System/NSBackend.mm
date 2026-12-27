#ifdef MAYAFLUX_PLATFORM_MACOS

#include "NSBackend.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Transitive/Parallel/Dispatch.hpp"

#import <AppKit/AppKit.h>

#include <csignal>

namespace MayaFlux::Core {

namespace {

    constexpr std::array<std::pair<int, SystemMessage>, 6> k_signal_messages { {
        { SIGINT, SystemMessage::QUIT },
        { SIGTERM, SystemMessage::QUIT },
        { SIGHUP, SystemMessage::QUIT },
        { SIGUSR1, SystemMessage::USER1 },
        { SIGUSR2, SystemMessage::USER2 },
        { SIGCONT, SystemMessage::RESUMED },
    } };

    /** @brief For each message, the signal last heard, or 0. Read by pass_on(). */
    std::array<std::atomic<int>, Reflect::enum_count<SystemMessage>()> s_last_heard {};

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
     * @brief Build an NSArray of NSString extension entries from SystemFileFilter list.
     */
    NSArray<NSString*>* build_allowed_types(const std::vector<SystemFileFilter>& filters)
    {
        if (filters.empty()) {
            return nil;
        }

        NSMutableArray<NSString*>* types = [NSMutableArray array];
        for (const auto& f : filters) {
            for (const auto& ext : f.extensions) {
                if (ext != "*") {
                    [types addObject:[NSString stringWithUTF8String:ext.c_str()]];
                }
            }
        }
        return types.count > 0 ? types : nil;
    }

    /**
     * @brief Run NSOpenPanel on the main thread and deliver result via @p callback.
     */
    void run_open_panel(
        FileDialogCallback callback,
        const std::vector<SystemFileFilter>& filters,
        const std::filesystem::path& start_dir)
    {
        if (!NSApp) {
            [NSApplication sharedApplication];
            [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
            [NSApp finishLaunching];
        }
        auto work = [&] {
            NSOpenPanel* panel = [NSOpenPanel openPanel];
            panel.canChooseFiles = YES;
            panel.canChooseDirectories = NO;
            panel.allowsMultipleSelection = NO;

            NSArray<NSString*>* types = build_allowed_types(filters);
            if (types) {
                if (@available(macOS 11.0, *)) {
                    NSMutableArray<UTType*>* ut_types = [NSMutableArray array];
                    for (NSString* ext in types) {
                        UTType* ut = [UTType typeWithFilenameExtension:ext];
                        if (ut) {
                            [ut_types addObject:ut];
                        }
                    }
                    if (ut_types.count > 0) {
                        panel.allowedContentTypes = ut_types;
                    }
                } else {
                    panel.allowedFileTypes = types;
                }
            }

            if (!start_dir.empty()) {
                NSString* dir_str = [NSString stringWithUTF8String:start_dir.c_str()];
                panel.directoryURL = [NSURL fileURLWithPath:dir_str isDirectory:YES];
            }

            NSModalResponse response = [panel runModal];

            if (response != NSModalResponseOK) {
                callback(std::unexpected(SystemDialogError::Cancelled));
                return;
            }

            NSURL* url = panel.URL;
            if (!url) {
                callback(std::unexpected(SystemDialogError::BackendError));
                return;
            }

            callback(std::filesystem::path(url.fileSystemRepresentation));
        };
        if ([NSThread isMainThread]) {
           work();
        } else {
            Parallel::dispatch_main_sync(work);
        }
    }

    /**
     * @brief Run NSSavePanel on the main thread and deliver result via @p callback.
     */
    void run_save_panel(
        FileDialogCallback callback,
        const std::string& suggested_name,
        const std::vector<SystemFileFilter>& filters,
        const std::filesystem::path& start_dir)
    {
        if (!NSApp) {
            [NSApplication sharedApplication];
            [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
            [NSApp finishLaunching];
        }
        auto work = [&] {
            NSSavePanel* panel = [NSSavePanel savePanel];

            NSArray<NSString*>* types = build_allowed_types(filters);
            if (types) {
                if (@available(macOS 11.0, *)) {
                    NSMutableArray<UTType*>* ut_types = [NSMutableArray array];
                    for (NSString* ext in types) {
                        UTType* ut = [UTType typeWithFilenameExtension:ext];
                        if (ut) {
                            [ut_types addObject:ut];
                        }
                    }
                    if (ut_types.count > 0) {
                        panel.allowedContentTypes = ut_types;
                    }
                } else {
                    panel.allowedFileTypes = types;
                }
            }

            if (!suggested_name.empty()) {
                panel.nameFieldStringValue = [NSString stringWithUTF8String:suggested_name.c_str()];
            }

            if (!start_dir.empty()) {
                NSString* dir_str = [NSString stringWithUTF8String:start_dir.c_str()];
                panel.directoryURL = [NSURL fileURLWithPath:dir_str isDirectory:YES];
            }

            NSModalResponse response = [panel runModal];

            if (response != NSModalResponseOK) {
                callback(std::unexpected(SystemDialogError::Cancelled));
                return;
            }

            NSURL* url = panel.URL;
            if (!url) {
                callback(std::unexpected(SystemDialogError::BackendError));
                return;
            }

            callback(std::filesystem::path(url.fileSystemRepresentation));
        };
        if ([NSThread isMainThread]) {
           work();
        } else {
            Parallel::dispatch_main_sync(work);
        }
    }

} // namespace

// =============================================================================
// Lifecycle
// =============================================================================

struct NSBackend::Listener {
    dispatch_queue_t queue { dispatch_queue_create("mayaflux.system", DISPATCH_QUEUE_SERIAL) };
    std::array<dispatch_source_t, k_signal_messages.size()> sources {};
    std::array<struct sigaction, k_signal_messages.size()> previous_actions {};

    Listener() = default;
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    ~Listener()
    {
        for (size_t i = 0; i < k_signal_messages.size(); ++i) {
            if (sources[i]) {
                dispatch_source_cancel(sources[i]);
                sigaction(k_signal_messages[i].first, &previous_actions[i], nullptr);
            }
        }

        dispatch_sync(queue, ^{
        });

        for (auto source : sources) {
            if (source) {
                dispatch_release(source);
            }
        }
        dispatch_release(queue);
    }
};

NSBackend::NSBackend() = default;
NSBackend::NSBackend(NSBackend&& other) noexcept
    : m_listeners(std::move(other.m_listeners))
    , m_initialized(std::exchange(other.m_initialized, false))
    , m_takes_broken_pipe(std::exchange(other.m_takes_broken_pipe, false))
{
}

NSBackend& NSBackend::operator=(NSBackend&& other) noexcept
{
    if (this != &other) {
        shutdown();
        m_listeners = std::move(other.m_listeners);
        m_initialized = std::exchange(other.m_initialized, false);
        m_takes_broken_pipe = std::exchange(other.m_takes_broken_pipe, false);
    }
    return *this;
}

NSBackend::~NSBackend()
{
    m_listeners.clear();
    shutdown();
}

bool NSBackend::watch(SystemMessage message, std::function<void()> on_message)
{
    unwatch(message);

    s_last_heard[static_cast<size_t>(message)].store(0);
    auto listener = std::make_unique<Listener>();

    struct sigaction ignore {};
    sigemptyset(&ignore.sa_mask);
    ignore.sa_handler = SIG_IGN;

    bool heard {};
    for (size_t i = 0; i < k_signal_messages.size(); ++i) {
        const auto [signal_number, carried] = k_signal_messages[i];
        auto& previous = listener->previous_actions[i];
        if (carried != message || sigaction(signal_number, nullptr, &previous) != 0
            || previous.sa_handler == SIG_IGN) {
            continue;
        }

        dispatch_source_t source = dispatch_source_create(
            DISPATCH_SOURCE_TYPE_SIGNAL, signal_number, 0, listener->queue);
        if (!source) {
            continue;
        }

        sigaction(signal_number, &ignore, nullptr);
        const int heard_number = signal_number;
        const SystemMessage carried_message = message;
        dispatch_source_set_event_handler(source, ^{
            s_last_heard[static_cast<size_t>(carried_message)].store(heard_number);
            on_message();
        });
        dispatch_semaphore_t registered = dispatch_semaphore_create(0);
        dispatch_source_set_registration_handler(source, ^{
            dispatch_semaphore_signal(registered);
        });
        dispatch_resume(source);
        dispatch_semaphore_wait(registered, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC));
        dispatch_release(registered);
        listener->sources[i] = source;
        heard = true;
    }

    if (heard) {
        m_listeners[message] = std::move(listener);
    }
    return heard;
}

void NSBackend::unwatch(SystemMessage message)
{
    m_listeners.erase(message);
}

void NSBackend::pass_on(SystemMessage message)
{
    const int heard = s_last_heard[static_cast<size_t>(message)].exchange(0);
    unwatch(message);
    if (heard != 0) {
        ::raise(heard);
    }
}

bool NSBackend::initialize()
{
    if (m_initialized) {
        return true;
    }
    m_takes_broken_pipe = take_broken_pipe();
    m_initialized = true;
    MF_INFO(Journal::Component::Core, Journal::Context::API,
        "NSBackend initialized");
    return true;
}

void NSBackend::shutdown()
{
    if (std::exchange(m_takes_broken_pipe, false)) {
        return_broken_pipe();
    }

    if (!m_initialized) {
        return;
    }
    m_initialized = false;
    MF_INFO(Journal::Component::Core, Journal::Context::API,
        "NSBackend shutdown");
}

// =============================================================================
// Dialog operations
// =============================================================================

void NSBackend::open_file(
    FileDialogCallback callback,
    std::vector<SystemFileFilter> filters,
    std::filesystem::path start_dir)
{
    if (!m_initialized) {
        callback(std::unexpected(SystemDialogError::BackendError));
        return;
    }
    run_open_panel(std::move(callback), filters, start_dir);
}

void NSBackend::save_file(
    FileDialogCallback callback,
    std::string suggested_name,
    std::vector<SystemFileFilter> filters,
    std::filesystem::path start_dir)
{
    if (!m_initialized) {
        callback(std::unexpected(SystemDialogError::BackendError));
        return;
    }
    run_save_panel(std::move(callback), suggested_name, filters, start_dir);
}

} // namespace MayaFlux::Core

#endif // MAYAFLUX_PLATFORM_MACOS
