#pragma once

#include "MayaFlux/Transitive/Facet/Accessor.hpp"

/**
 * @file EventInspect.hpp
 * @brief What an event listens to, and all the events of a manager by what wakes them.
 */

namespace MayaFlux::Vruta {
class Event;
class EventManager;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief What an event listens to, as a tree.
 *
 * A handler of a key, the mouse or a window has its window and which event, key, button and modifiers it waits for. One of a
 * BroadcastSource or a NetworkSource has the type it is sent and whether it chooses among them. Any other has the members of each
 * struct with MF_DESCRIBE it was given with set_state(). The event is held weakly and nothing is done when it fires.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree event_tree(const std::shared_ptr<Vruta::Event>& event);

/**
 * @brief An EventManager as a tree: each window and each source with what listens to it.
 *
 * A window is headed by its title and has a row for each handler: the event it waits for, with its key or button and modifiers. One of
 * mouse_dragged() is a drag with its button. A source has the type it sends and a row for
 * each listener. A BroadcastSource reaches one listener only, so more than one there is a mistake. The events Forma and Nexus add are here as well.
 *
 * Events that keep something else are listed with it, and those that keep nothing are counted. The manager and its events are held
 * weakly. The tree goes stale when an event is added, starts or goes.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree events_tree(const std::shared_ptr<Vruta::EventManager>& manager);

} // namespace MayaFlux::Portal::Forma
