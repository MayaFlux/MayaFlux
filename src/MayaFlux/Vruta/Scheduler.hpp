#pragma once

#include "Clock.hpp"
#include "Routine.hpp"
#include "TaskConfig.hpp"

#include "MayaFlux/Transitive/Memory/PendingQueue.hpp"
#include "MayaFlux/Transitive/Memory/SnapshotMap.hpp"
#include "MayaFlux/Transitive/Parallel/Notifier.hpp"

namespace MayaFlux::Vruta {

struct TaskEntry {
    std::shared_ptr<Routine> routine;
    std::string name;
    std::shared_ptr<void> subject; ///< What the task runs for, see TaskConfig::subject

    TaskEntry() = default;

    TaskEntry(const std::shared_ptr<Routine>& r, std::string n, std::shared_ptr<void> s = nullptr)
        : routine(r)
        , name(std::move(n))
        , subject(std::move(s))
        , m_held(subject ? std::make_shared<Held>(routine, subject) : nullptr)
    {
    }

    /** @brief The routine, sharing ownership of the subject, for a pass to run it from. */
    [[nodiscard]] std::shared_ptr<Routine> running() const
    {
        return m_held ? std::shared_ptr<Routine>(m_held, routine.get()) : routine;
    }

private:
    friend class TaskScheduler;

    using Held = std::pair<std::shared_ptr<Routine>, std::shared_ptr<void>>;

    std::shared_ptr<Held> m_held;
};

/** @typedef token_processing_func_t
 *  @brief Function type for processing tasks in a specific token domain
 *
 *  This function type defines the signature for custom processing functions
 *  that can be registered to handle tasks in a specific processing domain.
 *  The function receives a vector of routines and the number of processing
 *  units (samples, frames, etc.) to advance.
 */
using token_processing_func_t = std::function<void(const std::vector<std::shared_ptr<Routine>>&, uint64_t)>;

/**
 * @class TaskScheduler
 * @brief Token-based multimodal task scheduling system for unified coroutine processing
 *
 * TaskScheduler serves as the central orchestrator for coroutine scheduling in the MayaFlux engine,
 * implementing a token-based architecture that enables seamless integration of different processing
 * domains while maintaining proven audio scheduling patterns. This design enables true digital-first,
 * data-driven multimedia task scheduling where audio, visual, and custom coroutines can coexist
 * in a unified scheduling system.
 *
 * **Core Architecture:**
 * - **Token-Based Scheduling**: Each processing domain (SAMPLE_ACCURATE, FRAME_ACCURATE, etc.)
 *   has its own dedicated scheduling characteristics and clock synchronization
 * - **Domain-Specific Clocks**: Audio uses SampleClock, video will use FrameClock, etc.
 *   Each domain maintains its own timing reference for precise scheduling
 * - **Proven Processing Patterns**: Maintains the existing successful audio scheduling flow
 *   while extending it to other domains through token-based routing
 * - **Cross-Modal Coordination**: Enables coordination between domains for synchronized effects
 *
 * The scheduler creates appropriate clocks and task lists based on processing tokens,
 * ensuring optimal performance for each domain while enabling cross-domain synchronization.
 */
class MAYAFLUX_API TaskScheduler {
public:
    /**
     * @brief Constructs a TaskScheduler with the specified sample rate
     * @param sample_rate The number of samples per second (default: 48000)
     *
     * Creates a new TaskScheduler with an internal SampleClock initialized
     * to the given sample rate. The sample rate determines the relationship
     * between sample counts and real-time durations for all scheduled tasks.
     */
    TaskScheduler(uint32_t default_sample_rate = 48000, uint32_t default_frame_rate = 60);

    /** @brief Joins the workers. May run on one of them, when a subject released there held the scheduler. */
    ~TaskScheduler();

    TaskScheduler(const TaskScheduler&) = delete;
    TaskScheduler& operator=(const TaskScheduler&) = delete;
    TaskScheduler(TaskScheduler&&) = delete;
    TaskScheduler& operator=(TaskScheduler&&) = delete;

    /**
     * @brief Add a routine to the scheduler based on its processing token
     * @param routine Routine to add (SoundRoutine, GraphicsRoutine, or ComplexRoutine)
     * @param config Its name, whether to initialize it now, and what it runs for
     *
     * The routine's processing token determines which domain it belongs to and
     * which clock it synchronizes with. Automatically dispatches to the appropriate
     * token-specific task list and clock synchronization.
     *
     * A subject is held while its task is listed or running, and released on the default
     * worker thread. One that holds this scheduler keeps it until terminate_all_tasks().
     */
    void add_task(const std::shared_ptr<Routine>& routine, TaskConfig config = {});

    /** @deprecated Pass the name and the flag in a TaskConfig. */
    [[deprecated("use add_task(routine, { .name = ... })")]]
    void add_task(const std::shared_ptr<Routine>& routine, const std::string& name, bool initialize = false)
    {
        add_task(routine, TaskConfig { .name = name, .initialize = initialize, .subject = nullptr });
    }

    /**
     * @brief Get a named task
     * @param name Task name
     * @return Shared pointer to routine or nullptr
     */
    std::shared_ptr<Routine> get_task(const std::string& name) const;

    /**
     * @brief Cancels and removes a task from the scheduler
     * @param routine Shared pointer to the task to cancel
     * @return True if the task was found and cancelled, false otherwise
     *
     * This method removes a task from the scheduler, preventing it from
     * executing further. It's used to stop tasks that are no longer needed
     * or to clean up before shutting down the engine.
     */
    bool cancel_task(const std::shared_ptr<Routine>& routine);

    /**
     * @brief Cancel a task by name
     * @param name Task name to cancel
     * @return True if found and cancelled
     */
    bool cancel_task(const std::string& name);

    /**
     * @brief Cancel every task that runs for an object
     * @param subject The object given as TaskConfig::subject, or any pointer that shares its ownership
     * @return True if the request was queued, false for an empty pointer or a full queue
     */
    bool cancel_subject(const std::weak_ptr<void>& subject);

    /**
     * @brief Restart a named task
     * @param name Task name to restart
     * @return True if found and restarted
     */
    bool restart_task(const std::string& name);

    /**
     * @brief Get all tasks for a specific processing domain
     * @param token Processing domain
     * @return Vector of tasks in the domain
     */
    std::vector<std::shared_ptr<Routine>> get_tasks_for_token(ProcessingToken token) const;

    /**
     * @brief Process all tasks for a specific processing domain
     * @param token Processing domain to advance
     * @param processing_units Number of units to process (samples/frames/etc.)
     *
     * Advances the appropriate clock and processes all tasks that are ready
     * to execute in the specified domain. This is the main entry point for
     * backend-specific processing loops.
     */
    void process_token(ProcessingToken token, uint64_t processing_units = 1);

    /**
     * @brief Process all active domains
     *
     * Processes all domains that have active tasks, advancing each domain's
     * clock by its default processing unit size. Useful for unified processing
     * in applications that need to advance all domains simultaneously.
     */
    void process_all_tokens();

    /**
     * @brief Register a custom processor for a specific token domain
     * @param token Processing domain to handle
     * @param processor Function that receives tasks and processing units for custom scheduling
     *
     * Allows registering domain-specific scheduling algorithms. For example,
     * a graphics backend might register a processor that batches frame-accurate
     * tasks for optimal GPU utilization.
     */
    void register_token_processor(ProcessingToken token, token_processing_func_t processor);

    /**
     * @brief Register an externally-owned clock as the authoritative source for a token domain.
     *
     * Replaces any clock ensure_domain created for this token. The caller retains
     * shared ownership; the scheduler reads position and rate from it but does not
     * tick it. Intended for subsystems that self-drive their own clock (e.g.
     * GraphicsSubsystem and its FrameClock).
     *
     * @param token  Processing domain whose clock is being replaced.
     * @param clock  Externally-owned clock instance.
     */
    void register_clock(ProcessingToken token, std::shared_ptr<IClock> clock);

    /**
     * @brief Convert seconds to processing units for a specific domain
     * @param seconds Time in seconds
     * @param token Processing domain (default: audio)
     * @return Number of processing units (samples/frames/etc.)
     */
    uint64_t seconds_to_units(double seconds, ProcessingToken token = ProcessingToken::SAMPLE_ACCURATE) const;

    /**
     * @brief Get current processing units for a domain
     * @param token Processing domain
     * @return Current position in the domain's timeline
     */
    uint64_t current_units(ProcessingToken token = ProcessingToken::SAMPLE_ACCURATE) const;

    /**
     * @brief Get processing rate for a domain
     * @param token Processing domain
     * @return Processing rate (sample rate, frame rate, etc.)
     */
    unsigned int get_rate(ProcessingToken token = ProcessingToken::SAMPLE_ACCURATE) const;

    /**
     * @brief Converts a time in seconds to a number of samples
     * @param seconds Time duration in seconds
     * @return Equivalent number of samples at the current sample rate
     *
     * Convenience method that uses the audio domain's sample rate for conversion.
     * For domain-specific conversions, use seconds_to_units() with the appropriate token.
     */
    uint64_t seconds_to_samples(double seconds) const;

    /**
     * @brief Get the audio domain's SampleClock (legacy interface)
     * @return Reference to the audio domain's SampleClock
     *
     * Provides backward compatibility for code that expects direct SampleClock access.
     * New code should use get_clock() or get_typed_clock<SampleClock>().
     */
    inline const SampleClock& get_sample_clock() const
    {
        return get_typed_clock<SampleClock>(ProcessingToken::SAMPLE_ACCURATE);
    }

    /**
     * @brief Gets the primary clock (audio domain for legacy compatibility)
     * @return Const reference to the audio domain's SampleClock
     *
     * Legacy method - returns the audio clock for backward compatibility.
     * New multimodal code should use get_clock(token) for specific domains.
     */
    const SampleClock& get_clock() const { return m_clock; }

    /**
     * @brief Get the clock for a specific processing domain
     * @param token Processing domain
     * @return Reference to the domain's clock, or audio clock if token not found
     */
    const IClock& get_clock(ProcessingToken token = ProcessingToken::SAMPLE_ACCURATE) const;

    /**
     * @brief Get a typed clock for a specific processing domain
     * @tparam ClockType Type of clock to retrieve (e.g., SampleClock, FrameClock)
     * @param token Processing domain
     * @return Const reference to the typed clock
     *
     * This method allows retrieving a specific type of clock for the given
     * processing domain, ensuring type safety and correct clock usage.
     */
    template <typename ClockType>
    const ClockType& get_typed_clock(ProcessingToken token = ProcessingToken::SAMPLE_ACCURATE) const
    {
        return dynamic_cast<const ClockType&>(get_clock(token));
    }

    /**
     * @brief Update parameters of a named task
     * @tparam Args Parameter types
     * @param name Task name
     * @param args New parameters
     * @return True if task found and updated
     */
    template <typename... Args>
    bool update_task_params(const std::string& name, Args&&... args)
    {
        auto it = find_task_by_name(name);
        if (it != m_tasks.end() && it->routine && it->routine->is_active()) {
            it->routine->update_params(std::forward<Args>(args)...);
            return true;
        }
        return false;
    }

    /**
     * @brief Get task state value by name and key
     * @tparam T State value type
     * @param name Task name
     * @param state_key State key
     * @return Pointer to value or nullptr
     */
    template <typename T>
    T* get_task_state(const std::string& name, const std::string& state_key) const
    {
        auto it = find_task_by_name(name);
        if (it != m_tasks.end() && it->routine && it->routine->is_active()) {
            return it->routine->get_state<T>(state_key);
        }
        return nullptr;
    }

    /**
     * @brief Create value accessor function for named task
     * @tparam T Value type
     * @param name Task name
     * @param state_key State key
     * @return Function returning current value
     */
    template <typename T>
    std::function<T()> create_value_accessor(const std::string& name, const std::string& state_key) const
    {
        return [this, name, state_key]() -> T {
            if (auto value = get_task_state<T>(name, state_key)) {
                return *value;
            }
            return T {};
        };
    }

    /**
     * @brief Generates a unique task ID for new tasks
     * @return A unique task ID
     */
    uint64_t get_next_task_id() const;

    /**
     * @brief Check if a processing domain has any active tasks
     * @param token Processing domain to check
     * @return True if domain has active tasks
     */
    bool has_active_tasks(ProcessingToken token) const;

    /**
     * @brief Get all task names for debugging/inspection
     * @return Vector of all task names
     */
    std::vector<std::string> get_task_names() const;

    /**
     * @brief Get task names for a specific processing domain.
     * @param token Processing domain to filter by.
     * @return Vector of task names active in that domain.
     */
    std::vector<std::string> get_task_names(ProcessingToken token) const;

    /**
     * @brief Get all tasks for inspection/debugging
     * @return Vector of all TaskEntry objects
     */
    [[nodiscard]] const std::vector<TaskEntry>& get_all_tasks();

    /**
     * @brief Every task added that has not ended or been told to, on every clock and worker, in no order
     *
     * Has a task from the moment it is added, where the other lists have it once its thread
     * has taken it up. May be called from any thread.
     */
    [[nodiscard]] std::vector<std::shared_ptr<Routine>> get_added_tasks() const;

    /**
     * @brief Pause all active tasks
     */
    void pause_all_tasks();

    /**
     * @brief Resume all previously paused tasks
     */
    void resume_all_tasks();

    /**
     * @brief Ask the conditional thread to look at its tasks now
     *
     * For a ConditionAwaiter built with wake_only: call it after
     * changing what the condition reads. Lock-free and safe from any thread.
     */
    void wake_conditional() noexcept;

    /** @brief Wake one worker only. */
    void wake_conditional(WorkerId worker) noexcept;

    /**
     * @brief Add a worker thread for FreeRoutines
     * @param name Name of the worker, for diagnostics
     * @return Handle to pass to OnWorker; the default worker when the limit of workers is reached
     *
     * The thread starts when the first routine is added to the worker, and sleeps
     * while it has nothing to run. Workers do not share tasks, so a routine that
     * works for a long time delays only the others on its own worker. Not for
     * real-time threads: it takes a lock.
     */
    [[nodiscard]] WorkerId add_worker(const std::string& name);

    /** @brief Most workers a scheduler holds, the default one included. */
    static constexpr uint32_t max_workers = 16;

    /**
     * @brief How often the conditional thread looks at a ConditionAwaiter that polls
     * @param interval Time between looks, at least one microsecond; the default is one millisecond
     *
     * Applies while a polling condition is waiting. With nothing waiting the
     * thread sleeps until woken, and a SteadyDelay sleeps until its deadline.
     */
    void set_conditional_poll_interval(std::chrono::microseconds interval) noexcept;

    [[nodiscard]] std::chrono::microseconds conditional_poll_interval() const noexcept;

    /**
     * @brief Terminate and clear all tasks
     *
     * Submissions made while this runs, including from completion callbacks,
     * are rejected. Must not be called from the conditional worker thread or
     * from a callback fired during a queue drain; such calls are ignored. New
     * tasks are accepted again once this returns, or if any step throws.
     */
    void terminate_all_tasks();

    /** @brief Get the task cleanup threshold
     *
     * This value determines how many processing units must pass before
     * the scheduler cleans up completed tasks.
     */
    inline uint32_t get_cleanup_threshold() const { return m_cleanup_threshold; }

    /** @brief Set the task cleanup threshold
     * @param threshold New threshold value
     *
     * This value determines how many processing units must pass before
     * the scheduler cleans up completed tasks. Lower values increase
     * cleanup frequency, while higher values reduce overhead.
     */
    inline void set_cleanup_threshold(uint32_t threshold) { m_cleanup_threshold = threshold; }

    /**
     * @brief Get current buffer cycle for task scheduling
     * Updated by AudioSubsystem at each buffer boundary
     */
    uint64_t get_current_buffer_cycle() const
    {
        return m_current_buffer_cycle;
    }

    /**
     * @brief Increment buffer cycle counter
     * Called by AudioSubsystem at start of each buffer processing
     */
    void tick_buffer_cycle()
    {
        m_current_buffer_cycle++;
    }

    void process_buffer_cycle_tasks();

    /**
     * @brief True while terminate_all_tasks is running; submissions are rejected during that time
     */
    [[nodiscard]] bool is_terminating() const { return m_terminating.load(std::memory_order_acquire); }

private:
    /**
     * @brief Generate automatic name for a routine based on its type
     * @param routine The routine to name
     * @return Generated name
     */
    std::string auto_generate_name(const std::shared_ptr<Routine>& routine) const;

    /**
     * @brief Find task entry by name
     * @param name Task name to find
     * @return Iterator to task entry or end()
     */
    std::vector<TaskEntry>::iterator find_task_by_name(const std::string& name);

    /**
     * @brief Find task entry by name (const version)
     * @param name Task name to find
     * @return Const iterator to task entry or end()
     */
    std::vector<TaskEntry>::const_iterator find_task_by_name(const std::string& name) const;

    /**
     * @brief Initialize a processing domain if it doesn't exist
     * @param token Processing domain to initialize
     * @param rate Processing rate for the domain
     */
    void ensure_domain(ProcessingToken token, unsigned int rate = 0);

    /**
     * @brief Get the default rate for a processing token
     * @param token Processing domain
     * @return Default rate for the domain
     */
    unsigned int get_default_rate(ProcessingToken token) const;

    /**
     * @brief Process tasks in a specific domain with default algorithm
     * @param token Processing domain
     * @param processing_units Number of units to process
     */
    void process_default(ProcessingToken token, uint64_t processing_units);

    /**
     * @brief Clean up completed tasks in a domain
     */
    void cleanup_completed_tasks();

    /**
     * @brief Drain pending task operations (additions/removals) before processing
     *
     * This method ensures that any tasks that were added or removed while processing
     * are properly handled before the next processing cycle.
     */
    void drain_pending_tasks();

    struct ConditionalWorker;

    /**
     * @brief Drain pending conditional task operations before processing
     *
     * Similar to drain_pending_tasks, but specifically for conditional tasks that may
     * have been added or removed while the conditional processing thread is running.
     */
    void drain_conditional_pending(ConditionalWorker& worker);

    /**
     * @brief Initialize a routine's state for a specific domain
     * @param routine Routine to initialize
     * @param token Processing domain
     */
    bool initialize_routine_state(const std::shared_ptr<Routine>& routine, ProcessingToken token);

    /**
     * @brief Start the conditional task processing thread if not already running
     *
     * This method ensures that the thread responsible for processing conditional tasks
     * is started when the first conditional task is added. It checks if the thread is
     * already running to avoid starting multiple threads.
     */
    void start_conditional_thread(ConditionalWorker& worker);

    /**
     * @brief Pump the MULTI_RATE list from one clock's context.
     *
     * Called as a fall-through from process_token when the driving token is
     * SAMPLE_ACCURATE or FRAME_ACCURATE. Reads the driving clock's position and
     * offers each cross routine a resume under the given context. The
     * CrossRoutine gate decides eligibility and claims the resume atomically, so
     * both threads may call this concurrently on the same list.
     *
     * @param context     SAMPLE_BASED from the audio thread, FRAME_BASED from graphics.
     * @param clock_token The token whose clock position drives this pump.
     * @param processing_units Units to advance, matching the driving token's call.
     */
    void pump_cross(DelayContext context, ProcessingToken clock_token, uint64_t processing_units);

    /**
     * @brief What one pass over the conditional tasks found
     */
    struct ConditionalPass {
        bool idle {}; ///< No conditional task is listed
        bool progressed {}; ///< A task was resumed, so another pass may find more
        bool polled {}; ///< A task waits on a condition that has to be polled
        std::optional<std::chrono::steady_clock::time_point> deadline; ///< Earliest SteadyDelay deadline
    };

    /**
     * @brief Look at the conditional task list once, on the conditional thread
     *
     * Resumes every task whose condition or deadline is met and reports what the
     * thread should wait for next.
     */
    ConditionalPass pump_conditional(ConditionalWorker& worker);

    /**
     * @brief Clock instances for each processing domain
     *
     * Each domain maintains its own clock for precise timing.
     * Audio uses SampleClock, graphics will use FrameClock, etc.
     */
    std::unordered_map<ProcessingToken, std::shared_ptr<IClock>> m_token_clocks;

    /**
     * @brief Custom processors for specific domains
     *
     * Allows registering domain-specific scheduling algorithms that can
     * optimize task execution for particular backends or use cases.
     */
    std::unordered_map<ProcessingToken, token_processing_func_t> m_token_processors;

    /**
     * @brief Default processing rates for each domain
     *
     * Stores the rate (samples/sec, frames/sec, etc.) for each domain
     * to enable proper time conversions and clock initialization.
     */
    std::unordered_map<ProcessingToken, unsigned int> m_token_rates;

    /**
     * @brief Task ID counter for unique identification
     */
    mutable std::atomic<uint64_t> m_next_task_id { 1 };

    std::vector<TaskEntry> m_tasks;

    /**
     * @brief The master sample clock for the processing engine
     *
     * This clock provides the authoritative time reference for all scheduled
     * tasks, ensuring they execute with sample-accurate timing relative to
     * the processing stream.
     */
    SampleClock m_clock;

    /** @brief Threshold for task cleanup
     *
     * This value determines how many processing units must pass before
     * the scheduler cleans up completed tasks. It helps manage memory
     * and performance by removing inactive tasks periodically.
     */
    uint32_t m_cleanup_threshold;

    uint64_t m_current_buffer_cycle {};

    uint64_t m_registered_sample_rate { 48000 };
    uint32_t m_registered_frame_rate { 60 };

    static constexpr size_t MAX_PENDING_TASKS = 256;

    enum class TaskOp : uint8_t {
        Add,
        Cancel,
        CancelSubject
    };

    struct PendingTaskOp {
        TaskEntry entry;
        TaskOp kind;
        std::weak_ptr<void> subject; ///< Whose entries CancelSubject is about
    };

    /** @brief Apply one queued operation to the list it belongs to. */
    void apply_pending(std::vector<TaskEntry>& tasks, PendingTaskOp&& op);

    /** @brief Hand what an entry holds to the default worker, which releases it. */
    void retire_subject(TaskEntry& entry);

    /** @brief Release what was retired, on the calling thread. The scheduler may be gone afterwards. */
    void release_retired();

    static constexpr size_t MAX_RETIRED_SUBJECTS = 256;

    Memory::PendingQueue<std::shared_ptr<void>, MAX_RETIRED_SUBJECTS> m_retired;

    Memory::PendingQueue<PendingTaskOp, MAX_PENDING_TASKS> m_pending_ops;

    /** @brief What get_added_tasks() answers from. A task leaves it with its entry. */
    Memory::SnapshotMap<const Routine*, std::weak_ptr<Routine>, 64> m_added;

    static constexpr size_t MAX_PENDING_CONDITIONAL = 64;

    /**
     * @brief A thread that runs FreeRoutines, with its task list and its wake
     */
    struct ConditionalWorker {
        explicit ConditionalWorker(std::string worker_name)
            : name(std::move(worker_name))
        {
        }

        std::string name;
        std::vector<TaskEntry> tasks;
        Memory::PendingQueue<PendingTaskOp, MAX_PENDING_CONDITIONAL> pending;
        Parallel::Notifier wake;
        std::atomic<bool> started { false };
        bool* destroyed {}; ///< Set for the running loop when the scheduler goes on its own thread
        std::jthread thread;
    };

    [[nodiscard]] ConditionalWorker* worker_at(uint32_t index) const noexcept;

    template <typename Visitor>
    void for_each_worker(Visitor&& visit) const
    {
        const uint32_t count = m_worker_count.load(std::memory_order_acquire);
        for (uint32_t i = 0; i < count; ++i) {
            visit(*m_workers[i]);
        }
    }

    std::array<std::unique_ptr<ConditionalWorker>, max_workers> m_workers;
    std::atomic<uint32_t> m_worker_count { 1 };
    std::mutex m_worker_creation;
    std::atomic<int64_t> m_conditional_poll_us { 1000 };
    std::atomic<bool> m_terminating { false };
    std::atomic<uint32_t> m_inflight_submissions { 0 };
};

}
