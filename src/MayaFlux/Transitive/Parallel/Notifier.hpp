#pragma once

#ifndef MAYAFLUX_PLATFORM_WINDOWS
#include <semaphore>
#endif

namespace MayaFlux::Parallel {

#ifdef MAYAFLUX_PLATFORM_WINDOWS
namespace Detail {

    /**
     * @brief The part of std::binary_semaphore that Notifier uses, on Windows.
     *
     * Waits on an event and a high resolution timer together, so a timed wait
     * ends at its deadline and not on the system tick.
     */
    class MAYAFLUX_ARENA_API Gate {
    public:
        Gate() noexcept;
        ~Gate();

        Gate(const Gate&) = delete;
        Gate& operator=(const Gate&) = delete;
        Gate(Gate&&) = delete;
        Gate& operator=(Gate&&) = delete;

        void release() noexcept;
        void acquire() noexcept;

        template <typename Rep, typename Period>
        [[nodiscard]] bool try_acquire_for(const std::chrono::duration<Rep, Period>& timeout) noexcept
        {
            return try_acquire_within(std::chrono::ceil<std::chrono::nanoseconds>(timeout));
        }

        template <typename Clock, typename Duration>
        [[nodiscard]] bool try_acquire_until(const std::chrono::time_point<Clock, Duration>& deadline) noexcept
        {
            return try_acquire_for(deadline - Clock::now());
        }

    private:
        [[nodiscard]] bool try_acquire_within(std::chrono::nanoseconds timeout) noexcept;

        void* m_event;
        void* m_timer;
    };

}
#endif

/**
 * @class Notifier
 * @brief Lets one thread sleep until any other thread says there is something to look at.
 *
 * notify() is lock-free and safe from any thread, including a real-time one.
 * Notifications that arrive before the waiter returns collapse into one, so a
 * wake means "check now", never "this many things happened". A wait may return
 * with nothing to find; the caller re-checks its own state.
 *
 * One thread waits. Stopping a waiter is the caller's job: register
 * notify() as a std::stop_callback on its stop token. The notifier must outlive
 * the waiting thread, so declare it before a std::jthread that waits on it.
 *
 * On Windows the wait is Detail::Gate, compiled into MayaFluxArena, because a
 * timed std::binary_semaphore there ends on the system tick. Elsewhere it is
 * the semaphore. Once the standard library keeps a short deadline on Windows,
 * Gate goes and this returns to Transitive_Free.
 *
 * @code{.cpp}
 * Parallel::Notifier wake;
 * std::jthread worker([&](const std::stop_token& stop) {
 *     const std::stop_callback on_stop(stop, [&] { wake.notify(); });
 *     while (!stop.stop_requested()) {
 *         wake.wait();
 *         drain_work();
 *     }
 * });
 *
 * push_work();
 * wake.notify();
 * @endcode
 */
class Notifier {
public:
    Notifier() = default;

    Notifier(const Notifier&) = delete;
    Notifier& operator=(const Notifier&) = delete;
    Notifier(Notifier&&) = delete;
    Notifier& operator=(Notifier&&) = delete;

    /** @brief Wake the waiter, or make its next wait return at once. */
    void notify() noexcept
    {
        if (!m_pending.exchange(true, std::memory_order_acq_rel)) {
            m_gate.release();
        }
    }

    /** @brief Block until notified. */
    void wait() noexcept
    {
        m_gate.acquire();
        m_pending.exchange(false, std::memory_order_acq_rel);
    }

    /** @brief Block until notified or @p timeout passes; true when notified. */
    template <typename Rep, typename Period>
    [[nodiscard]] bool wait_for(const std::chrono::duration<Rep, Period>& timeout) noexcept
    {
        if (!m_gate.try_acquire_for(timeout)) {
            return false;
        }
        m_pending.exchange(false, std::memory_order_acq_rel);
        return true;
    }

    /** @brief Block until notified or @p deadline passes; true when notified. */
    template <typename Clock, typename Duration>
    [[nodiscard]] bool wait_until(const std::chrono::time_point<Clock, Duration>& deadline) noexcept
    {
        if (!m_gate.try_acquire_until(deadline)) {
            return false;
        }
        m_pending.exchange(false, std::memory_order_acq_rel);
        return true;
    }

private:
#ifdef MAYAFLUX_PLATFORM_WINDOWS
    Detail::Gate m_gate;
#else
    std::binary_semaphore m_gate { 0 };
#endif
    std::atomic<bool> m_pending { false };
};

} // namespace MayaFlux::Parallel
