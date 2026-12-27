#ifdef MAYAFLUX_PLATFORM_MACOS

#include "NSBackend.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Transitive/Parallel/Dispatch.hpp"

#import <AppKit/AppKit.h>

#include <csignal>
#include <unistd.h>

namespace {

dispatch_queue_t terminate_queue()
{
    static dispatch_queue_t queue = dispatch_queue_create("mayaflux.terminate", DISPATCH_QUEUE_SERIAL);
    return queue;
}

/** @brief Who hears a termination request. Touched only on terminate_queue(). */
std::function<void()> s_on_terminate;
const void* s_terminate_owner { nullptr };

}

/**
 * @brief Answers Cmd-Q, Dock quit and logout where the program has no delegate
 *        of its own. With a listener the request is cancelled and reported, so
 *        that the engine can end before the process does.
 */
@interface MFTerminationDelegate : NSObject <NSApplicationDelegate>
@end

@implementation MFTerminationDelegate
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)sender
{
    __block BOOL heard = NO;
    dispatch_sync(terminate_queue(), ^{
        if (s_on_terminate) {
            heard = YES;
            s_on_terminate();
        }
    });
    return heard ? NSTerminateCancel : NSTerminateNow;
}
@end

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

    /** @brief Whether a termination request has been heard. Read by pass_on(). */
    std::atomic<bool> s_terminate_heard { false };

    /**
     * @brief Give the application the delegate that answers termination and,
     *        where it has no menu, one whose Quit item makes Cmd-Q do anything.
     *        What the program already set is left alone.
     */
    void install_termination_hooks()
    {
        static MFTerminationDelegate* const delegate = [[MFTerminationDelegate alloc] init];

        auto install = ^{
            @autoreleasepool {
                NSApplication* app = [NSApplication sharedApplication];
                if (!app.delegate) {
                    app.delegate = delegate;
                }
                if (!app.mainMenu) {
                    NSMenu* bar = [[[NSMenu alloc] init] autorelease];
                    NSMenuItem* entry = [[[NSMenuItem alloc] init] autorelease];
                    NSMenu* menu = [[[NSMenu alloc] init] autorelease];
                    [menu addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
                    entry.submenu = menu;
                    [bar addItem:entry];
                    app.mainMenu = bar;
                }
            }
        };

        if ([NSThread isMainThread]) {
            install();
        } else {
            dispatch_async(dispatch_get_main_queue(), install);
        }
    }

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
        FilesDialogCallback callback,
        const std::vector<SystemFileFilter>& filters,
        const std::filesystem::path& start_dir,
        bool directories,
        bool multiple)
    {
        [NSApplication sharedApplication];
        if (NSApp.activationPolicy == NSApplicationActivationPolicyProhibited) {
            [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
            [NSApp finishLaunching];
        }
        auto work = [&] {
            NSOpenPanel* panel = [NSOpenPanel openPanel];
            panel.canChooseFiles = !directories;
            panel.canChooseDirectories = directories;
            panel.allowsMultipleSelection = multiple;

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

            std::vector<std::filesystem::path> chosen;
            for (NSURL* url in panel.URLs) {
                chosen.emplace_back(url.fileSystemRepresentation);
            }

            if (chosen.empty()) {
                callback(std::unexpected(SystemDialogError::BackendError));
                return;
            }

            callback(std::move(chosen));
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
        [NSApplication sharedApplication];
        if (NSApp.activationPolicy == NSApplicationActivationPolicyProhibited) {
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
    bool owns_termination {};

    Listener() = default;
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    ~Listener()
    {
        if (owns_termination) {
            dispatch_sync(terminate_queue(), ^{
                if (s_terminate_owner == this) {
                    s_on_terminate = nullptr;
                    s_terminate_owner = nullptr;
                }
            });
        }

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

struct NSBackend::Awake {
    id<NSObject> activity;

    explicit Awake(id<NSObject> held)
        : activity([held retain])
    {
    }

    Awake(const Awake&) = delete;
    Awake& operator=(const Awake&) = delete;

    ~Awake()
    {
        [[NSProcessInfo processInfo] endActivity:activity];
        [activity release];
    }
};

NSBackend::NSBackend() = default;
NSBackend::NSBackend(NSBackend&& other) noexcept
    : m_listeners(std::move(other.m_listeners))
    , m_awake(std::move(other.m_awake))
    , m_initialized(std::exchange(other.m_initialized, false))
    , m_takes_broken_pipe(std::exchange(other.m_takes_broken_pipe, false))
{
}

NSBackend& NSBackend::operator=(NSBackend&& other) noexcept
{
    if (this != &other) {
        shutdown();
        m_listeners = std::move(other.m_listeners);
        m_awake = std::move(other.m_awake);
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

    if (message == SystemMessage::QUIT) {
        const void* owner = listener.get();
        __block bool claimed = false;

        dispatch_sync(terminate_queue(), ^{
            if (s_terminate_owner) {
                return;
            }
            s_terminate_heard.store(false);
            s_terminate_owner = owner;
            s_on_terminate = [on_message] {
                s_terminate_heard.store(true);
                on_message();
            };
            claimed = true;
        });

        if (claimed) {
            listener->owns_termination = true;
            install_termination_hooks();
            heard = true;
        }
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
    const bool terminating = message == SystemMessage::QUIT && s_terminate_heard.exchange(false);
    unwatch(message);

    if (terminating) {
        dispatch_async(dispatch_get_main_queue(), ^{
            [NSApp terminate:nil];
        });
    } else if (heard != 0) {
        ::kill(::getpid(), heard);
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
    m_awake.reset();
    m_initialized = false;
    MF_INFO(Journal::Component::Core, Journal::Context::API,
        "NSBackend shutdown");
}

// =============================================================================
// Staying awake
// =============================================================================

bool NSBackend::keep_awake(const std::string& reason)
{
    if (!m_initialized) {
        return false;
    }
    if (m_awake) {
        return true;
    }

    @autoreleasepool {
        id<NSObject> activity = [[NSProcessInfo processInfo]
            beginActivityWithOptions:NSActivityUserInitiated | NSActivityIdleDisplaySleepDisabled
                              reason:[NSString stringWithUTF8String:reason.c_str()]];
        if (activity) {
            m_awake = std::make_unique<Awake>(activity);
        }
    }
    return m_awake != nullptr;
}

void NSBackend::allow_sleep()
{
    m_awake.reset();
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
    run_open_panel(first_of(std::move(callback)), filters, start_dir, false, false);
}

void NSBackend::open_files(
    FilesDialogCallback callback,
    std::vector<SystemFileFilter> filters,
    std::filesystem::path start_dir)
{
    if (!m_initialized) {
        callback(std::unexpected(SystemDialogError::BackendError));
        return;
    }
    run_open_panel(std::move(callback), filters, start_dir, false, true);
}

void NSBackend::open_folder(
    FileDialogCallback callback,
    std::filesystem::path start_dir)
{
    if (!m_initialized) {
        callback(std::unexpected(SystemDialogError::BackendError));
        return;
    }
    run_open_panel(first_of(std::move(callback)), {}, start_dir, true, false);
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
