#pragma once

#include <coroutine>

#include "MayaFlux/Core/ProcessingTokens.hpp"

namespace MayaFlux::Vruta {

class SoundRoutine;
class GraphicsRoutine;
class CrossRoutine;
class FreeRoutine;
class Event;
class NetworkSource;

MAYAFLUX_API void invoke_routine_completion(std::function<void()> callback) noexcept;

/**
 * @struct WorkerId
 * @brief Names one of the threads a FreeRoutine can run on
 *
 * Index 0 is the default worker. TaskScheduler::add_worker() returns the others.
 */
struct WorkerId {
    uint32_t index {};

    friend bool operator==(const WorkerId&, const WorkerId&) = default;
};

/**
 * @struct routine_promise
 * @brief Base coroutine promise type for audio processing tasks
 *
 * This promise_type serves as the base class for all coroutine promises in the
 * MayaFlux engine. It defines the common behavior and interface for
 * coroutines, including lifecycle management, state storage, and execution flags.
 *
 * The promise_type is a crucial component of C++20 coroutines that defines the
 * behavior of SoundRoutine coroutines. It serves as the control interface between
 * the coroutine machinery and the audio engine, managing:
 *
 * In the coroutine model, the promise object is created first when a coroutine
 * function is called. It then creates and returns the SoundRoutine object that
 * the caller receives. The promise remains associated with the coroutine frame
 * throughout its lifetime, while the RoutineType provides the external interface
 * to manipulate the coroutine.
 */
template <typename RoutineType>
struct MAYAFLUX_API routine_promise {

    void on_complete(std::function<void()> callback)
    {
        completion_callback = std::move(callback);
        completion_registered.store(static_cast<bool>(completion_callback));
        if (completion_signaled.load())
            notify_complete();
    }

    void set_should_terminate(bool value) noexcept
    {
        should_terminate.store(value, std::memory_order_release);
        if (value)
            notify_complete();
    }

    void notify_complete() noexcept
    {
        completion_signaled.store(true);
        if (!completion_registered.load() || completion_notified.exchange(true))
            return;

        invoke_routine_completion(std::move(completion_callback));
    }

    struct CompletionAwaiter {
        routine_promise* promise;

        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<>) const noexcept
        {
            promise->notify_complete();
        }
        void await_resume() const noexcept { }
    };

    RoutineType get_return_object()
    {
        return RoutineType(std::coroutine_handle<routine_promise>::from_promise(*this));
    }

    /**
     * @brief Determines whether the coroutine suspends immediately upon creation
     * @return A suspend never awaitable, meaning the coroutine begins execution immediately
     *
     * By returning std::suspend_never, this method indicates that the coroutine
     * should start executing as soon as it's created, rather than waiting for
     * an explicit resume call.
     */
    std::suspend_never initial_suspend() { return {}; }

    /**
     * @brief Determines whether the coroutine suspends before destruction
     * @return A suspend always awaitable, meaning the coroutine suspends before completing
     *
     * By returning std::suspend_always, this method ensures that the coroutine
     * frame isn't destroyed immediately when the coroutine completes. This gives
     * the scheduler a chance to observe the completion and perform cleanup.
     */
    CompletionAwaiter final_suspend() noexcept { return { this }; }

    /**
     * @brief Handles the coroutine's void return
     *
     * This method is called when the coroutine executes a co_return statement
     * without a value, or reaches the end of its function body.
     */
    void return_void() { }

    /**
     * @brief Handles exceptions thrown from within the coroutine
     *
     * This method is called if an unhandled exception escapes from the coroutine.
     * The current implementation terminates the program, as exceptions in audio
     * processing code are generally considered fatal errors.
     */
    void unhandled_exception() { std::terminate(); }

    /**
     * @brief Token indicating how this coroutine should be processed
     */
    const ProcessingToken processing_token { ProcessingToken::ON_DEMAND };

    /**
     * @brief Flag indicating whether the coroutine should be automatically resumed
     *
     * When true, the scheduler will automatically resume the coroutine when
     * the current sample position reaches next_sample. When false, the coroutine
     * must be manually resumed by calling ::try_resume.
     */
    bool auto_resume = true;

    /**
     * @brief Flag indicating whether the coroutine should be terminated
     *
     * When set to true, the scheduler will destroy the coroutine rather than
     * resuming it, even if it hasn't completed naturally. This allows for
     * early termination of long-running coroutines.
     */
    std::atomic<bool> should_terminate { false };

    std::atomic<bool> completion_signaled { false };
    std::atomic<bool> completion_registered { false };
    std::atomic<bool> completion_notified { false };
    std::function<void()> completion_callback;

    /**
     * @brief Dictionary for storing arbitrary state data
     *
     * This map allows the coroutine to store and retrieve named values of any type.
     * It serves multiple purposes:
     * 1. Persistent storage between suspensions
     * 2. Communication channel between the coroutine and external code
     * 3. Parameter storage for configurable behaviors
     *
     * The use of std::any allows for type-safe heterogeneous storage without
     * requiring the promise type to be templated.
     */
    std::unordered_map<std::string, std::any> state;

    /**
     * @brief Flag indicating whether the coroutine should synchronize with the audio clock
     *
     * When true, the coroutine will be scheduled to run in sync with the specificed clock,
     * via tokens ensuring sample-accurate timing. When false, it has to be "proceeded" manually
     */
    const bool sync_to_clock = false;

    /**
     * @brief Amount of delay requested by the coroutine
     *
     * This value is set when the coroutine co_awaits a delay awaiter (e.g., SampleDelay).
     * It indicates how many time units the coroutine wishes to wait before resuming.
     */
    uint64_t delay_amount = 0;

    /**
     * @brief Stores a value in the state dictionary
     * @param key Name of the state value
     * @param value Value to store
     *
     * This method provides a type-safe way to store values of any type in the
     * state dictionary. The value is wrapped in std::any for type erasure.
     */
    template <typename T>
    inline void set_state(const std::string& key, T value)
    {
        state[key] = std::make_any<T>(std::move(value));
    }

    /**
     * @brief Retrieves a value from the state dictionary
     * @param key Name of the state value to retrieve
     * @return Pointer to the stored value, or nullptr if not found or type mismatch
     *
     * This method provides a type-safe way to retrieve values from the state
     * dictionary. It returns a pointer to the stored value if it exists and
     * has the requested type, or nullptr otherwise.
     */
    template <typename T>
    inline T* get_state(const std::string& key)
    {
        auto it = state.find(key);
        if (it != state.end()) {
            try {
                return std::any_cast<T>(&it->second);
            } catch (const std::bad_any_cast&) {
                return nullptr;
            }
        }
        return nullptr;
    }

    void domain_mismatch_error(const std::string& awaiter_name, const std::string& suggestion)
    {
        set_state("domain_error", awaiter_name + ": " + suggestion);
        should_terminate = true;
    }
};

/**
 * @struct audio_promise
 * @brief Coroutine promise type for audio processing tasks with sample-accurate timing
 *
 * The promise_type is a crucial component of C++20 coroutines that defines the
 * behavior of SoundRoutine coroutines. It serves as the control interface between
 * the coroutine machinery and the audio engine, managing:
 *
 * 1. Coroutine lifecycle (creation, suspension, resumption, and destruction)
 * 2. Timing information for sample-accurate scheduling
 * 3. State storage for persistent data between suspensions
 * 4. Control flags for execution behavior
 *
 * In the coroutine model, the promise object is created first when a coroutine
 * function is called. It then creates and returns the SoundRoutine object that
 * the caller receives. The promise remains associated with the coroutine frame
 * throughout its lifetime, while the SoundRoutine provides the external interface
 * to manipulate the coroutine.
 *
 * This separation of concerns allows the audio engine to schedule and manage
 * coroutines efficiently while providing a clean API for audio processing code.
 */
struct MAYAFLUX_API audio_promise : public routine_promise<SoundRoutine> {
    /**
     * @brief Creates the SoundRoutine object returned to the caller
     * @return A new SoundRoutine that wraps this promise
     *
     * This method is called by the compiler-generated code when a coroutine
     * function is invoked. It creates the SoundRoutine object that will be
     * returned to the caller and associates it with this promise.
     */
    SoundRoutine get_return_object();

    ProcessingToken processing_token { ProcessingToken::SAMPLE_ACCURATE };

    bool sync_to_clock = true;

    /**
     * @brief The sample position when this coroutine should next execute
     *
     * This is the core timing mechanism for sample-accurate scheduling.
     * When a coroutine co_awaits a SampleDelay, this value is updated to
     * indicate when the coroutine should be resumed next.
     */
    uint64_t next_sample = 0;

    /**
     * @brief The buffer cycle when this coroutine should next execute
     * Managed by BufferDelay awaiter. Incremented on each co_await BufferDelay{}.
     * Starts at 0, incremented to 1 on first await.
     */
    uint64_t next_buffer_cycle = 0;

    /**
     * @brief The active delay context for this coroutine
     *
     * This value indicates which type of delay (sample, buffer, event)
     * is currently being awaited by the coroutine. It helps the scheduler
     * determine how to manage the coroutine's timing.
     */
    DelayContext active_delay_context = DelayContext::NONE;
};

/**
 * @struct graphics_promise
 * @brief Coroutine promise type for graphics processing tasks with frame-accurate timing
 *
 * graphics_promise is the frame-domain equivalent of audio_promise. It manages the
 * state and lifecycle of GraphicsRoutine coroutines, providing frame-accurate timing
 * and scheduling for visual processing tasks.
 *
 * Key Architectural Notes:
 * - Frame timing is managed by FrameClock (self-driven wall-clock based)
 * - Unlike audio_promise (driven by audio backend callbacks), graphics_promise observes
 *   the FrameClock which ticks independently in the graphics thread loop
 * - The promise doesn't care HOW timing advances, only that it receives tick updates
 * - Mirrors audio_promise architecture but for the visual/frame domain
 *
 * Timing Flow:
 * 1. Graphics thread loop: m_frame_clock->tick() (self-driven)
 * 2. GraphicsSubsystem::process() called
 * 3. Scheduler::process_frame_coroutines_impl() checks routines
 * 4. If current_frame >= next_frame, routine->try_resume(current_frame)
 * 5. Routine updates next_frame based on FrameDelay amount
 */
struct MAYAFLUX_API graphics_promise : public routine_promise<GraphicsRoutine> {
    /**
     * @brief Creates the GraphicsRoutine object returned to the caller
     * @return A new GraphicsRoutine that wraps this promise
     *
     * This method is called by the compiler-generated code when a coroutine
     * function is invoked. It creates the GraphicsRoutine object that will be
     * returned to the caller and associates it with this promise.
     */
    GraphicsRoutine get_return_object();

    /**
     * @brief Processing token indicating frame-accurate scheduling
     */
    ProcessingToken processing_token { ProcessingToken::FRAME_ACCURATE };

    /**
     * @brief Whether this routine should synchronize with FrameClock
     */
    bool sync_to_clock = true;

    /**
     * @brief The frame position when this coroutine should next execute
     *
     * This is the core timing mechanism for frame-accurate scheduling.
     * When a coroutine co_awaits a FrameDelay, this value is updated to
     * indicate when the coroutine should be resumed next.
     *
     * Example:
     * - Current frame: 1000
     * - co_await FrameDelay{5}
     * - next_frame becomes: 1005
     * - Routine resumes when FrameClock reaches frame 1005
     */
    uint64_t next_frame = 0;

    /**
     * @brief The active delay context for this coroutine
     *
     * This value indicates which type of delay (frame, event, etc.)
     * is currently being awaited by the coroutine. It helps the scheduler
     * determine how to manage the coroutine's timing and prevents
     * cross-domain contamination (e.g., audio delays don't affect graphics routines).
     *
     * Valid states for graphics routines:
     * - NONE: No active delay, can resume immediately
     * - FRAME_BASED: Waiting for a specific frame (FrameDelay)
     * - EVENT_BASED: Waiting for a window/input event (EventAwaiter)
     * - AWAIT: Temporary state during GetPromise awaiter
     */
    DelayContext active_delay_context = DelayContext::NONE;

    /**
     * @brief The amount of delay units for incremental delays
     *
     * When using delays that accumulate (like BufferDelay for audio),
     * this stores the increment amount. For graphics, this would be
     * the frame increment for continuous animations.
     *
     * Example:
     * ```cpp
     * auto animation = []() -> GraphicsRoutine {
     *     while (true) {
     *         render_frame();
     *         co_await FrameDelay{1};  // delay_amount = 1
     *     }
     * };
     * ```
     */
    uint64_t delay_amount = 0;
};

/**
 * @struct cross_promise
 * @brief Coroutine promise for routines resumed by more than one clock.
 *
 * A cross routine reports ProcessingToken::MULTI_RATE and lives in the single
 * MULTI_RATE task list, which both the sample-clock pump (audio thread) and the
 * frame-clock pump (graphics thread) scan. When suspended on a single-clock
 * awaiter only the matching thread resumes it. When suspended on MultiRateDelay
 * the context is MULTIPLE: both threads contribute, and the gate uses a
 * compare-exchange on active_delay_context so exactly one thread fires the
 * resume after all required clocks are satisfied.
 *
 * active_delay_context, next_sample, next_frame, sample_satisfied, and
 * frame_satisfied are read by both pumps concurrently with the await_suspend
 * write, so they are atomic. The two delay-amount fields are written only in
 * await_suspend and read only after the gate has claimed exclusivity, so they
 * stay non-atomic.
 */
struct MAYAFLUX_API cross_promise : public routine_promise<CrossRoutine> {
    CrossRoutine get_return_object();

    /**
     * @brief Processing token identifying this coroutine as multi-rate.
     */
    ProcessingToken processing_token { ProcessingToken::MULTI_RATE };

    /**
     * @brief Whether this routine should synchronize with a clock on initialization.
     */
    bool sync_to_clock = true;

    /**
     * @brief Sample position at which the sample-clock pump should next resume this routine.
     *
     * Written by MultiRateDelay::await_suspend via fetch_add and by
     * initialize_state via store. Read concurrently by both pumps.
     */
    std::atomic<uint64_t> next_sample { 0 };

    /**
     * @brief Frame position at which the frame-clock pump should next resume this routine.
     *
     * Written by MultiRateDelay::await_suspend via fetch_add and by
     * initialize_state via store. Read concurrently by both pumps.
     */
    std::atomic<uint64_t> next_frame { 0 };

    /**
     * @brief Active delay context controlling which pump(s) may resume this routine.
     *
     * Valid states for cross routines:
     * - NONE: no suspension active, routine is running or uninitialized.
     * - AWAIT: suspended in GetCrossPromise awaiter during initialization.
     * - MULTIPLE: suspended on MultiRateDelay; one or both clocks are armed.
     *
     * The gate in try_resume_with_context CAS-es MULTIPLE -> NONE to claim
     * the resume exclusively once all required clocks are satisfied.
     */
    std::atomic<DelayContext> active_delay_context { DelayContext::NONE };

    /**
     * @brief Number of samples requested by the current MultiRateDelay suspension.
     *
     * Zero means the sample clock is not required for this suspension.
     * Written only in await_suspend; read only after the gate CAS succeeds.
     */
    uint64_t sample_delay_amount { 0 };

    /**
     * @brief Number of frames requested by the current MultiRateDelay suspension.
     *
     * Zero means the frame clock is not required for this suspension.
     * Written only in await_suspend; read only after the gate CAS succeeds.
     */
    uint64_t frame_delay_amount { 0 };

    /**
     * @brief Set by the sample-clock pump when next_sample has been reached.
     *
     * Cleared before resume() fires so the flag is clean for the next
     * suspension before any concurrent await_suspend can re-arm it.
     */
    std::atomic<bool> sample_satisfied { false };

    /**
     * @brief Set by the frame-clock pump when next_frame has been reached.
     *
     * Cleared before resume() fires so the flag is clean for the next
     * suspension before any concurrent await_suspend can re-arm it.
     */
    std::atomic<bool> frame_satisfied { false };
};

/**
 * @struct conditional_promise
 * @brief Coroutine promise for routines suspended on an arbitrary boolean condition.
 *
 * FreeRoutine coroutines carry no clock. The scheduler's dedicated CONDITIONAL
 * thread evaluates the stored condition on every iteration; when it returns true
 * the handle is resumed. DelayContext stays NONE throughout because no delay is
 * being modelled - the coroutine is simply waiting for a predicate to become
 * satisfied.
 *
 * The condition is written by ConditionAwaiter::await_suspend and read by the
 * scheduler thread. Both accesses are on different threads, so the condition
 * field is protected by the same atomic flag pattern used in BroadcastSource:
 * the awaiter stores condition + handle atomically before setting armed, and
 * the scheduler thread reads only after observing armed == true.
 */
struct MAYAFLUX_API conditional_promise : public routine_promise<FreeRoutine> {
    FreeRoutine get_return_object();

    ProcessingToken processing_token { ProcessingToken::CONDITIONAL };

    /**
     * @brief Condition evaluated by the scheduler thread on each iteration.
     *
     * Written once per suspension by ConditionAwaiter::await_suspend.
     * Read repeatedly by the scheduler thread until it returns true.
     * Null when the coroutine is not suspended on a condition.
     */
    std::function<bool()> condition;

    /**
     * @brief Wall-clock time the coroutine waits for, instead of a condition.
     *
     * Set by SteadyDelay. The scheduler thread sleeps until the earliest one.
     */
    std::optional<std::chrono::steady_clock::time_point> deadline;

    /**
     * @brief The worker thread this coroutine runs on, set by OnWorker.
     */
    WorkerId worker;

    /**
     * @brief Look at the condition only after TaskScheduler::wake_conditional().
     *
     * False polls it every poll interval of the scheduler.
     */
    bool wake_only { false };

    /**
     * @brief True while the coroutine is suspended on a ConditionAwaiter.
     *
     * Set to true in await_suspend, cleared to false before handle.resume().
     * The scheduler thread reads this to distinguish an active suspension
     * from a running or completed coroutine.
     */
    std::atomic<bool> armed { false };
};

/**
 * @struct EventPromise
 * @brief Promise type for event-driven coroutines
 *
 * Unlike time-based promises (SampleClockPromise, FrameClockPromise),
 * EventPromise has no clock. Coroutines suspend/resume based on
 * discrete event signals, not periodic ticks.
 */
struct MAYAFLUX_API event_promise : public routine_promise<Event> {
    Event get_return_object();

    ProcessingToken processing_token { ProcessingToken::EVENT_DRIVEN };

    DelayContext active_delay_context { DelayContext::EVENT_BASED };

    /** @brief Run the handler until it suspends or ends. It stays whole until then, whatever happens to its Event. */
    void step()
    {
        ++holders;
        std::coroutine_handle<event_promise>::from_promise(*this).resume();
        let_go();
    }

    /** @brief Give up one hold on the coroutine. The last one destroys it. */
    void let_go()
    {
        if (--holders == 0) {
            std::coroutine_handle<event_promise>::from_promise(*this).destroy();
        }
    }

    /** @brief The Event, and the step being run. */
    uint32_t holders { 1 };

    /**
     * @brief Transfer ownership of a NetworkSource to this coroutine frame.
     * @param source Source to keep alive for the coroutine's lifetime.
     */
    void own(std::shared_ptr<Vruta::NetworkSource> source)
    {
        owned_sources.push_back(std::move(source));
    }

    /**
     * @brief Coroutine-owned NetworkSource instances.
     *
     * Sources deposited here via GetEventPromise live for exactly the
     * lifetime of the coroutine frame. Populated through co_await
     * GetEventPromise{ source } at coroutine startup.
     */
    std::vector<std::shared_ptr<Vruta::NetworkSource>> owned_sources;
};

}
