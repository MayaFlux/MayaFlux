#pragma once

#include <future>

#include "MayaFlux/Transitive/Memory/SweepList.hpp"

namespace MayaFlux::Parallel {

namespace detail {
    /** @brief What AsyncGroup<T>::FollowUp is: a callable taking the result, or nothing for void. */
    template <typename T>
    struct FollowUpOf {
        using type = std::function<void(T&&)>;
    };

    template <>
    struct FollowUpOf<void> {
        using type = std::function<void()>;
    };
}

/**
 * @class AsyncGroup
 * @brief Owns a set of in-flight std::async futures on behalf of a subsystem.
 *
 * Retains each future past the initiating call, prunes completed work on later
 * submissions, and blocks on whatever remains at teardown. It is not a thread
 * pool: callers launch the work themselves, with std::async or anything
 * returning a std::future<T>, and hand the future to submit(). Submission, pruning
 * and drain are lock-free.
 *
 * A future submitted with a follow-up gives its result back: hand_back(), called
 * by the owner where it may mutate (a frame, a tick), runs the follow-up of each
 * finished task on its own thread.
 *
 * An exception from a submitted task goes to the handler given at construction.
 * Without one it is kept and returned by take_errors().
 *
 * @tparam T Result type of the tracked futures. AsyncGroup<void> tracks
 *           completion only.
 *
 * @code{.cpp}
 * Parallel::AsyncGroup<bool> save_tasks(
 *     [](std::exception_ptr ep) {
 *         try { std::rethrow_exception(ep); }
 *         catch (const std::exception& e) { MF_ERROR(..., "save failed: {}", e.what()); }
 *     });
 *
 * save_tasks.submit(std::async(std::launch::async, [] { return write_file(); }));
 *
 * save_tasks.drain();
 *
 * Parallel::AsyncGroup<Result> work;
 * work.submit(std::async(std::launch::async, [] { return compute(); }),
 *     [&held](Result&& result) { held.push_back(std::move(result)); });
 *
 * work.hand_back();
 * @endcode
 */
template <typename T = void>
class AsyncGroup {
public:
    /**
     * @brief Exception policy invoked once per exception observed from a
     *        submitted future's get().
     */
    using ExceptionHandler = std::function<void(std::exception_ptr)>;

    /** @brief What a finished task's result is given to by hand_back(). */
    using FollowUp = typename detail::FollowUpOf<T>::type;

    AsyncGroup() = default;

    /**
     * @brief Construct with an explicit exception policy.
     * @param handler Called once per exception, from whichever thread
     *                observes it (a submit() caller during opportunistic
     *                pruning, or the thread calling drain()).
     */
    explicit AsyncGroup(ExceptionHandler handler)
        : m_handler(std::move(handler))
    {
    }

    AsyncGroup(const AsyncGroup&) = delete;
    AsyncGroup& operator=(const AsyncGroup&) = delete;
    AsyncGroup(AsyncGroup&&) = delete;
    AsyncGroup& operator=(AsyncGroup&&) = delete;

    /**
     * @brief Drains all in-flight work before destruction.
     *
     * Blocks until every submitted future completes. Equivalent to calling
     * drain() explicitly; provided so an owning subsystem gets this
     * guarantee for free from its own destructor.
     */
    ~AsyncGroup()
    {
        drain();
    }

    /**
     * @brief Retains @p fut and reclaims completed work.
     *
     * Safe from any thread. Each call also sweeps previously submitted futures
     * without blocking, so the retained set does not grow under steady submission.
     *
     * @param fut A future for work that is already running, for example from
     *            std::async(std::launch::async, ...). submit() does not start it.
     */
    void submit(std::future<T> fut)
    {
        m_tasks.push(Task { .future = std::move(fut), .then = {} });
        prune();
    }

    /**
     * @brief Retains @p fut with @p then, which runs on the thread that calls hand_back() once @p fut is ready.
     *
     * Safe from any thread. submit()'s own sweeps leave these tasks alone, so @p then never runs on a
     * submitting thread. A task that throws, or whose @p then throws, goes to the exception policy. drain()
     * and the destructor wait for these tasks and drop their follow-ups.
     */
    void submit(std::future<T> fut, FollowUp then)
    {
        m_tasks.push(Task { .future = std::move(fut), .then = std::move(then) });
        prune();
    }

    /**
     * @brief Runs the follow-up of every task submitted with one that has finished, on the calling thread.
     *
     * Tasks still running stay for a later call, unless @p wait, which blocks until each task with a follow-up
     * is done and runs them all, for an owner that will hand back no more on its usual thread. Follow-ups run in
     * no set order. A follow-up may submit; what it submits is handed back by a later call.
     *
     * @return How many tasks were handed back.
     */
    size_t hand_back(bool wait = false)
    {
        size_t handed = 0;
        m_tasks.sweep(
            [wait](Task& task) { return task.then && (wait || ready(task)); },
            [this, &handed](Task& task) {
                ++handed;
                finish(task, true);
            });
        return handed;
    }

    /**
     * @brief Blocks until every currently submitted future completes.
     *
     * Safe to call from any thread. Futures submitted concurrently by
     * another thread during drain() are not guaranteed to be included; call
     * drain() again if a caller needs a stronger guarantee after quiescing
     * all submitters.
     */
    void drain()
    {
        m_tasks.drain([this](Task& task) { finish(task, false); });
    }

    /**
     * @brief Returns and clears exceptions accumulated with no handler set.
     *
     * Only meaningful when the group was constructed without an
     * ExceptionHandler. With a handler, exceptions are reported at the
     * point they're observed and never accumulate here.
     */
    [[nodiscard]] std::vector<std::exception_ptr> take_errors()
    {
        std::vector<std::exception_ptr> errors;
        m_errors.drain([&errors](std::exception_ptr& ep) {
            errors.push_back(std::move(ep));
        });
        return errors;
    }

    /**
     * @brief Approximate count of futures not yet reclaimed.
     * @see Memory::SweepList::approx_size
     */
    [[nodiscard]] size_t approx_pending() const noexcept
    {
        return m_tasks.approx_size();
    }

private:
    struct Task {
        std::future<T> future;
        FollowUp then;
    };

    static bool ready(Task& task)
    {
        return task.future.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }

    void prune()
    {
        m_tasks.sweep(
            [](Task& task) { return !task.then && ready(task); },
            [this](Task& task) { finish(task, false); });
    }

    void finish(Task& task, bool follow)
    {
        try {
            if constexpr (std::is_void_v<T>) {
                task.future.get();
                if (follow) {
                    task.then();
                }
            } else {
                T result = task.future.get();
                if (follow) {
                    task.then(std::move(result));
                }
            }
        } catch (...) {
            report(std::current_exception());
        }
    }

    void report(std::exception_ptr ep)
    {
        if (m_handler) {
            m_handler(ep);
        } else {
            m_errors.push(std::move(ep));
        }
    }

    ExceptionHandler m_handler;
    Memory::SweepList<Task> m_tasks;
    Memory::SweepList<std::exception_ptr> m_errors;
};

} // namespace MayaFlux::Parallel
