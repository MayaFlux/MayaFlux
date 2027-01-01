#pragma once

namespace MayaFlux::Core {

/// Upper bound on distinct queues: graphics, compute and transfer.
inline constexpr uint32_t k_max_timelines = 3;

/**
 * @enum SubmitMode
 * @brief How a helper submits the commands it records.
 *
 * IMMEDIATE submits and waits. DEFERRED records into a batch that a flush or a
 * window's present submit submits. ASYNC submits at once and does not wait; later
 * work on the queue is ordered after it.
 */
enum class SubmitMode : uint8_t {
    IMMEDIATE,
    DEFERRED,
    ASYNC
};

/**
 * @struct TimelinePoint
 * @brief Completion token of one submission: a value on one queue's timeline
 *
 * A value of 0 means no submission (a failed submit or nothing pending).
 */
struct TimelinePoint {
    uint32_t timeline {};
    uint64_t value {};

    [[nodiscard]] explicit operator bool() const { return value != 0; }
    [[nodiscard]] bool operator==(const TimelinePoint&) const = default;
};

/**
 * @struct TimelineSnapshot
 * @brief Values on every timeline that must complete, indexed by timeline
 *
 * A zero entry means no dependency on that timeline. A single point converts
 * implicitly, so APIs that take a snapshot also accept one point.
 */
struct TimelineSnapshot {
    std::array<uint64_t, k_max_timelines> values {};

    TimelineSnapshot() = default;

    TimelineSnapshot(TimelinePoint point)
    {
        if (point.timeline < k_max_timelines) {
            values[point.timeline] = point.value;
        }
    }
};

} // namespace MayaFlux::Core
