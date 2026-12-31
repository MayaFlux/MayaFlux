#include "Wiring.hpp"

#include "Fabric.hpp"

#include "MayaFlux/Core/Backends/Windowing/Window.hpp"

#include "MayaFlux/Kriya/Awaiters/ConditionAwaiter.hpp"
#include "MayaFlux/Kriya/Awaiters/GetPromise.hpp"
#include "MayaFlux/Kriya/Chain.hpp"
#include "MayaFlux/Kriya/InputEvents.hpp"
#include "MayaFlux/Kriya/NetworkEvents.hpp"
#include "MayaFlux/Kriya/Tasks.hpp"

#include "MayaFlux/Kriya/Timers.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Nexus/Principals/Locus.hpp"
#include "MayaFlux/Vruta/EventManager.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

namespace MayaFlux::Nexus {

// =============================================================================
// Scheduling modifiers
// =============================================================================

Wiring& Wiring::every(double interval_seconds, Vruta::ProcessingToken token)
{
    m_interval = interval_seconds;
    m_metro_token = token;
    return *this;
}

Wiring& Wiring::every(Vruta::ProcessingToken token)
{
    return every(0.0, token);
}

Wiring& Wiring::for_duration(double seconds, Vruta::ProcessingToken token)
{
    m_duration = seconds;
    m_duration_token = token;
    return *this;
}

Wiring& Wiring::on(std::shared_ptr<Core::Window> window, IO::ModifiedKey key)
{
    m_triggers.emplace_back(KeyTrigger { .window = std::move(window), .key = key });
    return *this;
}

Wiring& Wiring::on(std::shared_ptr<Core::Window> window, IO::ModifiedKey key, bool held,
    std::function<void()> on_release)
{
    m_triggers.emplace_back(KeyTrigger {
        .window = std::move(window),
        .key = key,
        .on_release = on_release ? std::optional<std::function<void()>>(std::move(on_release)) : std::nullopt,
        .held = held
    });
    return *this;
}

Wiring& Wiring::on(std::shared_ptr<Core::Window> window, IO::MouseButtons button)
{
    m_triggers.emplace_back(MouseTrigger { .window = std::move(window), .button = button });
    return *this;
}

Wiring& Wiring::on(std::shared_ptr<Core::Window> window, IO::MouseButtons button, bool held, std::function<void(double, double)> on_release)
{
    m_triggers.emplace_back(MouseTrigger {
        .window = std::move(window),
        .button = button,
        .on_release = on_release ? std::optional<std::function<void(double, double)>>(std::move(on_release)) : std::nullopt,
        .held = held
    });

    return *this;
}

Wiring& Wiring::on(std::shared_ptr<Core::Window> window, IO::MouseButtons button,
    std::function<void(double, double)> on_release)
{
    m_triggers.emplace_back(MouseTrigger {
        .window = std::move(window),
        .button = button,
        .on_release = std::move(on_release)
    });
    return *this;
}

Wiring& Wiring::on(std::shared_ptr<Core::Window> window, IO::ModifiedKey key, bool held,
    Reflect::FunctionCall release_call, std::function<void()> on_release)
{
    on(std::move(window), key, held, std::move(on_release));
    std::get<KeyTrigger>(m_triggers.back()).release_call = std::move(release_call);
    return *this;
}

Wiring& Wiring::on(std::shared_ptr<Core::Window> window, IO::MouseButtons button, bool held,
    Reflect::FunctionCall release_call, std::function<void(double, double)> on_release)
{
    on(std::move(window), button, held, std::move(on_release));
    std::get<MouseTrigger>(m_triggers.back()).release_call = std::move(release_call);
    return *this;
}

Wiring& Wiring::on(std::shared_ptr<Vruta::NetworkSource> source)
{
    m_triggers.emplace_back(NetworkTrigger { .source = std::move(source) });
    return *this;
}

Wiring& Wiring::on(std::shared_ptr<Vruta::NetworkSource> source,
    std::function<bool(const Core::NetworkMessage&)> accept)
{
    m_triggers.emplace_back(NetworkTrigger { .source = std::move(source), .accept = std::move(accept) });
    return *this;
}

Wiring& Wiring::on(std::shared_ptr<Core::Window> window, Core::WindowEventType type)
{
    return window_filter(std::move(window), Vruta::WindowEventFilter { type });
}

Wiring& Wiring::window_filter(std::shared_ptr<Core::Window> window, Vruta::WindowEventFilter filter)
{
    m_triggers.emplace_back(WindowEventTrigger { .window = std::move(window), .filter = std::move(filter) });
    return *this;
}

Wiring& Wiring::on_scroll(std::shared_ptr<Core::Window> window,
    std::function<void(double, double)> fn)
{
    m_triggers.emplace_back(ScrollTrigger { .window = std::move(window), .fn = std::move(fn) });
    return *this;
}

Wiring& Wiring::on_scroll(std::shared_ptr<Core::Window> window,
    Reflect::FunctionCall call, std::function<void(double, double)> fn)
{
    m_triggers.emplace_back(ScrollTrigger { .window = std::move(window), .fn = std::move(fn), .call = std::move(call) });
    return *this;
}

Wiring& Wiring::when(std::function<bool()> condition, Vruta::ProcessingToken token)
{
    return when(Reflect::FunctionCall {}, std::move(condition), token);
}

Wiring& Wiring::when(Reflect::FunctionCall call, std::function<bool()> condition, Vruta::ProcessingToken token)
{
    if (!condition) {
        MF_ERROR(Journal::Component::Nexus, Journal::Context::Init,
            "Wiring::when ignored: the condition is empty");
        return *this;
    }
    m_triggers.emplace_back(ConditionTrigger { .condition = std::move(condition), .token = token, .call = std::move(call) });
    return *this;
}

Wiring& Wiring::move_to(const glm::vec3& pos, double delay_seconds)
{
    m_move_steps.push_back({ .position = pos, .delay_seconds = delay_seconds });
    return *this;
}

Wiring& Wiring::place_from(PlacementFn fn)
{
    m_position_call = {};
    m_placement_fn = std::move(fn);
    return *this;
}

Wiring& Wiring::place_from(std::string fn_name, PlacementFn fn)
{
    place_from(std::move(fn));
    m_position_call = { std::move(fn_name), {} };
    return *this;
}

Wiring& Wiring::place_from(Reflect::FunctionCall call, PlacementFn fn)
{
    place_from(std::move(fn));
    m_position_call = std::move(call);
    return *this;
}

Wiring& Wiring::position_from(PositionFn fn)
{
    if (!fn) {
        return place_from(PlacementFn {});
    }
    return place_from([fn = std::move(fn)] { return PlacementControls { .position = fn() }; });
}

Wiring& Wiring::on_complete(std::function<void()> fn)
{
    m_complete_call = {};
    m_on_complete = std::move(fn);
    return *this;
}

Wiring& Wiring::on_complete(Reflect::FunctionCall call, std::function<void()> fn)
{
    on_complete(std::move(fn));
    m_complete_call = std::move(call);
    return *this;
}

Wiring& Wiring::on_detach(std::function<void()> fn)
{
    m_detach_call = {};
    m_on_detach = std::move(fn);
    return *this;
}

Wiring& Wiring::on_detach(Reflect::FunctionCall call, std::function<void()> fn)
{
    on_detach(std::move(fn));
    m_detach_call = std::move(call);
    return *this;
}

Wiring& Wiring::times(size_t count)
{
    m_times = count;
    return *this;
}

Wiring& Wiring::use(SoundFactory factory)
{
    m_factory_call = {};
    m_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(GraphicsFactory factory)
{
    m_factory_call = {};
    m_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(CrossFactory factory)
{
    m_factory_call = {};
    m_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(FreeFactory factory)
{
    m_factory_call = {};
    m_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(Script script, Vruta::ProcessingToken token)
{
    return use(Reflect::FunctionCall {}, std::move(script), token);
}

Wiring& Wiring::use(std::string fn_name, Script script, Vruta::ProcessingToken token)
{
    return use(Reflect::FunctionCall { std::move(fn_name), {} }, std::move(script), token);
}

Wiring& Wiring::use(Reflect::FunctionCall call, Script script, Vruta::ProcessingToken token)
{
    if (!script) {
        MF_ERROR(Journal::Component::Nexus, Journal::Context::Init,
            "Wiring::use ignored: the script is empty");
        return *this;
    }
    m_factory_call = std::move(call);
    m_factory = std::move(script);
    m_script_token = token;
    m_has_scheduling = true;
    return *this;
}

Wiring& Wiring::on_worker(Vruta::WorkerId worker)
{
    m_worker = worker;
    return *this;
}

Wiring& Wiring::use(EventFactory factory)
{
    m_factory_call = {};
    m_event_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::position_from(std::string fn_name, PositionFn fn)
{
    position_from(std::move(fn));
    m_position_call = { std::move(fn_name), {} };
    return *this;
}

Wiring& Wiring::position_from(Reflect::FunctionCall call, PositionFn fn)
{
    position_from(std::move(fn));
    m_position_call = std::move(call);
    return *this;
}

Wiring& Wiring::use(std::string fn_name, SoundFactory factory)
{
    m_factory_call = { std::move(fn_name), {} };
    m_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(Reflect::FunctionCall call, SoundFactory factory)
{
    m_factory_call = std::move(call);
    m_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(std::string fn_name, GraphicsFactory factory)
{
    m_factory_call = { std::move(fn_name), {} };
    m_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(Reflect::FunctionCall call, GraphicsFactory factory)
{
    m_factory_call = std::move(call);
    m_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(std::string fn_name, CrossFactory factory)
{
    m_factory_call = { std::move(fn_name), {} };
    m_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(Reflect::FunctionCall call, CrossFactory factory)
{
    m_factory_call = std::move(call);
    m_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(std::string fn_name, FreeFactory factory)
{
    m_factory_call = { std::move(fn_name), {} };
    m_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(Reflect::FunctionCall call, FreeFactory factory)
{
    m_factory_call = std::move(call);
    m_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(std::string fn_name, EventFactory factory)
{
    m_factory_call = { std::move(fn_name), {} };
    m_event_factory = std::move(factory);
    return *this;
}

Wiring& Wiring::use(Reflect::FunctionCall call, EventFactory factory)
{
    m_factory_call = std::move(call);
    m_event_factory = std::move(factory);
    return *this;
}

// =============================================================================
// Immediate bind
// =============================================================================

Wiring& Wiring::bind()
{
    m_bind_attach_call = {};
    m_bind_self = true;
    m_bind_attach = [this]() { m_fabric.fire(m_entity_id); };
    return *this;
}

Wiring& Wiring::bind(std::function<void()> fn)
{
    m_bind_self = false;
    m_bind_attach_call = {};
    m_bind_attach = std::move(fn);
    return *this;
}

Wiring& Wiring::bind(std::function<void()> attach, std::function<void()> detach)
{
    m_bind_self = false;
    m_bind_attach_call = {};
    m_bind_detach_call = {};
    m_bind_attach = std::move(attach);
    m_bind_detach = std::move(detach);
    return *this;
}

Wiring& Wiring::bind(std::string fn_name, std::function<void()> fn)
{
    m_bind_attach_call = { std::move(fn_name), {} };
    m_bind_attach = std::move(fn);
    return *this;
}

Wiring& Wiring::bind(Reflect::FunctionCall call, std::function<void()> fn)
{
    m_bind_attach_call = std::move(call);
    m_bind_attach = std::move(fn);
    return *this;
}

Wiring& Wiring::bind(
    std::string attach_name, std::function<void()> attach,
    std::string detach_name, std::function<void()> detach)
{
    m_bind_attach_call = { std::move(attach_name), {} };
    m_bind_attach = std::move(attach);
    m_bind_detach_call = { std::move(detach_name), {} };
    m_bind_detach = std::move(detach);
    return *this;
}

Wiring& Wiring::bind(
    Reflect::FunctionCall attach_call, std::function<void()> attach,
    Reflect::FunctionCall detach_call, std::function<void()> detach)
{
    m_bind_attach_call = std::move(attach_call);
    m_bind_attach = std::move(attach);
    m_bind_detach_call = std::move(detach_call);
    m_bind_detach = std::move(detach);
    return *this;
}

Wiring& Wiring::configure(Reflect::FunctionCall call, const std::function<void(Wiring&)>& apply)
{
    const size_t triggers = m_triggers.size();
    const size_t steps = m_move_steps.size();
    m_trail.run(*this, std::move(call), apply);
    for (size_t i = triggers; i < m_triggers.size(); ++i) {
        m_configured_triggers.push_back(i);
    }
    for (size_t i = steps; i < m_move_steps.size(); ++i) {
        m_configured_steps.push_back(i);
    }
    return *this;
}

// =============================================================================
// make_name
// =============================================================================

std::string Wiring::make_name(const char* prefix) const
{
    return std::string(prefix) + "_" + std::to_string(m_entity_id) + "_" + std::to_string(m_fabric.m_scheduler->get_next_task_id());
}

namespace {

    /**
     * The routine or event a factory makes, with the factory kept until it is gone: a
     * coroutine lambda reads its captures from the lambda, not from its own frame.
     */
    template <typename Factory, typename... Args>
    auto make_holding(const Factory& factory, Args&... args)
    {
        using Made = std::invoke_result_t<const Factory&, Args&...>;
        const auto kept = std::make_shared<const Factory>(factory);
        return std::shared_ptr<Made>(new Made((*kept)(args...)), [kept](Made* made) { delete made; });
    }

    /**
     * Completion handler for a routine or event the caller made. It reports a
     * termination request as well as a natural end, and only the latter counts.
     */
    template <typename Handler>
    std::function<void()> finish_unless_stopped(
        const std::shared_ptr<Handler>& handler,
        const std::shared_ptr<WiringEnding>& ending)
    {
        return [running = std::weak_ptr<Handler>(handler), ending] {
            const auto live = running.lock();
            if (live && !live->get_should_terminate()) {
                ending->finish();
            }
        };
    }

    /** Stops a routine at once, from inside itself too, and has its scheduler let it go. */
    void stop_task(const std::weak_ptr<Vruta::TaskScheduler>& scheduler,
        const std::weak_ptr<Vruta::Routine>& routine, const std::string& name)
    {
        if (const auto live = routine.lock()) {
            live->set_should_terminate(true);
        }
        if (const auto live = scheduler.lock()) {
            live->cancel_task(name);
        }
    }

    /** Looks at a condition trigger on a worker, as often as the scheduler polls and whenever it is woken. */
    Vruta::FreeRoutine check_on_worker(std::function<void()> check, Vruta::WorkerId worker)
    {
        auto& promise = co_await Kriya::OnWorker { worker };
        co_await Kriya::ConditionAwaiter { [&check, &promise] {
            check();
            return promise.should_terminate.load();
        } };
    }

    /** How often a wiring may still fire, shared by triggers that may fire on several threads. */
    struct FireLimit {
        explicit FireLimit(size_t times)
            : remaining(times)
            , limited(times > 1)
        {
        }

        std::atomic<size_t> remaining;
        bool limited;
        std::function<void()> stop;

        [[nodiscard]] bool spent() const { return limited && remaining == 0; }

        /** Runs one firing if any is left, and stops the wiring after the last. */
        template <typename Fn>
        void run(Fn&& firing)
        {
            size_t left = remaining.load();
            do {
                if (limited && left == 0) {
                    return;
                }
            } while (limited && !remaining.compare_exchange_weak(left, left - 1));

            std::forward<Fn>(firing)();
            if (limited && left == 1 && stop) {
                stop();
            }
        }
    };
}

// =============================================================================
// Terminal
// =============================================================================

void Wiring::finalise()
{
    const auto found = m_fabric.m_registrations.find(m_entity_id);
    if (found == m_fabric.m_registrations.end()) {
        return;
    }
    const auto keep = m_fabric.weak_from_this().lock();
    const auto held = found->second;
    const auto scheduler_ptr = m_fabric.m_scheduler;
    const auto ev_manager_ptr = m_fabric.m_event_manager;
    auto& scheduler = *scheduler_ptr;
    auto& ev_manager = *ev_manager_ptr;
    const uint32_t id = m_entity_id;
    auto& reg = *held;

    bool has_any_path = !std::holds_alternative<std::monostate>(m_factory)
        || m_event_factory.has_value()
        || m_bind_attach.has_value()
        || !m_move_steps.empty()
        || !m_triggers.empty()
        || m_interval.has_value();

    reg.commit_driven = !has_any_path;
    reg.placement = m_placement_fn;

    const auto ending = std::make_shared<WiringEnding>();
    ending->complete = m_on_complete;
    if (m_bind_detach.has_value() || m_on_detach) {
        ending->detach = [bound = m_bind_detach.value_or(nullptr), then = m_on_detach] {
            if (bound) {
                bound();
            }
            if (then) {
                then();
            }
        };
    }
    reg.ending = ending;
    const bool watched = ending->complete || ending->detach;

    /* Every callback handed out: inert once withdrawn, counted while it runs. */
    const auto guarded = [&fab = m_fabric, owner = m_fabric.weak_from_this(), owned = keep != nullptr, ending, watching = std::weak_ptr(held)](auto fn) {
        return [&fab, owner, owned, ending, watching, fn = std::move(fn)](auto&&... args) {
            auto kept = owner.lock();
            if (ending->withdrawn || (owned && !kept)) {
                return;
            }
            const auto live = watching.lock();
            if (!live) {
                return;
            }
            const Fabric::Visit visit(fab, live);
            kept.reset();
            fn(std::forward<decltype(args)>(args)...);
        };
    };

    // ------------------------------------------------------------------
    // Register named callables before any early return.
    // ------------------------------------------------------------------
    std::visit([&](const auto& ptr) {
        using T = std::decay_t<decltype(*ptr)>;
        if constexpr (std::is_same_v<T, Emitter>) {
            if (!ptr->fn_name().empty() && ptr->fn_call().second.empty()) {
                m_fabric.m_influence_fns.try_emplace(
                    ptr->fn_name(), std::make_shared<Emitter::InfluenceFn>(ptr->fn()));
            }
        } else if constexpr (std::is_same_v<T, Sensor>) {
            if (!ptr->fn_name().empty() && ptr->fn_call().second.empty()) {
                m_fabric.m_perception_fns.try_emplace(
                    ptr->fn_name(), std::make_shared<Sensor::PerceptionFn>(ptr->fn()));
            }
        } else if constexpr (std::is_same_v<T, Agent>) {
            if (!ptr->influence_fn_name().empty() && ptr->influence_fn_call().second.empty()) {
                m_fabric.m_influence_fns.try_emplace(
                    ptr->influence_fn_name(), std::make_shared<Emitter::InfluenceFn>(ptr->influence_fn()));
            }
            if (!ptr->perception_fn_name().empty() && ptr->perception_fn_call().second.empty()) {
                m_fabric.m_perception_fns.try_emplace(
                    ptr->perception_fn_name(), std::make_shared<Sensor::PerceptionFn>(ptr->perception_fn()));
            }
            if (const auto presence = std::dynamic_pointer_cast<Presence>(ptr);
                presence && !presence->radiate_fn_name().empty() && presence->radiate_fn_call().second.empty()
                && presence->radiate_fn()) {
                m_fabric.m_radiate_fns.try_emplace(
                    presence->radiate_fn_name(), std::make_shared<Presence::RadiateFn>(presence->radiate_fn()));
            }
        }
    },
        reg.member);

    const auto clock_of = [this](Vruta::ProcessingToken token) {
        return m_worker ? Vruta::ProcessingToken::CONDITIONAL : token;
    };
    const Vruta::WorkerId worker = m_worker.value_or(Vruta::WorkerId {});

    // ------------------------------------------------------------------
    // Script path
    // ------------------------------------------------------------------
    if (std::holds_alternative<Script>(m_factory)) {
        const auto name = make_name("nexus_script");
        const auto token = clock_of(m_script_token);
        const std::shared_ptr<Vruta::TaskScheduler> runs_in(std::shared_ptr<void> {}, scheduler_ptr.get());
        const auto chain = std::make_shared<Kriya::EventChain>(runs_in, name, token);
        const auto limit = std::make_shared<FireLimit>(m_times);
        chain->on_worker(worker);

        const std::function<void()> fire = guarded([&fab = m_fabric, limit, watching = std::weak_ptr(held)]() {
            if (const auto live = watching.lock()) {
                limit->run([&] { fab.place_and_fire(live, std::nullopt, nullptr); });
            }
        });

        const auto halt = [runs_in, name, token, worker, weak_chain = std::weak_ptr(chain)] {
            const auto running = weak_chain.lock();
            if (!running || !running->routine()) {
                return;
            }
            running->routine()->set_should_terminate(true);
            runs_in->cancel_task(name);
            Kriya::EventChain lanes(runs_in, "", token);
            lanes.on_worker(worker).then([running] { running->cancel(); }).start();
        };
        limit->stop = [halt, ending] {
            halt();
            ending->finish();
        };

        const auto script = std::get<Script>(m_factory);
        script(*chain, fire);
        chain->on_complete([weak_chain = std::weak_ptr(chain), ending] {
            const auto ended = weak_chain.lock();
            if (ended && !ended->routine()->get_should_terminate()) {
                ending->finish();
            }
        });

        reg.wiring.emplace(std::move(*this));
        if (ending->withdrawn) {
            return;
        }
        if (chain->event_count() == 0) {
            MF_WARN(Journal::Component::Nexus, Journal::Context::Init,
                "Entity {} was given a script without steps", id);
            return;
        }
        reg.stop_script = [chain, halt] { halt(); };
        chain->start();
        return;
    }

    // ------------------------------------------------------------------
    // Routine factory path
    // ------------------------------------------------------------------
    if (!std::holds_alternative<std::monostate>(m_factory)) {
        auto name = make_name("nexus_task");
        reg.task_names.push_back(name);
        std::visit([&](auto& factory) {
            using F = std::decay_t<decltype(factory)>;
            if constexpr (!std::is_same_v<F, std::monostate> && !std::is_same_v<F, Script>) {
                const auto routine = make_holding(factory);
                if (ending->withdrawn) {
                    return;
                }
                if (watched) {
                    routine->on_complete(finish_unless_stopped(routine, ending));
                }
                scheduler.add_task(routine, { .name = name });
            }
        },
            m_factory);
        reg.wiring.emplace(std::move(*this));
        return;
    }

    // ------------------------------------------------------------------
    // Event factory path
    // ------------------------------------------------------------------
    if (m_event_factory.has_value()) {
        auto name = make_name("nexus_event");
        reg.foreign_events = true;
        const auto event = make_holding(*m_event_factory, scheduler);
        if (!ending->withdrawn) {
            if (watched) {
                event->on_complete(finish_unless_stopped(event, ending));
            }
            reg.event_names.push_back(name);
            ev_manager.add_event(event, name);
        }
        reg.wiring.emplace(std::move(*this));
        return;
    }

    // ------------------------------------------------------------------
    // Immediate bind path
    // ------------------------------------------------------------------
    if (m_bind_attach.has_value()) {
        {
            const Fabric::Visit visit(m_fabric, held);
            (*m_bind_attach)();
        }

        if (m_duration.has_value() && watched && !ending->withdrawn) {
            reg.duration = std::make_shared<Kriya::Timer>(scheduler_ptr, m_duration_token);
            reg.duration->schedule(*m_duration, [ending]() {
                ending->finish();
            });
        }
        reg.wiring.emplace(std::move(*this));
        return;
    }

    // ------------------------------------------------------------------
    // Choreographed position path
    // ------------------------------------------------------------------
    if (!m_move_steps.empty()) {
        auto name = make_name("nexus_chain");
        reg.chain_name = name;

        Kriya::EventChain chain(
            scheduler_ptr, name, clock_of(m_metro_token));
        chain.on_worker(worker);
        const auto steps_left = std::make_shared<size_t>(m_move_steps.size() * std::max<size_t>(m_times, 1));
        for (auto& step : m_move_steps) {
            glm::vec3 pos = step.position;
            chain.then(guarded([&fab = m_fabric, pos, id, ending, steps_left, watching = std::weak_ptr(held)]() {
                if (const auto live = watching.lock()) {
                    std::visit([&pos](const auto& ptr) {
                        ptr->set(PlacementControls { .position = pos });
                    },
                        live->member);
                }
                fab.fire(id);
                if (*steps_left > 0 && --*steps_left == 0) {
                    ending->finish();
                }
            }),
                step.delay_seconds);
        }
        if (m_times > 1) {
            chain.times(m_times);
        }
        chain.start();
        reg.wiring.emplace(std::move(*this));
        return;
    }

    // ------------------------------------------------------------------
    // Trigger path
    // ------------------------------------------------------------------
    if (!m_triggers.empty()) {
        const auto limit = std::make_shared<FireLimit>(m_times);
        const auto stoppable = std::make_shared<std::vector<std::string>>();
        const auto checks = std::make_shared<std::vector<std::pair<std::weak_ptr<Vruta::Routine>, std::string>>>();
        std::vector<std::pair<std::shared_ptr<Vruta::Routine>, std::string>> waiting;
        limit->stop = [ev_manager_ptr, stoppable, checks, weak_scheduler = std::weak_ptr(scheduler_ptr), ending]() {
            for (const auto& [check, name] : *checks) {
                stop_task(weak_scheduler, check, name);
            }
            for (const auto& name : *stoppable) {
                if (const auto event = ev_manager_ptr->get_event(name)) {
                    event->set_should_terminate(true);
                }
            }
            ending->finish();
        };

        using FireAt = std::function<void(std::optional<glm::vec2>, const Core::WindowEvent*)>;
        const FireAt fire_at = guarded([&fab = m_fabric, limit, watching = std::weak_ptr(held)](std::optional<glm::vec2> cursor, const Core::WindowEvent* input) {
            if (const auto live = watching.lock()) {
                limit->run([&] { fab.place_and_fire(live, cursor, input); });
            }
        });

        const auto add = [&](Vruta::Event event, const char* prefix, bool counted) {
            if (ending->withdrawn) {
                return;
            }
            auto name = make_name(prefix);
            reg.event_names.push_back(name);
            if (counted) {
                stoppable->push_back(name);
            }
            ev_manager.add_event(std::make_shared<Vruta::Event>(std::move(event)), name);
        };

        for (auto& trigger : m_triggers) {
            std::visit([&](auto& trig) {
                using T = std::decay_t<decltype(trig)>;

                if constexpr (std::is_same_v<T, KeyTrigger>) {
                    Vruta::WindowEventFilter filter { trig.key };
                    if (!trig.held) {
                        filter.event_type = Core::WindowEventType::KEY_PRESSED;
                    }
                    add(Kriya::window_event(trig.window, filter,
                            [fire_at, held = trig.held](const Core::WindowEvent& event) {
                                if (held && event.type == Core::WindowEventType::KEY_RELEASED) {
                                    return;
                                }
                                fire_at(std::nullopt, &event);
                            }),
                        "nexus_event", true);
                    if (trig.on_release) {
                        add(Kriya::key_released(trig.window, trig.key.key, guarded(*trig.on_release)),
                            "nexus_event_release", false);
                    }

                } else if constexpr (std::is_same_v<T, MouseTrigger>) {
                    Vruta::WindowEventFilter filter;
                    if (trig.held) {
                        filter.event_type = Core::WindowEventType::MOUSE_MOTION;
                    } else {
                        filter.event_type = Core::WindowEventType::MOUSE_BUTTON_PRESSED;
                        filter.button = trig.button;
                    }
                    add(Kriya::window_event(trig.window, filter,
                            [fire_at, window = trig.window, button = trig.button, held = trig.held](const Core::WindowEvent& event) {
                                auto& source = window->get_event_source();
                                if (!held) {
                                    const auto [x, y] = source.get_mouse_position();
                                    fire_at(glm::vec2(x, y), &event);
                                    return;
                                }
                                if (!source.is_mouse_pressed(static_cast<int>(button))) {
                                    return;
                                }
                                if (const auto* pos = std::get_if<Core::WindowEvent::MousePosData>(&event.data)) {
                                    fire_at(glm::vec2(pos->x, pos->y), &event);
                                }
                            }),
                        "nexus_event", true);
                    if (trig.on_release) {
                        add(Kriya::mouse_released(trig.window, trig.button, guarded(*trig.on_release)),
                            "nexus_event_release", false);
                    }

                } else if constexpr (std::is_same_v<T, ScrollTrigger>) {
                    add(Kriya::mouse_scrolled(trig.window,
                            guarded([limit, fn = trig.fn](double x, double y) {
                                limit->run([&] { fn(x, y); });
                            })),
                        "nexus_scroll", true);

                } else if constexpr (std::is_same_v<T, NetworkTrigger>) {
                    reg.foreign_events = reg.foreign_events || trig.accept;
                    add(Kriya::message_received(trig.source,
                            guarded([fire_at, limit, accept = trig.accept](const Core::NetworkMessage& message) {
                                if (!limit->spent() && (!accept || accept(message))) {
                                    fire_at(std::nullopt, nullptr);
                                }
                            })),
                        "nexus_event", true);

                } else if constexpr (std::is_same_v<T, BroadcastTrigger>) {
                    reg.foreign_events = reg.foreign_events || trig.receives;
                    add(trig.listen([fire_at] { fire_at(std::nullopt, nullptr); }),
                        "nexus_event", true);

                } else if constexpr (std::is_same_v<T, WindowEventTrigger>) {
                    add(Kriya::window_event(trig.window, trig.filter,
                            [fire_at](const Core::WindowEvent& event) {
                                std::optional<glm::vec2> cursor;
                                if (const auto* pos = std::get_if<Core::WindowEvent::MousePosData>(&event.data)) {
                                    cursor = glm::vec2(pos->x, pos->y);
                                }
                                fire_at(cursor, &event);
                            }),
                        "nexus_event", true);

                } else if constexpr (std::is_same_v<T, ConditionTrigger>) {
                    const auto look = guarded([fire_at, limit, condition = trig.condition, held_before = std::make_shared<bool>(false)] {
                            if (limit->spent()) {
                                return;
                            }
                            const bool holds = condition();
                            if (!std::exchange(*held_before, holds) && holds) {
                                fire_at(std::nullopt, nullptr);
                            }
                        });
                    const auto token = clock_of(trig.token);
                    std::shared_ptr<Vruta::Routine> check = token == Vruta::ProcessingToken::CONDITIONAL
                        ? std::make_shared<Vruta::FreeRoutine>(check_on_worker(look, worker))
                        : Kriya::each_cycle(look, token);
                    if (check) {
                        const auto name = make_name("nexus_condition");
                        checks->emplace_back(check, name);
                        waiting.emplace_back(std::move(check), name);
                    }
                }
            },
                trigger);
        }

        for (const auto& [check, name] : waiting) {
            reg.task_names.push_back(name);
        }
        reg.wiring.emplace(std::move(*this));

        for (const auto& [check, name] : waiting) {
            if (!ending->withdrawn) {
                scheduler.add_task(check, { .name = name });
            }
        }
        return;
    }

    // ------------------------------------------------------------------
    // Metro path
    // ------------------------------------------------------------------
    if (m_interval.has_value()) {
        const auto token = clock_of(m_metro_token);
        if (token == Vruta::ProcessingToken::SAMPLE_ACCURATE) {
            const bool drives_graphics = std::visit([](const auto& ptr) {
                using T = std::decay_t<decltype(*ptr)>;
                if constexpr (std::is_same_v<T, Emitter>) {
                    return !ptr->render_sinks().empty();
                } else if constexpr (std::is_same_v<T, Agent>) {
                    return !ptr->render_sinks().empty() || std::dynamic_pointer_cast<Locus>(ptr) != nullptr;
                } else {
                    return false;
                }
            },
                reg.member);
            if (drives_graphics) {
                MF_WARN(Journal::Component::Nexus, Journal::Context::Init,
                    "Entity {} renders or navigates but every() runs on the audio token; "
                    "pass Vruta::ProcessingToken::FRAME_ACCURATE to run it on the graphics clock",
                    m_entity_id);
            }
        }

        auto name = make_name("nexus_metro");
        reg.task_names.push_back(name);
        const auto limit = std::make_shared<FireLimit>(m_times);

        const auto cycle = guarded([&fab = m_fabric, limit, watching = std::weak_ptr(held)]() {
            if (const auto live = watching.lock()) {
                limit->run([&] { fab.place_and_fire(live, std::nullopt, nullptr); });
            }
        });

        auto routine = *m_interval > 0.0
            ? Kriya::metro(*m_interval, cycle, token, worker)
            : Kriya::each_cycle(cycle, token, worker);

        if (!routine) {
            reg.task_names.clear();
            reg.wiring.emplace(std::move(*this));
            return;
        }

        limit->stop = [running = std::weak_ptr<Vruta::Routine>(routine), name, weak_scheduler = std::weak_ptr(scheduler_ptr), ending]() {
            stop_task(weak_scheduler, running, name);
            ending->finish();
        };
        scheduler.add_task(routine, { .name = name });

        if (m_duration.has_value()) {
            reg.duration = std::make_shared<Kriya::Timer>(scheduler_ptr, m_duration_token);
            reg.duration->schedule(*m_duration, [name, weak_scheduler = std::weak_ptr(scheduler_ptr), ending]() {
                if (const auto live = weak_scheduler.lock()) {
                    live->cancel_task(name);
                }
                ending->finish();
            });
        }
    }

    reg.wiring.emplace(std::move(*this));
}

// =============================================================================
// Cancel
// =============================================================================

void Wiring::cancel()
{
    const auto found = m_fabric.m_registrations.find(m_entity_id);
    if (found == m_fabric.m_registrations.end()) {
        return;
    }
    const auto keep = m_fabric.weak_from_this().lock();
    const auto reg = found->second;
    const auto ending = reg->ending;

    reg->placement = nullptr;
    reg->commit_driven = false;
    m_fabric.withdraw(*reg);

    if (ending) {
        ending->release();
    }
}

} // namespace MayaFlux::Nexus
