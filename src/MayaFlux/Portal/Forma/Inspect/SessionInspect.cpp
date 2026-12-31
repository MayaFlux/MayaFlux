#include "SessionInspect.hpp"

#include "Listed.hpp"
#include "NetworkInspect.hpp"
#include "NodeInspect.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/Forma/FormaBuffer.hpp"
#include "MayaFlux/Core/SessionManager.hpp"
#include "MayaFlux/Nodes/Network/NodeNetwork.hpp"
#include "MayaFlux/Transitive/Memory/Persist.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"
#include "MayaFlux/Vruta/Routine.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    using Core::Registrations;
    using Core::Session;
    using Core::SessionManager;

    constexpr size_t k_drawn = 64;
    constexpr char k_channels {}; ///< What the boxes of the channels stand for

    /** Each object of a list that is still there, once. */
    template <typename T>
    std::vector<std::shared_ptr<T>> objects_of(const Registrations::List<T>& list)
    {
        std::vector<std::shared_ptr<T>> out;
        std::set<const void*> told;
        for (const auto& entry : list) {
            if (auto object = entry.object.lock(); object && told.insert(object.get()).second)
                out.push_back(std::move(object));
        }
        return out;
    }

    std::vector<std::shared_ptr<Buffers::VKBuffer>> drawn_of(const Registrations& has)
    {
        auto buffers = objects_of(has.graphics_buffers);
        std::erase_if(buffers, [](const auto& buffer) { return std::dynamic_pointer_cast<Buffers::FormaBuffer>(buffer) != nullptr; });
        return buffers;
    }

    std::vector<std::pair<std::string_view, size_t>> counts_of(const Registrations& has)
    {
        return {
            { "networks", objects_of(has.networks).size() },
            { "nodes", objects_of(has.nodes).size() },
            { "audio buffers", objects_of(has.audio_buffers).size() },
            { "input listeners", objects_of(has.listeners).size() },
            { "graphics buffers", drawn_of(has).size() },
            { "windows", objects_of(has.windows).size() },
            { "tasks", objects_of(has.tasks).size() },
            { "events", objects_of(has.events).size() },
            { "input nodes", objects_of(has.inputs).size() },
            { "tapestries", objects_of(has.tapestries).size() },
            { "fabrics", objects_of(has.fabrics).size() },
            { "entities", has.entities.size() },
            { "expanses", has.expanses.size() },
            { "audio captures", has.audio_captures.size() },
            { "video captures", has.video_captures.size() },
            { "volume captures", has.volume_captures.size() },
            { "spatial captures", has.spatial_captures.size() },
            { "video readers", has.video_readers.size() },
            { "cameras", has.cameras.size() },
            { "stored", has.stored.size() },
            { "states", has.states.size() },
        };
    }

    /** What the session has now, read once for all rows. */
    struct Now {
        Registrations has;
        std::vector<std::pair<std::string_view, size_t>> counts;
        size_t code {};
        size_t ran {};
        bool open {};
        bool takes {}; ///< Whether what is registered next is its own
    };

    using NowPtr = std::shared_ptr<const Now>;
    using Shape = std::vector<std::pair<const void*, uint64_t>>;

    /** Everything a change of which makes another tree. */
    Shape shape_of(const Now& now)
    {
        Shape out;
        for (const auto& [name, count] : now.counts)
            out.emplace_back(nullptr, count > 0);
        const auto add = [&out](const auto& objects) {
            for (const auto& object : objects)
                out.emplace_back(object.get(), 0);
        };
        add(objects_of(now.has.networks));
        add(objects_of(now.has.nodes));
        for (const auto& entry : now.has.audio_buffers)
            out.emplace_back(entry.object.lock().get(), entry.where);
        add(drawn_of(now.has));
        add(internal::worth_listing(objects_of(now.has.tasks)));
        add(objects_of(now.has.states));
        const auto events = internal::shape_of_events(objects_of(now.has.events));
        out.insert(out.end(), events.begin(), events.end());
        return out;
    }

    /** An audio buffer with how much of it each channel the session put it on is sent. */
    AccessorTree listed_on(const std::shared_ptr<Buffers::AudioBuffer>& buffer, const Registrations& has)
    {
        AccessorTree tree { .name = Reflect::short_dynamic_type_name(*buffer), .key = buffer.get() };
        for (const auto& entry : has.audio_buffers) {
            if (entry.object.lock() != buffer)
                continue;
            internal::add_row<Buffers::AudioBuffer>(tree, buffer, std::format("channel {}", entry.channel()),
                [channel = entry.channel()](const Buffers::AudioBuffer& of) {
                    if (of.is_internal_only())
                        return std::string("not sent");
                    const std::string weight = internal::weight_said(of, channel);
                    return weight.empty() ? std::string("whole") : "at " + weight;
                });
        }
        tree.add(internal::opening(buffer));
        return tree;
    }

    /** The members of each state of the session that has some to show. */
    void add_states(AccessorTree& tree, const Registrations& has)
    {
        const auto own = objects_of(has.states);
        AccessorTree all { .name = "states" };
        for (const auto& held : MayaFlux::internal::held_states()) {
            if (held.describe && std::ranges::contains(own, held.object))
                held.describe(held.object, &all.trees.emplace_back());
        }
        if (!all.trees.empty())
            tree.trees.push_back(std::move(all));
    }

}

Diagram session_diagram(const Registrations& has)
{
    using Nodes::ProcessingToken;

    Diagram diagram;
    const auto join = [&diagram](size_t box, uint32_t channel, std::string said) {
        diagram.join(box, diagram.box({ .of = &k_channels, .at = channel, .name = std::format("channel {}", channel) }), std::move(said));
    };

    std::set<const void*> drawn;
    const auto fits = [&drawn](const auto& object) {
        if (!object || (!drawn.contains(object.get()) && drawn.size() >= k_drawn))
            return false;
        drawn.insert(object.get());
        return true;
    };

    for (const auto& network : objects_of(has.networks)) {
        if (!fits(network))
            continue;
        const size_t box = add_network(diagram, network);
        const bool sent = network->get_output_mode() != Nodes::Network::OutputMode::AUDIO_COMPUTE;
        for (const uint32_t channel : network->get_registered_channels())
            join(box, channel, sent ? "" : "not sent");
    }
    for (const auto& entry : has.nodes) {
        const auto node = entry.object.lock();
        if (!fits(node))
            continue;
        const size_t box = add_modulators(diagram, node);
        if (entry.token<ProcessingToken>() == ProcessingToken::AUDIO_RATE)
            join(box, entry.channel(), node->is_output_excluded_from_graph() ? "not sent" : "");
    }
    for (const auto& entry : has.audio_buffers) {
        const auto buffer = entry.object.lock();
        if (fits(buffer))
            join(internal::add_filled(diagram, buffer), entry.channel(), buffer->is_internal_only() ? "not sent" : internal::weight_said(*buffer, entry.channel()));
    }
    for (const auto& buffer : drawn_of(has)) {
        if (fits(buffer))
            internal::add_filled(diagram, buffer);
    }
    return diagram;
}

AccessorTree session_tree(const std::shared_ptr<SessionManager>& sessions, const std::shared_ptr<Session>& session)
{
    if (!sessions || !session)
        return {};

    const auto read = [manager = std::weak_ptr<SessionManager>(sessions), weak = std::weak_ptr<Session>(session)]() -> std::optional<NowPtr> {
        const auto from = manager.lock();
        const auto held = weak.lock();
        if (!from || !held)
            return std::nullopt;
        auto now = std::make_shared<Now>(Now {
            .has = from->registered(held),
            .counts = {},
            .code = held->code_size(),
            .ran = held->code_ran(),
            .open = std::ranges::contains(from->open_sessions(), held),
            .takes = from->active_session() == held,
        });
        now->counts = counts_of(now->has);
        return now;
    };

    const auto first = read();
    const Now& now = **first;
    const auto snapshot = std::make_shared<internal::Snapshot<NowPtr>>(read);

    AccessorTree tree { .name = std::string(Reflect::short_type_name<Session>()), .key = session.get() };
    internal::Snapshot<NowPtr>::follow(tree, snapshot);
    internal::add_said(tree, snapshot, "takes what is registered", [](const NowPtr& of) {
        return std::string(of->takes ? "yes" : of->open ? "once the one opened after it is closed"
                                                        : "no, it is closed");
    });
    internal::add_said(tree, snapshot, "code", [](const NowPtr& of) {
        return of->code == 0 ? std::string("none") : std::format("{} of {} run", of->ran, of->code);
    });
    internal::add_said(tree, snapshot, "has", [](const NowPtr& of) { return session_diagram(of->has); });
    for (size_t i = 0; i < now.counts.size(); ++i) {
        if (now.counts[i].second > 0)
            internal::add_said(tree, snapshot, std::string(now.counts[i].first), [i](const NowPtr& of) { return of->counts[i].second; });
    }

    const auto make = [](const auto& source) { return internal::listed(source); };
    internal::add_list(tree, "networks", objects_of(now.has.networks), make);
    internal::add_list(tree, "nodes", objects_of(now.has.nodes), make);
    internal::add_list(tree, "audio buffers", objects_of(now.has.audio_buffers), [&now](const auto& buffer) { return listed_on(buffer, now.has); });
    internal::add_list(tree, "graphics buffers", drawn_of(now.has), make);
    internal::add_list(tree, "tasks", internal::worth_listing(objects_of(now.has.tasks)), make);
    add_states(tree, now.has);
    if (AccessorTree events { .name = "events" }; !now.has.events.empty()) {
        internal::add_events(events, objects_of(now.has.events));
        tree.trees.push_back(std::move(events));
    }

    tree.stale = [snapshot, made_of = shape_of(now)] {
        const auto latest = snapshot->now();
        return latest && shape_of(**latest) != made_of;
    };
    tree.remake = [manager = std::weak_ptr<SessionManager>(sessions), weak = std::weak_ptr<Session>(session)] {
        return session_tree(manager.lock(), weak.lock());
    };
    return tree;
}

} // namespace MayaFlux::Portal::Forma
