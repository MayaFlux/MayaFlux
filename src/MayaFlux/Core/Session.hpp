#pragma once

namespace MayaFlux::Vruta {
class Routine;
class Event;
}
namespace MayaFlux::Nodes {
class Node;
}
namespace MayaFlux::Nodes::Network {
class NodeNetwork;
}
namespace MayaFlux::Nodes::Input {
class InputNode;
}
namespace MayaFlux::Buffers {
class AudioBuffer;
class VKBuffer;
}
namespace MayaFlux::Nexus {
class Fabric;
class Tapestry;
}

namespace MayaFlux::Core {

class Window;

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
};

/**
 * @class Session
 * @brief What was registered in one stretch of a program, listed by kind.
 *
 * Only the lists: it keeps nothing alive and does nothing by itself. SessionManager fills it
 * and releases what it lists.
 */
class MAYAFLUX_API Session {
public:
    /** @param name For telling sessions apart. Need not be unique. */
    explicit Session(std::string name = {})
        : m_name(std::move(name))
    {
    }

    [[nodiscard]] const std::string& name() const { return m_name; }

    [[nodiscard]] const Registrations& contents() const { return m_contents; }

    /** @brief How many registrations it lists. */
    [[nodiscard]] size_t size() const
    {
        return std::apply([](const auto&... list) { return (list.size() + ...); }, m_contents.lists());
    }

    /** @brief List these too, after what is listed. */
    void add(const Registrations& more)
    {
        auto held = m_contents.lists();
        const auto added = more.lists();
        [&]<size_t... I>(std::index_sequence<I...>) {
            (std::get<I>(held).insert(std::get<I>(held).end(), std::get<I>(added).begin(), std::get<I>(added).end()), ...);
        }(std::make_index_sequence<std::tuple_size_v<decltype(held)>> {});
    }

    /** @brief Hand over everything listed, leaving the session empty. */
    [[nodiscard]] Registrations take() { return std::exchange(m_contents, {}); }

private:
    std::string m_name;
    Registrations m_contents;
};

} // namespace MayaFlux::Core
