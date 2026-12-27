#pragma once

namespace MayaFlux::Memory {

/**
 * @concept TriviallyCopyable
 * @brief Constraint for types that can be safely copied bitwise
 *
 * For callers that need it. None of the ring buffer policies require it.
 */
template <typename T>
concept TriviallyCopyable = std::is_trivially_copyable_v<T>;

/**
 * @struct FixedStorage
 * @brief Compile-time fixed-capacity storage in a std::array.
 *
 * Allocates nothing, so it suits the audio thread and lock-free queues.
 * Capacity must be a power of 2.
 *
 * @tparam T Element type
 * @tparam Capacity Buffer size (power of 2)
 *
 * @code{.cpp}
 * using InputQueue = RingBuffer<InputValue,
 *                               FixedStorage<InputValue, 4096>,
 *                               LockFreePolicy,
 *                               QueueAccess>;
 * @endcode
 */
template <typename T, size_t Capacity>
struct FixedStorage {
    static_assert((Capacity & (Capacity - 1)) == 0,
        "FixedStorage capacity must be power of 2 for efficient modulo. "
        "Use 64, 128, 256, 512, 1024, 2048, 4096, 8192, etc.");

    using storage_type = std::array<T, Capacity>;
    static constexpr size_t capacity_value = Capacity;
    static constexpr bool is_resizable = false;

    storage_type buffer {};

    [[nodiscard]] constexpr size_t capacity() const noexcept { return Capacity; }
};

/**
 * @struct DynamicStorage
 * @brief Runtime-resizable storage in a std::vector.
 *
 * For non-realtime use where the size is not known at compile time. resize()
 * may allocate.
 *
 * @tparam T Element type
 */
template <typename T>
struct DynamicStorage {
    using storage_type = std::vector<T>;
    static constexpr bool is_resizable = true;

    storage_type buffer;

    explicit DynamicStorage(size_t initial_capacity = 64)
        : buffer(initial_capacity)
    {
    }

    [[nodiscard]] size_t capacity() const noexcept { return buffer.size(); }

    void resize(size_t new_capacity) { buffer.resize(new_capacity); }
};

/**
 * @struct LockFreePolicy
 * @brief Lock-free SPSC (single producer, single consumer) concurrency.
 *
 * push() is wait-free and pop() is lock-free. Exactly one thread may push and
 * one may pop. Each slot has one writer and one reader, so element types need
 * not be trivially copyable.
 *
 * **Requirements:**
 * - Storage must be FixedStorage
 * - Capacity must be a power of 2
 *
 * @code{.cpp}
 * LockFreeQueue<InputValue, 4096> input_queue;
 *
 * input_queue.push(event);
 *
 * while (auto event = input_queue.pop()) {
 *     handle(*event);
 * }
 * @endcode
 */
struct LockFreePolicy {
    static constexpr bool is_thread_safe = true;
    static constexpr bool requires_trivial_copyable = false;
    static constexpr bool requires_fixed_storage = true;

    template <typename T, typename Storage>
    struct State {
        static_assert(!Storage::is_resizable,
            "LockFreePolicy requires FixedStorage<T, N>. "
            "For dynamic capacity, use SingleThreadedPolicy with DynamicStorage.");

        alignas(64) std::atomic<size_t> write_index { 0 };
        alignas(64) std::atomic<size_t> read_index { 0 };

        static constexpr size_t increment(size_t index, size_t capacity) noexcept
        {
            return (index + 1) & (capacity - 1);
        }
    };
};

/**
 * @struct SingleThreadedPolicy
 * @brief No synchronisation, for one thread or externally synchronised use.
 *
 * Works with any element type and with both FixedStorage and DynamicStorage.
 *
 * @code{.cpp}
 * using AudioDelay = RingBuffer<double,
 *                               DynamicStorage<double>,
 *                               SingleThreadedPolicy,
 *                               HomogeneousAccess>;
 *
 * AudioDelay delay(1000);
 * delay.push(input_sample);
 * auto delayed = delay.peek_oldest();
 * @endcode
 */
struct SingleThreadedPolicy {
    static constexpr bool is_thread_safe = false;
    static constexpr bool requires_trivial_copyable = false;
    static constexpr bool requires_fixed_storage = false;

    template <typename T, typename Storage>
    struct State {
        size_t write_index { 0 };
        size_t read_index { 0 };
        size_t count { 0 }; ///< Held elements, kept by history access only

        static constexpr size_t increment(size_t index, size_t capacity) noexcept
        {
            return capacity == 0 ? 0 : (index + 1) % capacity;
        }
    };
};

/**
 * @brief Helper to detect if a policy is MPSC
 *
 * Default: false. Specialization for MPSCPolicy sets true.
 */
template <typename Policy>
static constexpr bool policy_is_mpsc = false;

/**
 * @brief Specialization for MPSCPolicy
 *
 * Detects if a given policy is MPSC by checking for the presence of
 * the `is_mpsc` static member. If present, sets true; otherwise false.
 */
template <typename Policy>
    requires requires { Policy::is_mpsc; }
static constexpr bool policy_is_mpsc<Policy> = Policy::is_mpsc;

/**
 * @struct MPSCPolicy
 * @brief Lock-free MPSC (multi-producer, single-consumer) concurrency.
 *
 * Producers claim a slot with a compare and swap, only while there is room,
 * write it, then set its ready flag. A refused push claims nothing. The
 * consumer waits on the ready flag of its current slot, which is only unset
 * while a producer is mid-write. The claim and read counters only ever grow.
 *
 * **Requirements:**
 * - Storage must be FixedStorage (power of 2 capacity)
 * - One consumer, any number of producers
 *
 * size() and empty() count a claimed but unwritten slot as occupied, so they
 * can overcount while producers are pushing.
 */
struct MPSCPolicy {
    static constexpr bool is_thread_safe = true;
    static constexpr bool is_mpsc = true;
    static constexpr bool requires_trivial_copyable = false;
    static constexpr bool requires_fixed_storage = true;

    template <typename T, typename Storage>
    struct State {
        static_assert(!Storage::is_resizable,
            "MPSCPolicy requires FixedStorage<T, N>. "
            "For dynamic capacity, use SingleThreadedPolicy with DynamicStorage.");

        static constexpr size_t N = Storage::capacity_value;

        alignas(64) std::atomic<size_t> claim_index { 0 };
        alignas(64) std::atomic<size_t> read_index { 0 };
        std::array<std::atomic<bool>, N> ready_flags {};

        State()
        {
            for (auto& f : ready_flags)
                f.store(false, std::memory_order_relaxed);
        }
    };
};

/**
 * @struct QueueAccess
 * @brief FIFO queue semantics (oldest first).
 *
 * push() adds at the back, pop() removes from the front, and linearized_view()
 * runs oldest to newest.
 *
 * @code{.cpp}
 * LockFreeQueue<InputEvent, 2048> event_queue;
 *
 * event_queue.push(event);
 *
 * while (auto event = event_queue.pop()) {
 *     process(*event);
 * }
 * @endcode
 */
struct QueueAccess {
    static constexpr bool push_front = false;
    static constexpr bool pop_front = true;
    static constexpr const char* name = "Queue (FIFO)";
};

/**
 * @struct HistoryBufferAccess
 * @brief History buffer semantics (newest sample first)
 *
 * Maintains temporal ordering where index 0 represents the most recent
 * sample and higher indices represent progressively older samples.
 * This is the natural indexing for difference equations and recursive
 * relations: y[n], y[n-1], y[n-2], ...
 *
 * **Operations:**
 * - push(): Add to front (becomes index 0)
 * - operator[]: Direct indexing where [0] = newest, [k] = k samples ago
 * - linearized_view(): Returns mutable span [newest → oldest]
 *
 * **Mathematical Context:**
 * - Difference equations: y[n] = a·y[n-1] + b·y[n-2]
 * - FIR filters: y[n] = Σ h[k]·x[n-k]
 * - IIR filters: y[n] = Σ b[k]·x[n-k] - Σ a[k]·y[n-k]
 * - Recurrence relations: any recursive numerical method
 *
 * @code{.cpp}
 * HistoryBuffer<double> history(100);
 *
 * // Difference equation: y[n] = 0.5·y[n-1] + x[n]
 * history.push(input_sample);       // New sample at [0]
 * double current = history[0];      // Current input
 * double previous = history[1];     // One sample ago
 * double output = 0.5 * previous + current;
 *
 * // Access via linearized view for convolution
 * auto view = history.linearized_view();  // [newest → oldest]
 * for (size_t k = 0; k < view.size(); ++k) {
 *     output += view[k] * coefficients[k];
 * }
 * @endcode
 */
struct HistoryBufferAccess {
    static constexpr bool push_front = true;
    static constexpr bool pop_front = false;
    static constexpr const char* name = "HistoryBuffer (newest-first)";
};

/**
 * @brief History buffer for difference equations and recursive relations.
 *
 * Pre-filled to capacity with zeros, so y[n-k] is defined for every k below the
 * capacity from the start. Spans are always full size, operator[] gives mutable
 * access, and y[0] is the newest sample.
 *
 * @tparam T Element type
 *
 * @code{.cpp}
 * HistoryBuffer<double> y_history(2);
 *
 * for (auto x : input_signal) {
 *     y_history.push(x);
 *
 *     double y_n = y_history[0];
 *     double y_n1 = y_history[1];
 *     double y_n2 = y_history[2];
 *
 *     double output = 0.8*y_n1 - 0.5*y_n2 + y_n;
 *     y_history.overwrite_newest(output);
 * }
 * @endcode
 */
template <typename T>
class HistoryBuffer {
public:
    using value_type = T;
    using reference = T&;
    using const_reference = const T&;

    /**
     * @brief Construct history buffer with specified capacity
     * @param capacity Maximum number of historical samples to maintain
     *
     * **Critical:** Buffer is immediately filled to capacity with default
     * values (zero for numeric types). This matches mathematical convention
     * where initial conditions are typically zero.
     */
    explicit HistoryBuffer(size_t capacity)
        : m_capacity(capacity)
        , m_data(capacity, T {})
        , m_linear_view(capacity)
        , m_count(capacity)
    {
    }

    /**
     * @brief Push new value to front of history
     * @param value New sample value
     *
     * Inserts value at index 0, shifting all previous values back.
     * Oldest value (at index capacity-1) is discarded.
     */
    void push(const T& value)
    {
        if (m_capacity == 0)
            return;

        m_head = (m_head == 0) ? m_capacity - 1 : m_head - 1;
        m_data[m_head] = value;

        if (m_count < m_capacity) {
            ++m_count;
        }
    }

    /**
     * @brief Access element by temporal offset
     * @param index Temporal offset (0 = newest, k = k samples ago)
     * @return Mutable reference to element
     *
     * Provides direct access to history: [0] = most recent, [1] = one step back, etc.
     * Matches mathematical notation y[n-k] where index k represents temporal offset.
     */
    reference operator[](size_t index)
    {
        return m_data[(m_head + index) % m_capacity];
    }

    const_reference operator[](size_t index) const
    {
        return m_data[(m_head + index) % m_capacity];
    }

    /**
     * @brief Get newest element (same as [0])
     * @return Reference to most recent sample; needs a capacity above zero
     */
    reference newest()
    {
        return m_data[m_head];
    }

    const_reference newest() const
    {
        return m_data[m_head];
    }

    /**
     * @brief Get oldest element (same as [capacity-1])
     * @return Reference to oldest sample in buffer
     */
    reference oldest()
    {
        size_t oldest_idx = (m_head + m_count - 1) % m_capacity;
        return m_data[oldest_idx];
    }

    const_reference oldest() const
    {
        size_t oldest_idx = (m_head + m_count - 1) % m_capacity;
        return m_data[oldest_idx];
    }

    /**
     * @brief Overwrite the newest element without advancing position
     * @param value New value for current sample
     *
     * Critical for recursive algorithms where you push input, compute output,
     * then replace the pushed value with the computed result.
     */
    void overwrite_newest(const T& value)
    {
        m_data[m_head] = value;
    }

    /**
     * @brief Get a linearized copy of the entire history
     * @return Mutable span ordered [newest → oldest], size = capacity
     *
     * **Always returns full-size span** (size = capacity), even if fewer
     * elements have been pushed. This matches mathematical convention where
     * y[n-k] is defined for all k < N with initial conditions = 0.
     */
    std::span<T> linearized_view()
    {
        for (size_t i = 0; i < m_count; ++i) {
            m_linear_view[i] = m_data[(m_head + i) % m_capacity];
        }
        return { m_linear_view.data(), m_count };
    }

    /**
     * @brief Get const linearized view
     */
    std::span<const T> linearized_view() const
    {
        for (size_t i = 0; i < m_count; ++i) {
            m_linear_view[i] = m_data[(m_head + i) % m_capacity];
        }
        return { m_linear_view.data(), m_count };
    }

    /**
     * @brief Update element at specific index
     * @param index Temporal offset (0 = newest, k = k samples ago)
     * @param value New value
     */
    void update(size_t index, const T& value)
    {
        if (index >= m_count) {
            return;
        }
        m_data[(m_head + index) % m_capacity] = value;
    }

    /**
     * @brief Reset buffer to initial state (all zeros)
     *
     * Fills buffer with default values and resets to full capacity.
     * Matches behavior of mathematical systems with zero initial conditions.
     */
    void reset()
    {
        std::ranges::fill(m_data, T {});
        m_head = 0;
        m_count = m_capacity;
    }

    /**
     * @brief Set initial conditions
     * @param values Initial values (ordered newest to oldest)
     *
     * Sets the first min(values.size(), capacity) elements to the given values,
     * fills remainder with zeros. Sets count to full capacity.
     */
    void set_initial_conditions(const std::vector<T>& values)
    {
        std::ranges::fill(m_data, T {});

        size_t count = std::min(values.size(), m_capacity);
        for (size_t i = 0; i < count; ++i) {
            m_data[i] = values[i];
        }

        m_head = 0;
        m_count = m_capacity;
    }

    /**
     * @brief Resize buffer capacity
     * @param new_capacity New maximum number of samples
     *
     * Preserves existing data in temporal order. If growing, new slots
     * filled with zeros. If shrinking, oldest data discarded.
     * Count always equals capacity after resize.
     */
    void resize(size_t new_capacity)
    {
        if (new_capacity == m_capacity)
            return;

        std::vector<T> current_data;
        current_data.reserve(m_count);
        for (size_t i = 0; i < m_count; ++i) {
            current_data.push_back(m_data[(m_head + i) % m_capacity]);
        }

        m_capacity = new_capacity;
        m_data.resize(new_capacity, T {});
        m_linear_view.resize(new_capacity);

        size_t to_copy = std::min(current_data.size(), new_capacity);
        for (size_t i = 0; i < to_copy; ++i) {
            m_data[i] = current_data[i];
        }

        m_head = 0;
        m_count = m_capacity;
    }

    /**
     * @brief Get buffer capacity
     * @return Maximum number of samples buffer can hold
     */
    [[nodiscard]] size_t capacity() const { return m_capacity; }

    /**
     * @brief Get current count (always equals capacity for HistoryBuffer)
     * @return Number of valid elements (= capacity)
     */
    [[nodiscard]] size_t size() const { return m_count; }

    /**
     * @brief Check if buffer is empty (always false for HistoryBuffer)
     */
    [[nodiscard]] bool empty() const { return false; }

    /**
     * @brief Save current state for later restoration
     * @return Vector containing current data in temporal order
     */
    [[nodiscard]] std::vector<T> save_state() const
    {
        std::vector<T> state;
        state.reserve(m_count);
        for (size_t i = 0; i < m_count; ++i) {
            state.push_back(m_data[(m_head + i) % m_capacity]);
        }
        return state;
    }

    /**
     * @brief Restore previously saved state
     * @param state State vector from save_state()
     */
    void restore_state(const std::vector<T>& state)
    {
        std::ranges::fill(m_data, T {});

        size_t count = std::min(state.size(), m_capacity);
        for (size_t i = 0; i < count; ++i) {
            m_data[i] = state[i];
        }

        m_head = 0;
        m_count = m_capacity;
    }

private:
    size_t m_capacity;
    std::vector<T> m_data;
    mutable std::vector<T> m_linear_view;
    size_t m_head {};
    size_t m_count;
};

/**
 * @class RingBuffer
 * @brief Circular buffer configured by storage, concurrency and access policies.
 *
 * **Policies:**
 * 1. Storage: FixedStorage (compile-time capacity) or DynamicStorage (runtime)
 * 2. Concurrency: LockFreePolicy (SPSC), MPSCPolicy or SingleThreadedPolicy
 * 3. Access: QueueAccess (FIFO) or HistoryBufferAccess (newest first)
 *
 * @code{.cpp}
 * using InputQueue = RingBuffer<InputValue,
 *                               FixedStorage<InputValue, 4096>,
 *                               LockFreePolicy,
 *                               QueueAccess>;
 *
 * using AudioDelay = RingBuffer<double,
 *                               DynamicStorage<double>,
 *                               SingleThreadedPolicy,
 *                               HistoryBufferAccess>;
 * @endcode
 *
 * @tparam T Element type
 * @tparam StoragePolicy FixedStorage<T,N> or DynamicStorage<T>
 * @tparam ConcurrencyPolicy LockFreePolicy, MPSCPolicy or SingleThreadedPolicy
 * @tparam AccessPattern QueueAccess or HistoryBufferAccess
 */
template <
    typename T,
    typename StoragePolicy,
    typename ConcurrencyPolicy = SingleThreadedPolicy,
    typename AccessPattern = QueueAccess>
class RingBuffer {

    static_assert(!ConcurrencyPolicy::requires_fixed_storage || !StoragePolicy::is_resizable,
        "Selected ConcurrencyPolicy requires FixedStorage<T, N>. "
        "Either: (1) Use SingleThreadedPolicy, or (2) Use FixedStorage.");

    using State = typename ConcurrencyPolicy::template State<T, StoragePolicy>;

public:
    using value_type = T;
    using storage_type = StoragePolicy;
    using reference = T&;
    using const_reference = const T&;

    static constexpr bool is_lock_free = ConcurrencyPolicy::is_thread_safe;
    static constexpr bool is_mpsc = policy_is_mpsc<ConcurrencyPolicy>;
    static constexpr bool is_resizable = StoragePolicy::is_resizable;
    static constexpr bool is_delay_line = AccessPattern::push_front;

    /**
     * @brief Construct ring buffer with runtime capacity (DynamicStorage only)
     * @param initial_capacity Initial buffer size in elements
     */
    explicit RingBuffer(size_t initial_capacity = 64)
        requires(is_resizable)
        : m_storage(initial_capacity)
        , m_linearized(initial_capacity)
    {
    }

    /**
     * @brief Default construct ring buffer (FixedStorage only)
     * Capacity determined by template parameter.
     */
    RingBuffer()
        requires(!is_resizable)
    = default;

    /**
     * @brief Push element into buffer
     * @param value Element to insert
     * @return true if successful, false if a queue is full or the capacity is zero
     *
     * **Behavior by AccessPattern:**
     * - QueueAccess: Adds to back of queue (oldest at front), refused when full
     * - HistoryBufferAccess: Becomes the newest element, dropping the oldest when full
     *
     * **Thread Safety:**
     * - LockFreePolicy: Wait-free for single producer
     * - SingleThreadedPolicy: Not thread-safe
     *
     * @code{.cpp}
     * RingBuffer<double, ...> buffer;
     * if (!buffer.push(42.0)) {
     *     // Buffer full, oldest data still present
     * }
     * @endcode
     */
    [[nodiscard]] bool push(const T& value) noexcept
    {
        if constexpr (is_mpsc) {
            return push_mpsc(value);
        } else if constexpr (is_lock_free) {
            return push_lockfree(value);
        } else {
            return push_singlethread(value);
        }
    }

    /**
     * @brief Pop element from buffer
     * @return Element if available, nullopt if empty
     *
     * **Behavior by AccessPattern:**
     * - QueueAccess: Removes from front (oldest element)
     * - HistoryBufferAccess: Removes the oldest element
     *
     * The slot gives up the element, so it keeps nothing alive.
     *
     * **Thread Safety:**
     * - LockFreePolicy: Lock-free for single consumer
     * - SingleThreadedPolicy: Not thread-safe
     *
     * @code{.cpp}
     * while (auto value = buffer.pop()) {
     *     process(*value);  // Process oldest data first
     * }
     * @endcode
     */
    [[nodiscard]] std::optional<T> pop() noexcept
    {
        if constexpr (is_mpsc) {
            return pop_mpsc();
        } else if constexpr (is_lock_free) {
            return pop_lockfree();
        } else {
            return pop_singlethread();
        }
    }

    /**
     * @brief Peek at newest element without removing
     * @return Reference to newest element
     *
     * Only available for SingleThreadedPolicy (HistoryBufferAccess).
     * Returns element at index 0 in delay line ordering.
     */
    [[nodiscard]] const_reference peek_newest() const
        requires(!is_lock_free && is_delay_line)
    {
        return m_storage.buffer[m_state.write_index];
    }

    /**
     * @brief Peek at oldest element without removing
     * @return Reference to oldest element
     *
     * Only available for SingleThreadedPolicy (HistoryBufferAccess).
     * Returns element at highest valid index in delay line.
     */
    [[nodiscard]] const_reference peek_oldest() const
        requires(!is_lock_free && is_delay_line)
    {
        const size_t count = size();
        if (count == 0) {
            return m_storage.buffer[m_state.write_index];
        }

        const size_t cap = m_storage.capacity();
        size_t oldest_idx = (m_state.write_index + cap - count + 1) % cap;
        return m_storage.buffer[oldest_idx];
    }

    /**
     * @brief Access element by index (delay line style)
     * @param index Distance from newest element (0 = newest)
     * @return Reference to element
     *
     * Only available for SingleThreadedPolicy (HistoryBufferAccess).
     * Provides array-like access where [0] is newest sample.
     */
    [[nodiscard]] const_reference operator[](size_t index) const
        requires(!is_lock_free && is_delay_line)
    {
        const size_t cap = m_storage.capacity();
        size_t actual_idx = (m_state.write_index + cap - index) % cap;
        return m_storage.buffer[actual_idx];
    }

    /**
     * @brief Overwrite newest element without advancing write position
     * @param value New value for newest element
     *
     * Only available for SingleThreadedPolicy (HistoryBufferAccess).
     * Useful for in-place modification of current sample.
     *
     * @code{.cpp}
     * delay.push(input);
     * delay.overwrite_newest(input * 0.5);  // Modify current sample
     * @endcode
     */
    void overwrite_newest(const T& value)
        requires(!is_lock_free && is_delay_line)
    {
        m_storage.buffer[m_state.write_index] = value;
    }

    /**
     * @brief Get linearized view of buffer contents
     * @return Span ordered by AccessPattern
     *
     * Only available for SingleThreadedPolicy.
     * Returns contiguous view of buffer data in logical order:
     * - QueueAccess: [oldest → newest]
     * - HistoryBufferAccess: [newest → oldest]
     *
     * **Not Real-time Safe**: Copies data to linear buffer.
     * Use sparingly in audio processing paths.
     */
    [[nodiscard]] std::span<T> linearized_view() const
        requires(!is_lock_free)
    {
        const size_t cap = m_storage.capacity();
        const size_t count = size();

        if (m_linearized.size() < cap) {
            m_linearized.resize(cap);
        }

        if constexpr (AccessPattern::push_front) {
            for (size_t i = 0; i < count; ++i) {
                size_t idx = (m_state.write_index + cap - i) % cap;
                m_linearized[i] = m_storage.buffer[idx];
            }
        } else {
            for (size_t i = 0; i < count; ++i) {
                size_t idx = (m_state.read_index + i) % cap;
                m_linearized[i] = m_storage.buffer[idx];
            }
        }

        return { m_linearized.data(), count };
    }

    /**
     * @brief Get a linearized copy that can be modified
     * @return Mutable span ordered by AccessPattern
     *
     * Same as linearized_view(). The span is a copy: changes to it do not reach
     * the buffer.
     *
     * @code{.cpp}
     * auto history = delay.linearized_view_mut();
     * for (auto& sample : history) {
     *     sample *= 0.9;  // Apply gain reduction
     * }
     * @endcode
     */
    [[nodiscard]] std::span<T> linearized_view_mut()
        requires(!is_lock_free)
    {
        const size_t cap = m_storage.capacity();
        const size_t count = size();

        if (m_linearized.size() < cap) {
            m_linearized.resize(cap);
        }

        if constexpr (AccessPattern::push_front) {
            for (size_t i = 0; i < count; ++i) {
                size_t idx = (m_state.write_index + cap - i) % cap;
                m_linearized[i] = m_storage.buffer[idx];
            }
        } else {
            for (size_t i = 0; i < count; ++i) {
                size_t idx = (m_state.read_index + i) % cap;
                m_linearized[i] = m_storage.buffer[idx];
            }
        }

        return { m_linearized.data(), count };
    }

    /**
     * @brief Thread-safe snapshot of buffer contents
     * @return Vector copy ordered by AccessPattern
     *
     * For LockFreePolicy, call it from the consumer thread, where it is
     * consistent while the producer pushes.
     *
     * **Not Real-time Safe**: Allocates std::vector.
     *
     * For MPSCPolicy, returns an empty vector. Use pop() to drain instead;
     * a slot-by-slot index walk is not safe while producers are active.
     *
     * @code{.cpp}
     * // Lock-free queue, on the consumer thread
     * LockFreeQueue<Event, 1024> queue;
     * auto events = queue.snapshot();
     *
     * for (const auto& event : events) {
     *     write_to_disk(event);  // Can block safely
     * }
     * @endcode
     */
    [[nodiscard]] std::vector<T> snapshot() const
    {
        std::vector<T> result;

        if constexpr (is_mpsc) {
            return result;
        } else if constexpr (is_lock_free) {
            const size_t cap = m_storage.capacity();
            auto read = m_state.read_index.load(std::memory_order_acquire);
            auto write = m_state.write_index.load(std::memory_order_acquire);

            result.reserve(cap);
            while (read != write) {
                result.push_back(m_storage.buffer[read]);
                read = State::increment(read, cap);
            }
        } else {
            auto view = linearized_view();
            result.assign(view.begin(), view.end());
        }

        return result;
    }

    /**
     * @brief Check if buffer is empty
     * @return true if no elements present
     */
    [[nodiscard]] bool empty() const noexcept
    {
        if constexpr (is_mpsc) {
            const auto read = m_state.read_index.load(std::memory_order_acquire);
            return read == m_state.claim_index.load(std::memory_order_acquire);
        } else if constexpr (is_lock_free) {
            return m_state.read_index.load(std::memory_order_acquire)
                == m_state.write_index.load(std::memory_order_acquire);
        } else if constexpr (AccessPattern::push_front) {
            return m_state.count == 0;
        } else {
            return m_state.read_index == m_state.write_index;
        }
    }

    /**
     * @brief Get approximate element count
     * @return Number of elements in buffer
     *
     * For LockFreePolicy, value may be stale due to concurrent modification.
     * Use for debugging/monitoring only, not for critical logic.
     */
    [[nodiscard]] size_t size() const noexcept
    {
        const size_t cap = m_storage.capacity();

        if constexpr (is_mpsc) {
            auto read = m_state.read_index.load(std::memory_order_acquire);
            auto claim = m_state.claim_index.load(std::memory_order_acquire);
            return std::min(claim - read, cap);
        } else if constexpr (is_lock_free) {
            auto read = m_state.read_index.load(std::memory_order_acquire);
            auto write = m_state.write_index.load(std::memory_order_acquire);
            return (write >= read) ? (write - read) : (cap - read + write);
        } else if constexpr (AccessPattern::push_front) {
            return m_state.count;
        } else {
            return (m_state.write_index >= m_state.read_index)
                ? (m_state.write_index - m_state.read_index)
                : (cap - m_state.read_index + m_state.write_index);
        }
    }

    /**
     * @brief Get buffer capacity
     * @return Slots of storage. LockFreePolicy and single threaded queues hold
     *         one element fewer; MPSCPolicy and history access hold this many.
     */
    [[nodiscard]] size_t capacity() const noexcept
    {
        return m_storage.capacity();
    }

    /**
     * @brief Resize buffer capacity (DynamicStorage only)
     * @param new_capacity New maximum element count
     *
     * Preserves existing data ordered by AccessPattern. When it no longer all
     * fits, a queue keeps the oldest elements and history access the newest.
     * **Not Real-time Safe**: May trigger heap allocation.
     */
    void resize(size_t new_capacity)
        requires(is_resizable)
    {
        if (new_capacity == m_storage.capacity())
            return;

        auto current_data = snapshot();

        m_storage.resize(new_capacity);
        m_linearized.resize(new_capacity);

        m_state.read_index = 0;

        if constexpr (AccessPattern::push_front) {
            const size_t kept = std::min(current_data.size(), new_capacity);
            for (size_t i = 0; i < kept; ++i) {
                m_storage.buffer[kept - 1 - i] = current_data[i];
            }
            m_state.write_index = (kept > 0) ? kept - 1 : 0;
            m_state.count = kept;
        } else {
            const size_t kept = std::min(current_data.size(), new_capacity > 0 ? new_capacity - 1 : 0);
            for (size_t i = 0; i < kept; ++i) {
                m_storage.buffer[i] = current_data[i];
            }
            m_state.write_index = kept;
        }
    }

    /**
     * @brief Clear buffer contents and reset indices
     *
     * **Real-time Safe**: No allocations, just resets atomic indices.
     */
    void reset() noexcept
    {
        if constexpr (is_mpsc) {
            m_state.claim_index.store(0, std::memory_order_release);
            m_state.read_index.store(0, std::memory_order_release);
            for (auto& f : m_state.ready_flags)
                f.store(false, std::memory_order_release);
        } else if constexpr (is_lock_free) {
            m_state.write_index.store(0, std::memory_order_release);
            m_state.read_index.store(0, std::memory_order_release);
        } else {
            m_state.write_index = 0;
            m_state.read_index = 0;
            m_state.count = 0;
        }
    }

private:
    [[nodiscard]] bool push_lockfree(const T& value) noexcept
    {
        const size_t cap = m_storage.capacity();
        auto write = m_state.write_index.load(std::memory_order_relaxed);
        auto next_write = State::increment(write, cap);

        if (next_write == m_state.read_index.load(std::memory_order_acquire)) {
            return false;
        }

        m_storage.buffer[write] = value;
        m_state.write_index.store(next_write, std::memory_order_release);

        return true;
    }

    [[nodiscard]] std::optional<T> pop_lockfree() noexcept
    {
        auto read = m_state.read_index.load(std::memory_order_relaxed);

        if (read == m_state.write_index.load(std::memory_order_acquire)) {
            return std::nullopt;
        }

        T value = std::move(m_storage.buffer[read]);
        m_state.read_index.store(
            State::increment(read, m_storage.capacity()),
            std::memory_order_release);

        return value;
    }

    [[nodiscard]] bool push_singlethread(const T& value) noexcept
    {
        const size_t cap = m_storage.capacity();

        if constexpr (AccessPattern::push_front) {
            if (cap == 0) {
                return false;
            }
            m_state.write_index = State::increment(m_state.write_index, cap);
            m_storage.buffer[m_state.write_index] = value;
            m_state.count = std::min(m_state.count + 1, cap);
        } else {
            auto next_write = State::increment(m_state.write_index, cap);
            if (next_write == m_state.read_index) {
                return false;
            }
            m_storage.buffer[m_state.write_index] = value;
            m_state.write_index = next_write;
        }

        return true;
    }

    [[nodiscard]] std::optional<T> pop_singlethread() noexcept
    {
        if constexpr (AccessPattern::push_front) {
            if (m_state.count == 0) {
                return std::nullopt;
            }
            const size_t cap = m_storage.capacity();
            const size_t oldest = (m_state.write_index + cap - m_state.count + 1) % cap;
            --m_state.count;
            return std::move(m_storage.buffer[oldest]);
        } else {
            if (m_state.read_index == m_state.write_index) {
                return std::nullopt;
            }

            T value = std::move(m_storage.buffer[m_state.read_index]);
            m_state.read_index = State::increment(m_state.read_index, m_storage.capacity());

            return value;
        }
    }

    [[nodiscard]] bool push_mpsc(const T& value) noexcept
    {
        const size_t cap = m_storage.capacity();

        for (;;) {
            const size_t read = m_state.read_index.load(std::memory_order_acquire);
            size_t claim = m_state.claim_index.load(std::memory_order_relaxed);

            if (claim - read >= cap)
                return false;

            if (!m_state.claim_index.compare_exchange_weak(claim, claim + 1, std::memory_order_relaxed))
                continue;

            const size_t slot = claim & (cap - 1);
            m_storage.buffer[slot] = value;
            m_state.ready_flags[slot].store(true, std::memory_order_release);

            return true;
        }
    }

    [[nodiscard]] std::optional<T> pop_mpsc() noexcept
    {
        const size_t read = m_state.read_index.load(std::memory_order_relaxed);
        const size_t slot = read & (m_storage.capacity() - 1);

        if (!m_state.ready_flags[slot].load(std::memory_order_acquire))
            return std::nullopt;

        T value = std::move(m_storage.buffer[slot]);

        m_state.ready_flags[slot].store(false, std::memory_order_release);
        m_state.read_index.store(read + 1, std::memory_order_release);

        return value;
    }

    StoragePolicy m_storage;
    State m_state;
    mutable std::vector<T> m_linearized;
};

/**
 * @brief Lock-free SPSC queue with fixed capacity.
 * @tparam T Element type
 * @tparam Capacity Buffer size (power of 2)
 *
 * @code{.cpp}
 * LockFreeQueue<InputValue, 4096> input_queue;
 *
 * input_queue.push(event);
 *
 * while (auto event = input_queue.pop()) {
 *     process_event(*event);
 * }
 * @endcode
 */
template <typename T, size_t Capacity>
using LockFreeQueue = RingBuffer<T,
    FixedStorage<T, Capacity>,
    LockFreePolicy,
    QueueAccess>;

/**
 * @brief Type alias: Lock-free MPSC queue with fixed capacity.
 * @tparam T        Element type.
 * @tparam Capacity Buffer size (must be power of 2).
 *
 * Multiple concurrent producers, single consumer. Each producer claims a
 * slot atomically; the consumer reads in claim order. Use for any context
 * where multiple threads or RT callers write to a single draining worker.
 */
template <typename T, size_t Capacity>
using MPSCQueue = RingBuffer<T,
    FixedStorage<T, Capacity>,
    MPSCPolicy,
    QueueAccess>;

/**
 * @brief Type alias: Single-threaded FIFO queue with fixed capacity
 * @tparam T Element type
 * @tparam Capacity Buffer size (must be power of 2)
 *
 * For non-concurrent queue usage with compile-time capacity.
 */
template <typename T, size_t Capacity>
using FixedQueue = RingBuffer<T,
    FixedStorage<T, Capacity>,
    SingleThreadedPolicy,
    QueueAccess>;

/**
 * @brief Type alias: Resizable FIFO queue (non-concurrent)
 * @tparam T Element type
 *
 * For non-concurrent queue usage with runtime capacity.
 */
template <typename T>
using DynamicQueue = RingBuffer<T,
    DynamicStorage<T>,
    SingleThreadedPolicy,
    QueueAccess>;

} // namespace MayaFlux::Memory
