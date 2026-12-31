#include "Session.hpp"

#include "Lila/Commentator.hpp"
#include "Lila/Lila.hpp"

#include "MayaFlux/Transitive/Memory/Persist.hpp"
#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"
#include "MayaFlux/Transitive/Platform/Acquisition.hpp"

#ifdef MAYAFLUX_PLATFORM_WINDOWS
#include "MayaFlux/Transitive/Parallel/Dispatch.hpp"
#endif

namespace MayaFlux::Host {

namespace {

    constexpr size_t k_stage_count = 4;

    struct State {
        std::shared_ptr<Lila::Lila> instance;
        std::optional<Lila::Address> address;
        bool starting {};
        uint32_t generation {};
        std::array<std::vector<std::string>, k_stage_count> staged;
        std::set<std::string> libraries;
    };

    enum class Outcome : uint8_t {
        Staged,
        Duplicate,
        Running,
        Starting
    };

    Memory::SnapshotCell<State> g_state;

    struct ObserverEntry {
        ObserverId id;
        std::shared_ptr<const EvalObserver> observer;
    };

    Memory::SnapshotCell<std::vector<ObserverEntry>> g_observers;
    std::atomic<ObserverId> g_next_observer { 1 };

    void dispatch_eval(void*, const Lila::EvalReport& report)
    {
        const auto observers = g_observers.read();
        if (!observers) {
            return;
        }
        for (const auto& entry : *observers) {
            (*entry.observer)(report);
        }
    }

    std::unexpected<Failure> refuse(std::string message, std::vector<std::filesystem::path> tried = {})
    {
        return std::unexpected(Failure { .message = std::move(message), .tried = std::move(tried) });
    }

    size_t index_of(detail::Stage stage)
    {
        return static_cast<size_t>(stage);
    }

    std::string where_text(const std::optional<Lila::Address>& address)
    {
        if (!address) {
            return "nowhere";
        }
        if (const auto* tcp = std::get_if<Lila::TcpAddress>(&*address)) {
            return tcp->host + ":" + std::to_string(tcp->port);
        }
        return "socket " + std::get<Lila::UnixAddress>(*address).path.value_or(std::filesystem::path {}).string();
    }

    /**
     * @brief Hold a stopped interpreter for the rest of the process.
     *
     * The persistent store can hold objects whose destructors are JIT code, so
     * that code must stay loaded as long as they are. The list is never destroyed.
     */
    void retire(std::shared_ptr<Lila::Lila> instance)
    {
        static auto* s_retired = new Memory::SnapshotCell<std::vector<std::shared_ptr<Lila::Lila>>>();
        s_retired->update([&instance](auto& retired) { retired.push_back(instance); });
    }

    std::shared_ptr<Lila::Lila> running_instance()
    {
        auto view = g_state.read();
        return view ? view->instance : nullptr;
    }

    bool library_known(const std::string& path)
    {
        auto view = g_state.read();
        return view && view->libraries.contains(path);
    }

    Result<void> run_eval(Lila::Lila& lila, const std::string& code)
    {
        if (auto evaluated = lila.eval(code); !evaluated) {
            return refuse(std::string(evaluated.error()));
        }
        return {};
    }

    /**
     * @brief Whether the headers the interpreter loaded and the MayaFluxArena that is loaded agree on the arena layout.
     *
     * Live code compiles the arena's inline helpers from the installed headers, so headers and library from different builds
     * would read and write the directory differently. The interpreter evaluates the header side, so Lila need not know the arena.
     */
    Result<void> verify_arena_layout(Lila::Lila& lila)
    {
        if (const auto declared = lila.eval(R"(extern "C" unsigned long long host_header_arena_layout() { return MayaFlux::internal::live_arena_layout(); })"); !declared) {
            return refuse("the interpreter's headers do not declare the live arena layout, so they are missing or older than the loaded MayaFluxArena: " + std::string(declared.error()));
        }

        const auto header_layout = reinterpret_cast<unsigned long long (*)()>(lila.get_symbol_address("host_header_arena_layout"));
        if (!header_layout) {
            return refuse("cannot find the layout function the interpreter just defined for the headers");
        }

        if (header_layout() != MayaFlux::internal::live_arena_loaded_layout()) {
            return refuse("the live arena layout of the loaded MayaFluxArena differs from the one the interpreter's headers declare, so they are from different builds");
        }
        return {};
    }

    Result<void> run_load(Lila::Lila& lila, const std::string& path)
    {
        if (auto loaded = lila.load_library(path); !loaded) {
            return refuse(std::string(loaded.error()), { path });
        }
        return {};
    }

    Result<void> apply_now(Lila::Lila& lila, detail::Stage stage, const std::string& value)
    {
        if (stage == detail::Stage::Eval) {
            return run_eval(lila, value);
        }

        if (stage == detail::Stage::Library) {
            if (library_known(value)) {
                return {};
            }
            auto loaded = run_load(lila, value);
            if (loaded) {
                g_state.update([&value](State& state) { state.libraries.insert(value); });
            }
            return loaded;
        }

        return refuse("takes effect only before start_session: " + value);
    }

}

namespace detail {

    Result<void> apply_or_stage(Stage stage, std::string value)
    {
        for (;;) {
            Outcome outcome = Outcome::Staged;

            g_state.update([&](State& state) {
                if (state.instance) {
                    outcome = Outcome::Running;
                    return false;
                }
                if (state.starting) {
                    outcome = Outcome::Starting;
                    return false;
                }
                if (stage == Stage::Library && !state.libraries.insert(value).second) {
                    outcome = Outcome::Duplicate;
                    return false;
                }
                state.staged[index_of(stage)].push_back(value);
                outcome = Outcome::Staged;
                return true;
            });

            if (outcome == Outcome::Staged || outcome == Outcome::Duplicate) {
                return {};
            }
            if (outcome == Outcome::Starting) {
                return refuse("session is starting");
            }

            if (auto instance = running_instance()) {
                return apply_now(*instance, stage, value);
            }
        }
    }

    Failure to_failure(const Platform::AcquireFailure& failure)
    {
        using Reason = Platform::AcquireFailure::Reason;

        std::string message;
        switch (failure.reason) {
        case Reason::EmptyRequest:
            message = "empty request";
            break;
        case Reason::InvalidName:
            message = "invalid name";
            break;
        case Reason::Missing:
            message = "not found";
            break;
        case Reason::NotDirectory:
            message = "not a directory";
            break;
        case Reason::NotRegularFile:
            message = "not a regular file";
            break;
        case Reason::MarkerMissing:
            message = "marker file missing";
            break;
        case Reason::TooLong:
            message = "path too long";
            break;
        case Reason::Unsafe:
            message = "unsafe location";
            break;
        case Reason::NotSocket:
            message = "not a socket";
            break;
        case Reason::InUse:
            message = "already in use";
            break;
        case Reason::StaleNotRemoved:
            message = "stale entry could not be removed";
            break;
        }
        if (!failure.request.empty()) {
            message += ": " + failure.request;
        }
        return Failure { .message = std::move(message), .tried = failure.tried };
    }

}

Result<void> start_session(const Lila::Address& where)
{
    enum class Refusal : uint8_t {
        None,
        Running,
        Starting
    };

    Refusal refusal = Refusal::None;
    std::optional<Lila::Address> running;
    std::array<std::vector<std::string>, k_stage_count> staged;

    g_state.update([&](State& state) {
        if (state.instance) {
            refusal = Refusal::Running;
            running = state.address;
            return false;
        }
        if (state.starting) {
            refusal = Refusal::Starting;
            return false;
        }
        refusal = Refusal::None;
        staged = std::exchange(state.staged, {});
        state.starting = true;
        return true;
    });

    if (refusal == Refusal::Running) {
        return refuse("session already running on " + where_text(running));
    }
    if (refusal == Refusal::Starting) {
        return refuse("session is starting");
    }

    auto instance = std::make_shared<Lila::Lila>();

    for (const auto& path : staged[index_of(detail::Stage::IncludePath)]) {
        instance->add_include_path(path);
    }
    for (const auto& flag : staged[index_of(detail::Stage::CompileFlag)]) {
        instance->add_compile_flag(flag);
    }

    uint32_t generation = 0;

    const auto abandon = [&instance, &generation](Failure failure) -> Result<void> {
        instance->stop_listening();
        if (generation != 0) {
            MayaFlux::live_arena_retire(generation);
        }
        g_state.update([](State& state) {
            state.starting = false;
            state.libraries.clear();
        });
        return std::unexpected(std::move(failure));
    };

    if (const auto ready = instance->initialize(true); !ready) {
        return abandon(Failure { .message = "initialization failed: " + std::string(ready.error()), .tried = {} });
    }

    if (auto agreed = verify_arena_layout(*instance); !agreed) {
        return abandon(std::move(agreed.error()));
    }
    instance->add_eval_observer(&dispatch_eval, nullptr);

    generation = MayaFlux::live_arena_begin();
    if (generation == 0) {
        LILA_WARN(Lila::Emitter::SYSTEM,
            "start_session: no arena generation could be opened, so what this session exposes is not retired when it stops");
    }

    for (const auto& library : staged[index_of(detail::Stage::Library)]) {
        if (auto loaded = run_load(*instance, library); !loaded) {
            return abandon(std::move(loaded.error()));
        }
    }
    for (const auto& code : staged[index_of(detail::Stage::Eval)]) {
        if (auto evaluated = run_eval(*instance, code); !evaluated) {
            return abandon(std::move(evaluated.error()));
        }
    }

    if (const auto listening = instance->listen(where); !listening) {
        return abandon(Failure { .message = "listen failed: " + std::string(listening.error()), .tried = {} });
    }

    const auto* resolved = instance->address();
    const std::optional<Lila::Address> bound = resolved ? std::optional<Lila::Address>(*resolved) : std::nullopt;
    g_state.update([&](State& state) {
        state.instance = instance;
        state.address = bound;
        state.generation = generation;
        state.starting = false;
    });

    LILA_INFO(Lila::Emitter::SYSTEM, "start_session: running on " + where_text(bound));
    return {};
}

void stop_session(bool clear_persistent_store)
{
    std::shared_ptr<Lila::Lila> instance;
    std::optional<Lila::Address> stopped;
    uint32_t generation = 0;

    g_state.update([&](State& state) {
        if (!state.instance) {
            instance.reset();
            return false;
        }
        instance = std::move(state.instance);
        stopped = std::exchange(state.address, std::nullopt);
        generation = std::exchange(state.generation, 0);
        state.libraries.clear();
        return true;
    });

    if (!instance) {
        return;
    }

    LILA_INFO(Lila::Emitter::SYSTEM,
        "stop_session: stopping on " + where_text(stopped));

    instance->stop_listening();

    if (clear_persistent_store) {
        if (generation != 0) {
            MayaFlux::live_arena_retire(generation);
        }
        MayaFlux::internal::cleanup_persistent_store();
        LILA_DEBUG(Lila::Emitter::SYSTEM, "stop_session: cleared persistent store");
        instance->finalize();
        instance.reset();
    } else {
        retire(std::move(instance));
    }
}

bool session_active()
{
    auto view = g_state.read();
    return view && view->instance;
}

std::optional<Lila::Address> session_address()
{
    auto view = g_state.read();
    return view && view->instance ? view->address : std::nullopt;
}

Result<void> eval(const std::string& code)
{
    return detail::apply_or_stage(detail::Stage::Eval, code);
}

ObserverId on_eval(EvalObserver observer)
{
    const ObserverId id = g_next_observer.fetch_add(1);
    const auto held = std::make_shared<const EvalObserver>(std::move(observer));
    g_observers.update([&](std::vector<ObserverEntry>& entries) {
        entries.push_back({ .id = id, .observer = held });
    });
    return id;
}

void remove_eval_observer(ObserverId id)
{
    g_observers.update([id](std::vector<ObserverEntry>& entries) {
        return std::erase_if(entries, [id](const ObserverEntry& entry) { return entry.id == id; }) > 0;
    });
}

Result<void> eval_file(const std::filesystem::path& path)
{
    auto located = Platform::acquire_library(Platform::LibraryFromPath { .path = path });
    if (!located) {
        return std::unexpected(detail::to_failure(located.error()));
    }

    const std::string file = located->path.generic_string();
    if (file.find_first_of("\"\r\n") != std::string::npos) {
        return refuse("path cannot be included: " + file);
    }

    if (const auto instance = running_instance()) {
        if (auto evaluated = instance->eval_file(file); !evaluated) {
            return refuse(std::string(evaluated.error()));
        }
        return {};
    }
    return eval("#include \"" + file + "\"");
}

Result<void*> symbol_address(const std::string& name)
{
    auto instance = running_instance();
    if (!instance) {
        return refuse("no active session");
    }

    void* address = instance->get_symbol_address(name);
    if (!address) {
        return refuse("symbol not found: " + name);
    }
    return address;
}

} // namespace MayaFlux::Host
