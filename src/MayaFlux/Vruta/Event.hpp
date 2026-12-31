#pragma once

#include "Promise.hpp"

namespace MayaFlux::Vruta {

/**
 * @class Event
 * @brief Coroutine type for event-driven suspension
 *
 * Events suspend on EventAwaiter (window events, custom signals, etc.)
 * and are resumed directly by EventSource when events occur.
 *
 * Unlike AudioRoutine/GraphicsRoutine, there is no periodic processing.
 * Events are "fire-and-forget" - they run until completion or
 * explicit cancellation.
 *
 * Usage:
 *   auto handler = [](Window* w) -> Event {
 *       while (true) {
 *           auto event = co_await w->get_event_source().next_event();
 *           // Handle event
 *       }
 *   };
 */
class MAYAFLUX_API Event {
public:
    using promise_type = MayaFlux::Vruta::event_promise;

    /**
     * @brief Constructs a Event from a coroutine handle
     * @param h Handle to the coroutine
     *
     * Creates a Event that wraps and manages the given coroutine.
     * This is typically called by the compiler-generated code when a
     * coroutine function returns a Event.
     */
    Event(std::coroutine_handle<promise_type> h);

    Event(const Event& other) = delete;
    Event& operator=(const Event& other) = delete;

    /**
     * @brief Move constructor
     * @param other Event to move from
     *
     * Transfers ownership of the coroutine from other to this Event.
     * After the move, other no longer references any coroutine.
     */
    Event(Event&& other) noexcept;

    /**
     * @brief Move assignment operator
     * @param other Event to move from
     * @return Reference to this Event
     *
     * Transfers ownership of the coroutine from other to this Event.
     * After the move, other no longer references any coroutine.
     */
    Event& operator=(Event&& other) noexcept;

    /**
     * @brief Destructor
     *
     * Destroys the coroutine. A handler that releases its own Event finishes
     * the step it is in first.
     */
    virtual ~Event();

    /**
     * @brief Get the processing token that determines how this routine should be scheduled
     * @return The processing token indicating the scheduling domain
     */
    [[nodiscard]] virtual ProcessingToken get_processing_token() const;

    /**
     * @brief Checks if the coroutine is still active
     * @return True if the coroutine is active, false if it's completed or invalid
     *
     * An active coroutine has not yet completed its execution and can
     * be resumed. Inactive coroutines have either completed or were
     * never properly initialized.
     */
    [[nodiscard]] virtual bool is_active() const;

    void resume();

    [[nodiscard]] bool done() const;

    [[nodiscard]] std::coroutine_handle<promise_type> get_handle() const;

    /**
     * @brief Get should_terminate flag from promise
     * @return True if coroutine should be terminated
     */
    [[nodiscard]] virtual bool get_should_terminate() const
    {
        return m_handle ? m_handle.promise().should_terminate.load() : true;
    }

    /**
     * @brief Set should_terminate flag in promise
     * @param should_terminate Whether the coroutine should be terminated
     */
    virtual void set_should_terminate(bool should_terminate)
    {
        if (m_handle)
            m_handle.promise().set_should_terminate(should_terminate);
    }

    /**
     * @brief Register a callback fired once when the handler ends
     * @param callback Function to invoke on completion
     *
     * Fires on the first of: the handler coroutine reaching its end, or a termination
     * request (cancel, removal, replacement by name, terminate-all). It is once-only per
     * handler, not per event. It runs on the thread that ends the handler, which for natural
     * completion is the producer thread that resumed it (possibly the audio thread).
     * Register before adding the event; a callback registered after completion runs immediately.
     *
     * The stock handlers (key, mouse, network and broadcast listeners) loop until cancelled, so for
     * them this only reports removal. A cancelled handler whose Event is still held by the caller stays
     * parked on its source and may run its per-event callback once more on the next matching input.
     */
    void on_complete(std::function<void()> callback)
    {
        m_handle.promise().on_complete(std::move(callback));
    }

    /**
     * @brief Keep a struct with this coroutine, one of each type, as set_state() of its promise does.
     * @return The struct kept, valid as long as the coroutine, or null when there is no coroutine.
     */
    template <typename T>
        requires std::is_class_v<T>
    T* set_state(T value)
    {
        auto* kept = states();
        return kept ? &kept->set(std::move(value)) : nullptr;
    }

    /**
     * @brief The struct of a type that this coroutine keeps, or null when it keeps none.
     *
     * Valid as long as the coroutine.
     */
    template <typename T>
        requires std::is_class_v<T>
    [[nodiscard]] T* get_state() const
    {
        const auto* kept = states();
        return kept ? kept->template get<T>() : nullptr;
    }

    /** @brief The members of each struct with MF_DESCRIBE that this coroutine keeps, to show or edit. */
    [[nodiscard]] std::vector<AccessorTree> described_states() const;

protected:
    /** @brief What the promise keeps, or null when there is no coroutine. */
    [[nodiscard]] RoutineStates* states() const { return m_handle ? &m_handle.promise().states : nullptr; }

private:
    void release() noexcept;

    std::coroutine_handle<promise_type> m_handle;
};

}
