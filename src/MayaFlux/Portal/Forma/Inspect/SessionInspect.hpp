#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file SessionInspect.hpp
 * @brief What a session has, from its nodes to its channels and windows.
 */

namespace MayaFlux::Core {
struct Registrations;
class Session;
class SessionManager;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief The nodes, networks and buffers of a list, up to the channels they sound on and the windows and images they are drawn into.
 *
 * What fills a buffer is joined to it, registered or not. A wire to a channel has the weight there while it is routed for a buffer,
 * and says "not sent" for what is left out of the sum. The first 64 only, and no buffer of Forma's.
 * @param has As SessionManager gives them, also those of outside() or registered().
 */
[[nodiscard]] MAYAFLUX_API Diagram session_diagram(const Core::Registrations& has);

/**
 * @brief A session as a tree: whether it is open, how much of its code has run, session_diagram(), and how many it has of each kind.
 *
 * Its networks, nodes, buffers and the tasks that keep something are listed, each with the action "open", and so are the members of
 * each state<T>() with MF_DESCRIBE. Its events are listed by what they listen to, as in events_tree(). Of every other kind there is the count. A kind it has none of is left out, and
 * what counts is what is registered now and not what a release goes by.
 *
 * The manager is asked once a frame. It and the session are held weakly. The tree goes stale when something listed comes or goes.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree session_tree(
    const std::shared_ptr<Core::SessionManager>& sessions, const std::shared_ptr<Core::Session>& session);

} // namespace MayaFlux::Portal::Forma
