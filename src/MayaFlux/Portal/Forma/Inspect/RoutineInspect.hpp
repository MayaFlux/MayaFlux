#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file RoutineInspect.hpp
 * @brief Where a chain or a pattern is, and all the tasks of a scheduler.
 */

namespace MayaFlux::Vruta {
class Routine;
class TaskScheduler;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief The steps of an EventChain or the gaps of a Kriya::pattern(), with the one it is at marked.
 *
 * A step says what it waits for before it runs. The lanes of a parallel() or a fork() leave the step that starts
 * them, and those of a parallel() meet at the step that waits for them. Lanes are there from their first start on.
 * The gaps are those of a list, or of the array a function returned last. Empty for any other routine. The first 64 only.
 */
[[nodiscard]] MAYAFLUX_API Diagram routine_diagram(const std::shared_ptr<Vruta::Routine>& routine);

/**
 * @brief What a routine keeps, as a tree.
 *
 * A chain has its step, its pass and routine_diagram(). A pattern has its step, its last value, its wait and its gaps, and
 * where the value is one number a trace of those seen while this is shown. That of a started reflow is reflow_tree(), and that of
 * a running pipeline pipeline_tree(), chimera_tree() or, beside its pipeline, earshot_tree(). Any other has the members of
 * each struct with MF_DESCRIBE it was given with set_state(). The routine is held weakly and not run for it.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree routine_tree(const std::shared_ptr<Vruta::Routine>& routine);

/**
 * @brief A TaskScheduler as a tree: how many tasks each token has, and routine_tree() of those that keep something.
 *
 * Each has the action "open", which inspects it in a window of its own. The lanes of a chain are in its diagram and not
 * listed again. The counts are of every task, those that Forma runs for its views included. The scheduler and its
 * tasks are held weakly. The tree goes stale when one that is listed starts or ends. The first 64 are listed.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree tasks_tree(const std::shared_ptr<Vruta::TaskScheduler>& scheduler);

} // namespace MayaFlux::Portal::Forma
