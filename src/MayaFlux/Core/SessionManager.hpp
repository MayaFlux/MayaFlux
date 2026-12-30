#pragma once

namespace MayaFlux::Vruta {
class TaskScheduler;
class EventManager;
class Routine;
class Event;
}
namespace MayaFlux::Nodes {
class NodeGraphManager;
class Node;
}
namespace MayaFlux::Nodes::Network {
class NodeNetwork;
}
namespace MayaFlux::Nodes::Input {
class InputNode;
}
namespace MayaFlux::Buffers {
class BufferManager;
class AudioBuffer;
class VKBuffer;
}
namespace MayaFlux::Nexus {
class Gallery;
class Fabric;
class Tapestry;
}
namespace MayaFlux::IO {
class IOManager;
}

namespace MayaFlux::Core {

class Window;
class WindowManager;
class InputManager;

/**
 * @brief One registration: an object, and where in its manager when it can be in several places.
 *
 * where is a token in the high half and a channel in the low half, the id of an entity, an
 * Expanse, a recording or a reader, or 0.
 */
template <typename T>
struct Registered {
    std::weak_ptr<T> object;
    uint64_t where {};

    /** @brief The token it is registered under, for a node, a network or a buffer. */
    template <typename Token>
    [[nodiscard]] Token token() const { return static_cast<Token>(where >> 32U); }

    /** @brief The channel it is on, for a node, an audio buffer or a listener. */
    [[nodiscard]] uint32_t channel() const { return static_cast<uint32_t>(where); }
};

/** @brief Everything that can be registered, a list for each kind, in the order it was found. */
struct Registrations {
    template <typename T>
    using List = std::vector<Registered<T>>;

    List<Vruta::Event> events;
    List<Vruta::Routine> tasks;
    List<Nodes::Input::InputNode> inputs;
    List<Nexus::Fabric> entities;
    List<Nexus::Fabric> expanses;
    List<Nexus::Fabric> fabrics;
    List<Nexus::Tapestry> tapestries;
    List<Nodes::Node> nodes;
    List<Nodes::Network::NodeNetwork> networks;
    List<Buffers::AudioBuffer> listeners;
    List<Buffers::AudioBuffer> audio_buffers;
    List<Buffers::VKBuffer> graphics_buffers;
    List<Window> windows;
    List<void> audio_captures;
    List<void> video_captures;
    List<void> volume_captures;
    List<void> spatial_captures;
    List<void> video_readers;
    List<void> cameras;
    List<void> stored;
    List<void> states;

    /** @brief Every list, for what is done to each of them alike. */
    auto lists()
    {
        return std::tie(events, tasks, inputs, entities, expanses, fabrics, tapestries, nodes, networks, listeners,
            audio_buffers, graphics_buffers, windows, audio_captures, video_captures, volume_captures,
            spatial_captures, video_readers, cameras, stored, states);
    }

    auto lists() const
    {
        return std::tie(events, tasks, inputs, entities, expanses, fabrics, tapestries, nodes, networks, listeners,
            audio_buffers, graphics_buffers, windows, audio_captures, video_captures, volume_captures,
            spatial_captures, video_readers, cameras, stored, states);
    }

    /** @brief How many there are of every kind together. */
    [[nodiscard]] size_t size() const
    {
        return std::apply([](const auto&... list) { return (list.size() + ...); }, lists());
    }
};

/**
 * @class Session
 * @brief Code to run, and what was registered while the session was open, listed by kind.
 *
 * It does nothing by itself and keeps nothing it lists alive. SessionManager runs the code,
 * fills the lists and releases what they list.
 */
class MAYAFLUX_API Session {
public:
    /** @param name For telling sessions apart. Need not be unique. */
    explicit Session(std::string name = {})
        : m_name(std::move(name))
    {
    }

    [[nodiscard]] const std::string& name() const { return m_name; }

    /**
     * @brief Add a function to the code of this session, after what is there
     *
     * Adding runs nothing: SessionManager::run() does, also for one added while the rest is
     * running. A function cannot be taken out again, only the whole session removed.
     *
     * It is kept, so capture by value and nothing that goes out of scope. Each run calls a copy,
     * so what a mutable lambda captured by value is as it was when added. A static local is not.
     * Capture no pointer to this session: it would keep itself alive. While the function runs,
     * SessionManager::active_session() is this session.
     */
    void add(std::function<void()> code)
    {
        if (code) {
            m_code.push_back(std::move(code));
        }
    }

    /** @brief The first function that has not run since the last release, or an empty one. */
    [[nodiscard]] std::function<void()> next() const
    {
        return m_ran < m_code.size() ? m_code[m_ran] : std::function<void()> {};
    }

    /** @brief Count what next() returns as run. */
    void advance() { m_ran = std::min<size_t>(m_ran + 1, m_code.size()); }

    /** @brief Count all of the code as not run. */
    void rewind() { m_ran = 0; }

    /** @brief Let go of all of the code. */
    void drop_code()
    {
        m_ran = 0;
        const auto dropped = std::exchange(m_code, {});
    }

    /**
     * @brief What a release goes by: all it was found to register, also what has ended since
     *
     * What is new in an open session is listed when one is opened or closed next. For what it has
     * now ask SessionManager::registered().
     */
    [[nodiscard]] const Registrations& contents() const { return m_contents; }

    /** @brief How many registrations contents() lists. */
    [[nodiscard]] size_t size() const { return m_contents.size(); }

    /** @brief How many functions it has. */
    [[nodiscard]] size_t code_size() const { return m_code.size(); }

    /** @brief How many of them have run since the last release. */
    [[nodiscard]] size_t code_ran() const { return m_ran; }

    /** @brief List these too, after what is listed. */
    void list(const Registrations& more)
    {
        auto held = m_contents.lists();
        const auto added = more.lists();
        [&]<size_t... I>(std::index_sequence<I...>) {
            (std::get<I>(held).insert(std::get<I>(held).end(), std::get<I>(added).begin(), std::get<I>(added).end()), ...);
        }(std::make_index_sequence<std::tuple_size_v<decltype(held)>> {});
    }

    /** @brief List @p contents instead. @return What was listed. */
    Registrations exchange(Registrations contents = {}) { return std::exchange(m_contents, std::move(contents)); }

private:
    std::string m_name;
    std::vector<std::function<void()>> m_code;
    size_t m_ran {}; ///< How many of m_code have run since the last release.
    Registrations m_contents;
};

/**
 * @class SessionManager
 * @brief Finds out what is registered while a session is open, and releases it again.
 *
 * What counts is what reaches a manager, the persistent store or state<T>(), whichever code or
 * thread sent it there: nodes, networks, buffers, tasks, events, windows, Nexus objects, input
 * nodes, recordings. What was there before is not the session's and is never touched. The other
 * managers know nothing of sessions.
 *
 * Sessions nest: what is registered belongs to the one opened last, and when that is closed the
 * one before it goes on.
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
     * Another one that is open goes on when this one is closed. One made elsewhere is kept here
     * from now on.
     */
    void open(const std::shared_ptr<Session>& session);

    /** @brief Stop adding to a session. What it has keeps running, and it can be opened again to add more. */
    void close(const std::shared_ptr<Session>& session);

    /**
     * @brief Run the code of a session that has not run since its last release, in the order it was added
     *
     * The session is open while each function runs, and so is closed afterwards what the function
     * opened and left open. Does nothing when all of it has run, or when called from its own code.
     *
     * When a function throws, what it registered is released and the exception carries on. The
     * functions before it keep running, and it runs again the next time.
     */
    void run(const std::shared_ptr<Session>& session);

    /**
     * @brief Remove everything a session has, as End() does for the whole program
     *
     * Closes it first when it is open. It is kept with its code, which can run again. The graphics
     * thread closes its windows at the next frame. Their titles are free at once.
     */
    void release(const std::shared_ptr<Session>& session);

    /** @brief Release every session kept here, the last one first. What is outside any session stays. */
    void release_all();

    /**
     * @brief Release a session, let go of its code and keep it here no longer
     *
     * Remove a session with code that Lila compiled before the interpreter goes.
     */
    void remove(const std::shared_ptr<Session>& session);

    /** @brief The session opened last that is still open, or null. */
    [[nodiscard]] std::shared_ptr<Session> active_session() const
    {
        return m_open.empty() ? nullptr : m_open.back().session;
    }

    /** @brief The sessions that are open, the one opened last at the back. One opened twice is there twice. */
    [[nodiscard]] std::vector<std::shared_ptr<Session>> open_sessions() const;

    /** @brief Every session kept here, in the order they came. */
    [[nodiscard]] const std::vector<std::shared_ptr<Session>>& all_sessions() const { return m_sessions; }

    /**
     * @brief Everything registered now, by a session or not
     *
     * It is held weakly, as in all that is returned here. A buffer that its root has not taken up
     * yet is not in it.
     */
    [[nodiscard]] Registrations registered() const;

    /** @brief What a session has now: what it registered, open or not, without what has ended or was removed. */
    [[nodiscard]] Registrations registered(const std::shared_ptr<Session>& session) const;

    /** @brief What is registered now and belongs to no session. */
    [[nodiscard]] Registrations outside() const;

    /**
     * @brief The sessions that have an object now, whatever kind it is
     *
     * Several for a node that one session put on one channel and another on a second, or for a
     * Fabric that each added an entity to. None for what is outside any session.
     */
    [[nodiscard]] std::vector<std::shared_ptr<Session>> sessions_with(const std::shared_ptr<const void>& object) const;

private:
    struct Opened {
        std::shared_ptr<Session> session;
        uint64_t id {};
    };

    /** @brief registered(), once every buffer root has taken up what was added to it. */
    [[nodiscard]] Registrations registered_settled() const;

    /** @brief What a session registered, with what is new in @p now when it is the one opened last. */
    [[nodiscard]] Registrations registered_by(const std::shared_ptr<Session>& session, const Registrations& now) const;

    /** @brief Keep a session here unless it is. */
    void keep(const std::shared_ptr<Session>& session);

    /** @brief List what is new since the last call in the session opened last. */
    void settle_open();

    /** @brief Open a session once more. @return Which opening it is. */
    uint64_t push(const std::shared_ptr<Session>& session);

    /** @brief End an opening, if it has not ended, and those made after it. */
    void pop(uint64_t id);

    /** @brief Remove what is listed from the managers and the store. */
    void remove_registrations(const Registrations& held);

    std::weak_ptr<Vruta::TaskScheduler> m_scheduler;
    std::weak_ptr<Vruta::EventManager> m_events;
    std::weak_ptr<Nodes::NodeGraphManager> m_nodes;
    std::weak_ptr<Buffers::BufferManager> m_buffers;
    std::weak_ptr<Nexus::Gallery> m_gallery;
    std::weak_ptr<WindowManager> m_windows;
    std::weak_ptr<InputManager> m_input;
    std::weak_ptr<IO::IOManager> m_io;

    std::vector<std::shared_ptr<Session>> m_sessions;
    std::vector<Opened> m_open; ///< The one opened last is at the back.
    std::vector<std::shared_ptr<Session>> m_running; ///< Whose code is being run. A release takes it out.
    Registrations m_before; ///< What was registered when a session was last opened, closed or released.
    uint64_t m_last_id {};
};

} // namespace MayaFlux::Core
