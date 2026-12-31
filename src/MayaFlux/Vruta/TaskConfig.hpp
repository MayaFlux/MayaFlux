#pragma once

namespace MayaFlux::Vruta {

/**
 * @struct TaskConfig
 * @brief What the scheduler does with a task. How the task runs is the routine's own.
 *
 * @code
 * scheduler->add_task(routine, { .name = "drift" });
 * scheduler->add_task(routine, { .name = "ripple", .subject = reflow });
 * @endcode
 */
struct TaskConfig {
    std::string name; ///< Empty generates one. A name in use replaces that task.
    bool initialize {}; ///< Set up the routine's state now instead of when it first runs.
    std::shared_ptr<void> subject; ///< What the task runs for, held until the task is gone.
};

} // namespace MayaFlux::Vruta
