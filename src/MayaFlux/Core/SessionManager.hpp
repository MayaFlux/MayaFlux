#pragma once

#include "Session.hpp"

namespace MayaFlux::Vruta {
class TaskScheduler;
class EventManager;
}
namespace MayaFlux::Nodes {
class NodeGraphManager;
}
namespace MayaFlux::Buffers {
class BufferManager;
}
namespace MayaFlux::Nexus {
class Gallery;
}
namespace MayaFlux::IO {
class IOManager;
}

namespace MayaFlux::Core {

class WindowManager;
class InputManager;

/**
 * @class SessionManager
 * @brief Finds out what is registered while a session is open, and releases it again.
 *
 * What counts is what reaches a manager, the persistent store or state<T>(), whichever code or
 * thread sent it there: nodes, networks, buffers, tasks, events, windows, Nexus objects, input
 * nodes, recordings. What was there before is not the session's and is never touched. The other
 * managers know nothing of sessions.
 *
 * Call it from one thread at a time.
 */
class MAYAFLUX_API SessionManager {
public:
    /** @brief Sessions over these managers. Any may be null, and is then left out. None is kept alive. */
    SessionManager(
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        const std::shared_ptr<Vruta::EventManager>& events,
        const std::shared_ptr<Nodes::NodeGraphManager>& nodes,
        const std::shared_ptr<Buffers::BufferManager>& buffers,
        const std::shared_ptr<Nexus::Gallery>& gallery = nullptr,
        const std::shared_ptr<WindowManager>& windows = nullptr,
        const std::shared_ptr<InputManager>& input = nullptr,
        const std::shared_ptr<IO::IOManager>& io = nullptr);

    /** @brief Leaves everything registered as it is. */
    ~SessionManager();

    SessionManager(const SessionManager&) = delete;
    SessionManager& operator=(const SessionManager&) = delete;
    SessionManager(SessionManager&&) = delete;
    SessionManager& operator=(SessionManager&&) = delete;

    /** @brief Make a session with nothing in it, kept here. */
    [[nodiscard]] std::shared_ptr<Session> create_session(std::string name = {});

    /**
     * @brief From now on, what is registered is this session's
     *
     * Another one that is open is closed first. One made elsewhere is kept here from now on.
     */
    void open(const std::shared_ptr<Session>& session);

    /** @brief Stop adding to a session. What it has keeps running, and it can be opened again to add more. */
    void close(const std::shared_ptr<Session>& session);

    /**
     * @brief Remove everything a session has, as End() does for the whole program
     *
     * Closes it first when it is open. It is kept, empty, and can be opened again. The graphics
     * thread closes its windows at the next frame. Their titles are free at once.
     */
    void release(const std::shared_ptr<Session>& session);

    /** @brief The session that is open, or null. */
    [[nodiscard]] std::shared_ptr<Session> active_session() const { return m_active; }

    /** @brief Every session kept here, in the order they came. */
    [[nodiscard]] const std::vector<std::shared_ptr<Session>>& all_sessions() const { return m_sessions; }

private:
    [[nodiscard]] Registrations registered() const;

    std::weak_ptr<Vruta::TaskScheduler> m_scheduler;
    std::weak_ptr<Vruta::EventManager> m_events;
    std::weak_ptr<Nodes::NodeGraphManager> m_nodes;
    std::weak_ptr<Buffers::BufferManager> m_buffers;
    std::weak_ptr<Nexus::Gallery> m_gallery;
    std::weak_ptr<WindowManager> m_windows;
    std::weak_ptr<InputManager> m_input;
    std::weak_ptr<IO::IOManager> m_io;

    std::vector<std::shared_ptr<Session>> m_sessions;
    std::shared_ptr<Session> m_active;
    Registrations m_before; ///< What was registered when the active session was opened.
};

} // namespace MayaFlux::Core
