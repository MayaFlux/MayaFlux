#pragma once

namespace MayaFlux::Memory {

/**
 * @class Intake
 * @brief Lock-free, unbounded list that any thread adds to and one drain at a time empties, in order.
 *
 * For work that has to be applied in the order it arrived and never by two threads
 * at once, such as handing finished command buffers to a queue. A drain that meets
 * a running one leaves its items to it and returns, so no caller waits for another.
 *
 * Use PendingQueue for a bounded queue whose drains may overlap, and SweepList for
 * items that are reclaimed in any order.
 *
 * Destroying it discards what was never drained. No other call may be running then.
 *
 * @tparam T Element type, move constructible without throwing. Move-only types are supported,
 *           and it may be incomplete where the Intake is declared as a member.
 *
 * @code{.cpp}
 * Memory::Intake<Piece> pieces;
 *
 * pieces.push(std::move(piece));
 *
 * pieces.drain([&](std::vector<Piece> batch) { submit(std::move(batch)); });
 * @endcode
 */
template <typename T>
class Intake {
public:
    Intake() noexcept = default;

    Intake(const Intake&) = delete;
    Intake& operator=(const Intake&) = delete;
    Intake(Intake&&) = delete;
    Intake& operator=(Intake&&) = delete;

    ~Intake() { const Chain rest { m_head.exchange(nullptr, std::memory_order_acquire) }; }

    /**
     * @brief Add an item behind every item added before it. Never refused.
     *
     * Allocates one link, which the drain that takes the item frees.
     */
    void push(T value)
    {
        static_assert(std::is_nothrow_move_constructible_v<T>,
            "Intake payload must be move constructible without throwing");

        Link* const link = std::make_unique<Link>(std::move(value), m_head.load(std::memory_order_relaxed)).release();
        while (!m_head.compare_exchange_weak(link->next, link,
            std::memory_order_release, std::memory_order_relaxed)) { }
    }

    /**
     * @brief Apply everything added so far, or leave it to the drain that is running.
     *
     * The running drain applies whatever was added before a call that it turned away,
     * possibly after that call has returned. Nothing is applied for an empty list.
     *
     * @p apply may push and may drain. What it pushes waits for the next drain. A drain
     * from inside it is turned away like any other, and its items follow the current batch.
     *
     * @param apply Called with a std::vector<T> of one or more items, oldest first, once
     *              for each batch. Calls never overlap, and each sees what the last one wrote.
     * @return True when this call ran, false when another was running.
     * @throws The first exception of @p apply, after the items of every call turned away
     *         meanwhile have been applied. The batch that threw is not applied again.
     */
    template <typename Apply>
        requires std::invocable<Apply&, std::vector<T>>
    bool drain(Apply apply)
    {
        if (m_calls.fetch_add(1, std::memory_order_acq_rel) != 0) {
            return false;
        }

        std::exception_ptr failure;
        size_t answered = 1;
        do {
            try {
                if (std::vector<T> batch = take(); !batch.empty()) {
                    std::invoke(apply, std::move(batch));
                }
            } catch (...) {
                if (!failure) {
                    failure = std::current_exception();
                }
            }
            answered = m_calls.fetch_sub(answered, std::memory_order_acq_rel) - answered;
        } while (answered != 0);

        if (failure) {
            std::rethrow_exception(failure);
        }
        return true;
    }

    /**
     * @brief Whether nothing waits for a drain to take it.
     *
     * True while the last items are still being applied, and stale at once when
     * other threads push.
     */
    [[nodiscard]] bool empty() const noexcept
    {
        return m_head.load(std::memory_order_acquire) == nullptr;
    }

private:
    struct Link {
        T value;
        Link* next;
    };

    /** @brief Owns links that are no longer in the list. */
    struct Chain {
        Link* head { nullptr };

        explicit Chain(Link* first) noexcept
            : head(first)
        {
        }
        Chain(const Chain&) = delete;
        Chain& operator=(const Chain&) = delete;
        Chain(Chain&&) = delete;
        Chain& operator=(Chain&&) = delete;

        ~Chain()
        {
            while (head) {
                const std::unique_ptr<Link> freed { std::exchange(head, head->next) };
            }
        }
    };

    /** @brief Everything in the list, oldest first. Items only ever leave together, which keeps the order exact. */
    [[nodiscard]] std::vector<T> take()
    {
        Chain oldest_first { nullptr };
        size_t count = 0;

        Link* newest = m_head.exchange(nullptr, std::memory_order_acquire);
        while (newest) {
            Link* const older = std::exchange(newest->next, oldest_first.head);
            oldest_first.head = std::exchange(newest, older);
            ++count;
        }

        std::vector<T> batch;
        batch.reserve(count);
        for (Link* link = oldest_first.head; link; link = link->next) {
            batch.push_back(std::move(link->value));
        }
        return batch;
    }

    alignas(64) std::atomic<Link*> m_head { nullptr };
    alignas(64) std::atomic<size_t> m_calls { 0 };
};

} // namespace MayaFlux::Memory
