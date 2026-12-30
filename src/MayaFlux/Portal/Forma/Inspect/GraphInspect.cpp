#include "GraphInspect.hpp"

#include "NetworkInspect.hpp"
#include "NodeInspect.hpp"
#include "Rows.hpp"

#include "MayaFlux/Nodes/Network/NodeNetwork.hpp"
#include "MayaFlux/Nodes/NodeGraphManager.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    using internal::add_row;
    using Nodes::MAX_CHANNEL_COUNT;
    using Nodes::Node;
    using Nodes::NodeGraphManager;
    using Nodes::ProcessingToken;
    using Nodes::Network::NodeNetwork;
    using Nodes::Network::OutputMode;

    constexpr size_t k_drawn = 64;
    constexpr size_t k_listed = 256;
    constexpr std::array k_tokens { ProcessingToken::AUDIO_RATE, ProcessingToken::VISUAL_RATE,
        ProcessingToken::EVENT_RATE, ProcessingToken::CUSTOM_RATE };

    std::vector<std::shared_ptr<Node>> nodes_on(const NodeGraphManager& graph, ProcessingToken token)
    {
        auto nodes = graph.get_registered_nodes();
        std::erase_if(nodes, [token](const auto& node) { return node->m_registered_token.load() != token; });
        return nodes;
    }

    std::vector<uint32_t> channels_of(const Node& node) { return Nodes::get_active_channels(node.get_channel_mask().load()); }
    std::vector<uint32_t> channels_of(const NodeNetwork& network) { return network.get_registered_channels(); }

    /** The channels something is on, each with its weight while it is routed. */
    template <typename Source>
    std::string channels_said(const Source& source)
    {
        std::string out;
        for (const uint32_t channel : channels_of(source)) {
            out += (out.empty() ? "" : ", ") + std::to_string(channel);
            if (source.needs_channel_routing() && channel < MAX_CHANNEL_COUNT)
                out += std::format(" at {:.2f}", source.get_routing_state().held[channel]);
        }
        return out.empty() ? "none" : out;
    }

    /** What opens a window on something, while it is there. */
    template <typename Source>
    AccessorAction opening(const std::shared_ptr<Source>& source)
    {
        const std::weak_ptr<Source> weak = source;
        return {
            .name = "open",
            .invoke = [weak] {
                if (const auto held = weak.lock())
                    inspect(held); },
            .enabled = [weak] { return !weak.expired(); },
        };
    }

    /** A tree for each of @p sources, numbered where several are of one type. */
    template <typename Source, typename Fill>
    void add_each(AccessorTree& tree, std::string_view name, const std::vector<std::shared_ptr<Source>>& sources, const Fill& fill)
    {
        if (sources.empty())
            return;
        AccessorTree all { .name = std::string(name) };
        std::map<std::string, size_t> seen;
        for (const auto& source : sources | std::views::take(k_listed)) {
            const std::string type = Reflect::short_dynamic_type_name(*source);
            const size_t number = ++seen[type];
            AccessorTree one { .name = number == 1 ? type : std::format("{} ({})", type, number) };
            fill(one, source);
            add_row<Source>(one, source, "channels", [](Source& of) { return channels_said(of); });
            one.add(opening(source));
            all.trees.push_back(std::move(one));
        }
        tree.trees.push_back(std::move(all));
    }

    AccessorTree token_tree(const std::shared_ptr<NodeGraphManager>& graph, ProcessingToken token)
    {
        AccessorTree tree { .name = std::string(Reflect::enum_to_string(token)) };
        add_row<NodeGraphManager>(tree, graph, "nodes", [token](NodeGraphManager& of) { return nodes_on(of, token).size(); });
        add_row<NodeGraphManager>(tree, graph, "networks", [token](NodeGraphManager& of) { return of.get_network_count(token); });

        add_each(tree, "networks", graph->get_all_networks(token), [](AccessorTree& one, const std::shared_ptr<NodeNetwork>& network) {
            add_row<NodeNetwork>(one, network, "elements", [](NodeNetwork& of) { return of.get_node_count(); });
            add_row<NodeNetwork>(one, network, "output mode", [](NodeNetwork& of) { return std::string(Reflect::enum_to_string(of.get_output_mode())); });
            add_row<NodeNetwork>(one, network, "enabled", [](NodeNetwork& of) { return of.is_enabled(); });
        });
        add_each(tree, "nodes", nodes_on(*graph, token), [](AccessorTree& one, const std::shared_ptr<Node>& node) {
            add_row<Node>(one, node, "value", [](Node& of) { return of.get_last_output(); });
            add_row<Node>(one, node, "modulators", [](Node& of) { return of.get_modulators().size(); });
        });
        return tree;
    }

}

Diagram graph_diagram(const std::shared_ptr<NodeGraphManager>& graph)
{
    Diagram diagram;
    if (!graph)
        return diagram;

    size_t drawn = 0;
    for (const auto token : k_tokens) {
        const auto end = [&](size_t box, const std::vector<uint32_t>& channels, bool sent) {
            const bool audio = token == ProcessingToken::AUDIO_RATE;
            const auto join = [&](uint32_t channel, std::string name) {
                const size_t place = static_cast<size_t>(token) * MAX_CHANNEL_COUNT + channel + 1;
                diagram.join(box, diagram.box({ .of = graph.get(), .at = place, .name = std::move(name) }), sent ? "" : "not sent");
            };
            if (!audio)
                join(0, std::string(Reflect::enum_to_string(token)));
            for (const uint32_t channel : audio ? channels : std::vector<uint32_t> {})
                join(channel, std::format("channel {}", channel));
        };
        for (const auto& network : graph->get_all_networks(token)) {
            if (drawn++ < k_drawn)
                end(add_network(diagram, network), channels_of(*network), network->get_output_mode() != OutputMode::AUDIO_COMPUTE);
        }
        for (const auto& node : nodes_on(*graph, token)) {
            if (drawn++ < k_drawn)
                end(add_modulators(diagram, node), channels_of(*node), !node->is_output_excluded_from_graph());
        }
    }
    return diagram;
}

AccessorTree graph_tree(const std::shared_ptr<NodeGraphManager>& graph)
{
    if (!graph)
        return {};

    const std::weak_ptr<NodeGraphManager> weak = graph;
    const uint64_t revision = graph->get_revision();
    AccessorTree tree { .name = "NodeGraphManager" };

    const auto count = [](NodeGraphManager& of) {
        size_t networks = 0;
        for (const auto token : k_tokens)
            networks += of.get_network_count(token);
        return std::format("{} nodes, {} networks", of.get_registered_nodes().size(), networks);
    };
    tree.add(accessor<Diagram>(
                 [weak]() -> std::optional<Diagram> {
                     const auto held = weak.lock();
                     return held ? std::optional(graph_diagram(held)) : std::nullopt;
                 },
                 {}, "graph"))
        .set_codec(
            [weak, count] {
                const auto held = weak.lock();
                return held ? count(*held) : std::string {};
            },
            {});

    for (const auto token : k_tokens) {
        if (graph->get_network_count(token) > 0 || !nodes_on(*graph, token).empty())
            tree.trees.push_back(token_tree(graph, token));
    }

    tree.stale = [weak, revision] {
        const auto held = weak.lock();
        return held && held->get_revision() != revision;
    };
    tree.remake = [weak] { return graph_tree(weak.lock()); };
    return tree;
}

} // namespace MayaFlux::Portal::Forma
