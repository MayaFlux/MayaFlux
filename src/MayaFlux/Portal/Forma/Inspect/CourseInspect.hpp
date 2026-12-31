#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file CourseInspect.hpp
 * @brief Where a course is in its source, and the courses of a reflow.
 */

namespace MayaFlux::Kriya {
class Course;
struct ReflowState;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief A course as a tree: what it does, its time in its range and as a trace, its frame, its weight, and its markers.
 *
 * The trace has the times seen while this is shown, so a loop is a saw and a ping-pong a zigzag. Below are its
 * CourseControls and its CoursePlayback. Nothing here can be set. The course is not advanced for it and is held weakly. The tree
 * goes stale when a marker is added or removed, and when it begins or ends to follow another course.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree course_tree(const std::shared_ptr<Kriya::Course>& course);

/**
 * @brief The courses of a reflow, those they follow, and what they are read into.
 *
 * Each draws the times seen while this is shown, and is marked while it moves and counts: neither paused nor finished, with a
 * weight above zero. A wire from a course to one that follows it has the offset. Those outside the reflow are here as well.
 */
[[nodiscard]] MAYAFLUX_API Diagram reflow_diagram(const Kriya::ReflowState& state);

/**
 * @brief A reflow as a tree: its counts, reflow_diagram(), its controls, and course_tree() of each course.
 *
 * It is named by the type of its frames, as in "Reflow of VolumeData".
 *
 * Each course has the action "open", which inspects it in a window of its own. The tree goes stale when a course is
 * added or removed.
 * @param read Reflow::state(), or nothing once the reflow is gone. It must not keep the reflow alive.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree reflow_tree(std::function<std::optional<Kriya::ReflowState>()> read);

} // namespace MayaFlux::Portal::Forma
