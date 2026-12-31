#include "NetworkInspect.hpp"

#include "NodeInspect.hpp"
#include "Rows.hpp"

#include "MayaFlux/Kakshya/NDData/VertexAccess.hpp"
#include "MayaFlux/Nodes/Graphics/MeshWriterNode.hpp"
#include "MayaFlux/Nodes/Network/DuctNetwork.hpp"
#include "MayaFlux/Nodes/Network/InstanceNetwork.hpp"
#include "MayaFlux/Nodes/Network/MeshNetwork.hpp"
#include "MayaFlux/Nodes/Network/ModalNetwork.hpp"
#include "MayaFlux/Nodes/Network/Operators/PathOperator.hpp"
#include "MayaFlux/Nodes/Network/Operators/TopologyOperator.hpp"
#include "MayaFlux/Nodes/Network/Operators/WalkOperator.hpp"
#include "MayaFlux/Nodes/Network/RelationNetwork.hpp"
#include "MayaFlux/Nodes/Network/ResonatorNetwork.hpp"
#include "MayaFlux/Nodes/Network/WaveguideNetwork.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    using namespace Nodes::Network;
    using internal::add_row;

    using NetworkPtr = std::shared_ptr<NodeNetwork>;

    constexpr size_t k_drawn_elements = 64;
    constexpr size_t k_listed_elements = 256;
    constexpr size_t k_plotted_elements = 4096;
    constexpr size_t k_listed_nodes = 32;
    constexpr size_t k_kept_nodes = 8;
    constexpr size_t k_weight_columns = 16;

    // -------------------------------------------------------------------------
    // Operators
    // -------------------------------------------------------------------------

    /** The operators in the order they run, the main one first. Good while @p network is held and keeps them. */
    std::vector<NetworkOperator*> operators_of(NodeNetwork& network)
    {
        std::vector<NetworkOperator*> out;
        if (auto* main = network.get_operator())
            out.push_back(main);
        if (const auto chain = network.get_operator_chain()) {
            for (const auto& op : chain->operators())
                out.push_back(op.get());
        }
        return out;
    }

    /** Whether an operator stands at an end of its network and not in the order the others run in. */
    bool at_an_end(const NodeNetwork& network, const NetworkOperator* op)
    {
        const auto* duct = dynamic_cast<const DuctNetwork*>(&network);
        return duct && (duct->get_mouth().get() == op || duct->get_bell().get() == op);
    }

    /** An operator found through its network each time, since some networks alone own theirs. */
    struct OperatorAt {
        std::weak_ptr<NodeNetwork> network;
        const NetworkOperator* was {};

        template <typename Op, typename Use>
        void with(const Use& use) const
        {
            const auto held = network.lock();
            if (!held)
                return;
            const auto all = operators_of(*held);
            if (const auto found = std::ranges::find(all, was); found != all.end()) {
                if (auto* typed = dynamic_cast<Op*>(*found))
                    use(*typed);
            }
        }
    };

    std::string type_of(const NetworkFeed& feed)
    {
        return feed.node ? Reflect::short_dynamic_type_name(*feed.node) : Reflect::short_dynamic_type_name(*feed.network);
    }

    AccessorTree members_of(const NetworkPtr& network)
    {
        return network->control_members([weak = std::weak_ptr<NodeNetwork>(network)] { return weak.lock(); });
    }

    /** An operator held with the network that keeps it, for as long as it is read. */
    AccessorTree members_of(const OperatorAt& at, const NetworkOperator& op)
    {
        return op.control_members([at]() -> std::shared_ptr<const NetworkOperator> {
            const auto held = at.network.lock();
            if (!held || !std::ranges::contains(operators_of(*held), at.was))
                return nullptr;
            return { held, at.was };
        });
    }

    /** The member a feed drives, as the description of the struct says it. Nothing for another feed. */
    std::string said(AccessorTree& members, const NetworkFeed& feed)
    {
        const auto* found = feed.member ? members.find(feed.member) : nullptr;
        return found ? found->name : std::string {};
    }

    /** Beside each value the type of what feeds it, and a word where there is no value. */
    void say_feeds(AccessorTree& members, const std::vector<NetworkFeed>& feeds)
    {
        for (auto& value : members.values) {
            const auto feed = std::ranges::find_if(feeds, [&value](const NetworkFeed& one) { return one.member == value.key; });
            const std::string fed = feed == feeds.end() ? std::string {} : type_of(*feed);
            value.set_codec(
                [held = value, fed] {
                    const auto* type = held.facets.get<ControlType>();
                    const auto number = held.as<double>() && (!type || type->names.empty()) ? held.number() : std::nullopt;
                    const std::string now = number ? std::format("{:.6g}", *number) : held.text();
                    const std::string text = now.empty() ? "not set" : now;
                    return fed.empty() ? text : std::format("{} from {}", text, fed);
                },
                {});
        }
        for (auto& below : members.trees)
            say_feeds(below, feeds);
    }

    void add_members(AccessorTree& tree, AccessorTree members, const std::vector<NetworkFeed>& feeds)
    {
        if (members.values.empty() && members.trees.empty())
            return;
        say_feeds(members, feeds);
        tree.trees.push_back(std::move(members));
    }

    std::string element_name(const NodeNetwork& network, size_t index);

    /** A record for each slot of its weights in the table @p of finds, a column for each it goes to. */
    template <typename Op, typename Find>
    void add_weights(AccessorTree& tree, const NetworkPtr& network, const OperatorAt& at, Find find)
    {
        size_t rows = 0;
        size_t columns = 0;
        at.with<Op>([&](const Op& op) {
            if (const auto table = find(op)) {
                rows = std::min(table->rows(), k_drawn_elements);
                columns = std::min(table->cols(), k_weight_columns);
            }
        });
        if (rows == 0 || columns == 0)
            return;
        AccessorTree weights { .name = std::string(Reflect::short_type_name<Kinesis::Stochastic::Weights>()) };
        for (size_t i = 0; i < rows; ++i) {
            AccessorTree slot { .name = element_name(*network, i) };
            for (size_t to = 0; to < columns; ++to) {
                slot.add(accessor<double>(
                    [at, find, i, to] {
                        std::optional<double> out;
                        at.with<Op>([&](const Op& op) {
                            if (const auto table = find(op); table && i < table->rows() && to < table->cols())
                                out = table->get(i, to);
                        });
                        return out;
                    },
                    {}, std::to_string(to)));
            }
            weights.trees.push_back(std::move(slot));
        }
        tree.trees.push_back(std::move(weights));
    }

    /** The nodes an operator keeps its geometry in, a tree each. */
    void add_kept(AccessorTree& tree, size_t count, const auto& get)
    {
        for (size_t i = 0; i < std::min(count, k_kept_nodes); ++i)
            tree.trees.push_back(node_tree(get(i)));
    }

    AccessorTree operator_tree(const NetworkPtr& network, NetworkOperator* op, size_t place)
    {
        const OperatorAt at { .network = network, .was = op };
        AccessorTree tree { .name = std::format("{}: {}", place, op->get_type_name()) };
        add_members(tree, members_of(at, *op), op->get_feeds());
        if (dynamic_cast<WalkOperator*>(op))
            add_weights<WalkOperator>(tree, network, at, [](const WalkOperator& of) { return of.table(); });
        if (dynamic_cast<CombineOperator*>(op))
            add_weights<CombineOperator>(tree, network, at, [](const CombineOperator& of) { return of.weights(); });

        if (const auto* path = dynamic_cast<const PathOperator*>(op)) {
            add_kept(tree, path->get_path_count(), [path](size_t i) { return path->get_path(i); });
        } else if (const auto* topology = dynamic_cast<const TopologyOperator*>(op)) {
            add_kept(tree, topology->get_topology_count(), [topology](size_t i) { return topology->get_topology(i); });
        } else if (dynamic_cast<GraphicsOperator*>(op)) {
            tree.trees.push_back(vertex_members([at] {
                std::optional<Kakshya::VertexAccess> out;
                at.with<GraphicsOperator>([&out](GraphicsOperator& of) {
                    const auto layout = of.get_vertex_layout();
                    const auto bytes = of.get_vertex_data();
                    out = Kakshya::VertexAccess {
                        .data_ptr = bytes.data(),
                        .byte_count = std::min<size_t>(of.get_vertex_count() * layout.stride_bytes, bytes.size()),
                        .layout = layout,
                    };
                });
                return out;
            }));
        }
        return tree;
    }

    // -------------------------------------------------------------------------
    // Elements
    // -------------------------------------------------------------------------

    std::string element_name(const NodeNetwork& network, size_t index)
    {
        const auto named = [index](const auto* of) {
            return of && index < of->slots().size() ? of->slots()[index].name : std::string {};
        };
        std::string name = named(dynamic_cast<const MeshNetwork*>(&network));
        if (name.empty())
            name = named(dynamic_cast<const InstanceNetwork*>(&network));
        if (name.empty())
            name = named(dynamic_cast<const RelationNetwork*>(&network));
        return name.empty() ? std::to_string(index) : name;
    }

    /** The node a slot of a RelationNetwork holds, or null. */
    std::shared_ptr<Nodes::Node> slot_node(const NodeNetwork& network, size_t index)
    {
        const auto* relation = dynamic_cast<const RelationNetwork*>(&network);
        return relation && index < relation->slots().size() ? relation->slots()[index].node : nullptr;
    }

    /** Call @p visit with a function giving the elements of a network that are described, if it has such. */
    template <typename Visit>
    void with_elements(const NetworkPtr& network, const Visit& visit)
    {
        const auto as = [&]<typename Network>(std::type_identity<Network>, auto list) {
            const auto typed = std::dynamic_pointer_cast<Network>(network);
            if (!typed)
                return;
            using Element = std::ranges::range_value_t<decltype(list(std::as_const(*typed)))>;
            visit(std::type_identity<Element> {}, [weak = std::weak_ptr<Network>(typed), list](size_t index, const std::function<void(const Element&)>& see) {
                const auto held = weak.lock();
                if (!held)
                    return;
                const auto& all = list(std::as_const(*held));
                if (index < all.size())
                    see(all[index]);
            });
        };
        const auto slots = [](const auto& of) -> const auto& { return of.slots(); };
        as(std::type_identity<ModalNetwork> {}, [](const ModalNetwork& of) -> const auto& { return of.get_modes(); });
        as(std::type_identity<ResonatorNetwork> {}, [](const ResonatorNetwork& of) -> const auto& { return of.get_resonators(); });
        as(std::type_identity<MeshNetwork> {}, slots);
        as(std::type_identity<InstanceNetwork> {}, slots);
        as(std::type_identity<RelationNetwork> {}, slots);
    }

    /** The members of each element as the description of its struct gives them, those that say something of any. */
    void add_elements(AccessorTree& tree, const NetworkPtr& network)
    {
        with_elements(network, [&]<typename Element>(std::type_identity<Element>, const auto& see) {
            AccessorTree elements { .name = std::string(Reflect::short_type_name<Element>()) };
            for (size_t i = 0; i < std::min(network->get_node_count(), k_listed_elements); ++i) {
                auto one = MayaFlux::detail::tree_of<Element>(
                    Reach<Element> { .see = [see, i](const std::function<void(const Element&)>& fn) { see(i, fn); }, .change = {} }, element_name(*network, i), {});
                one.trees.clear();
                elements.trees.push_back(std::move(one));
            }
            if (elements.trees.empty())
                return;
            std::set<const void*> told;
            for (const auto& one : elements.trees) {
                for (const auto& value : one.values) {
                    if (!value.listed() && !value.text().empty())
                        told.insert(value.key);
                }
            }
            for (auto& one : elements.trees)
                std::erase_if(one.values, [&told](const Accessor& value) { return !told.contains(value.key); });
            tree.trees.push_back(std::move(elements));
        });
    }

    bool described(const NetworkPtr& network)
    {
        bool found = false;
        with_elements(network, [&found](auto, const auto&) { found = true; });
        return found;
    }

    // -------------------------------------------------------------------------
    // The network
    // -------------------------------------------------------------------------

    bool sounds(const NodeNetwork& network)
    {
        const auto mode = network.get_output_mode();
        return mode == OutputMode::AUDIO_SINK || mode == OutputMode::AUDIO_COMPUTE;
    }

    /** What each element puts out, side by side. Empty where that is no measure of it. */
    std::vector<double> side_by_side(const NodeNetwork& network)
    {
        if (dynamic_cast<const MeshNetwork*>(&network) || dynamic_cast<const InstanceNetwork*>(&network))
            return {};
        if (const auto* duct = dynamic_cast<const DuctNetwork*>(&network))
            return duct->pressure_field();

        std::vector<double> out;
        const size_t count = std::min<size_t>(network.get_node_count(), k_plotted_elements);
        for (size_t i = 0; count > 1 && i < count; ++i) {
            const auto value = network.get_node_output(i);
            if (!value)
                break;
            out.push_back(*value);
        }
        return out;
    }

    size_t network_box(Diagram& diagram, const NetworkPtr& network)
    {
        Diagram::Box made { .of = network.get(), .name = Reflect::short_dynamic_type_name(*network) };
        if (sounds(*network)) {
            made.values = [weak = std::weak_ptr<NodeNetwork>(network)] {
                const auto held = weak.lock();
                return held ? held->get_audio_buffer().value_or(std::vector<double> {}) : std::vector<double> {};
            };
        }
        return diagram.box(std::move(made));
    }

    /** Join each of @p feeds to a box, by the member of @p members it drives. */
    void join_feeds(Diagram& diagram, const std::vector<NetworkFeed>& feeds, AccessorTree members, const std::function<std::optional<size_t>(const NetworkFeed&)>& to)
    {
        for (const auto& feed : feeds) {
            const auto box = to(feed);
            if (!box)
                continue;
            const size_t from = feed.node ? add_modulators(diagram, feed.node) : network_box(diagram, feed.network);
            diagram.join(from, *box, said(members, feed));
        }
    }

    void join_operator_feeds(Diagram& diagram, const NetworkPtr& network, const NetworkOperator* op, size_t to)
    {
        join_feeds(diagram, op->get_feeds(), members_of(OperatorAt { .network = network, .was = op }, *op), [to](const NetworkFeed&) { return std::optional(to); });
    }

    std::vector<NetworkFeed> all_feeds(NodeNetwork& network)
    {
        auto feeds = network.get_feeds();
        for (const auto* op : operators_of(network))
            std::ranges::move(op->get_feeds(), std::back_inserter(feeds));
        return feeds;
    }

    /** Everything a change of which makes another tree of the network. */
    std::vector<std::pair<const void*, size_t>> shape_of(const NetworkPtr& network)
    {
        std::vector<std::pair<const void*, size_t>> out {
            { nullptr, static_cast<size_t>(sounds(*network)) },
            { nullptr, static_cast<size_t>(side_by_side(*network).empty()) },
            { nullptr, static_cast<size_t>(network->get_links().empty()) },
        };
        for (const auto* op : operators_of(*network)) {
            size_t kept = 0;
            if (const auto* path = dynamic_cast<const PathOperator*>(op))
                kept += path->get_path_count();
            else if (const auto* topology = dynamic_cast<const TopologyOperator*>(op))
                kept += topology->get_topology_count();
            out.emplace_back(op, kept);
        }
        for (const auto& feed : all_feeds(*network))
            out.emplace_back(feed.node ? static_cast<const void*>(feed.node.get()) : feed.network.get(), std::hash<const void*> {}(feed.member) + feed.element.value_or(0));
        if (described(network)) {
            const size_t count = network->get_node_count();
            out.emplace_back(nullptr, count);
            for (size_t i = 0; i < std::min(count, k_listed_elements); ++i) {
                if (const auto node = slot_node(*network, i))
                    out.emplace_back(node.get(), node->get_modulators().size());
            }
        }
        return out;
    }

    /** A value of an enumeration, under the name of its type. */
    template <typename Network, typename Read>
    void add_choice(AccessorTree& tree, const NetworkPtr& network, Read read)
    {
        using Choice = std::remove_cvref_t<std::invoke_result_t<Read&, Network&>>;
        add_row<Network>(tree, network, std::string(Reflect::short_type_name<Choice>()), std::move(read));
    }

    void add_choices(AccessorTree& tree, const NetworkPtr& network)
    {
        add_choice<NodeNetwork>(tree, network, [](NodeNetwork& of) { return of.get_topology(); });
        add_choice<NodeNetwork>(tree, network, [](NodeNetwork& of) { return of.get_output_mode(); });
        add_choice<ModalNetwork>(tree, network, [](ModalNetwork& of) { return of.get_spectrum(); });
        add_choice<ModalNetwork>(tree, network, [](ModalNetwork& of) { return of.get_exciter_type(); });
        add_choice<WaveguideNetwork>(tree, network, [](WaveguideNetwork& of) { return of.get_type(); });
        add_choice<WaveguideNetwork>(tree, network, [](WaveguideNetwork& of) { return of.get_exciter_type(); });
    }

    void add_diagram(AccessorTree& tree, const NetworkPtr& network, std::string name, Diagram (*draw)(const NetworkPtr&))
    {
        if (draw(network).wires.empty())
            return;
        const auto read = [weak = std::weak_ptr<NodeNetwork>(network), draw]() -> std::optional<Diagram> {
            const auto held = weak.lock();
            return held ? std::optional(draw(held)) : std::nullopt;
        };
        tree.add(accessor<Diagram>(read, {}, std::move(name))).set_codec([read] {
            const auto diagram = read();
            return diagram ? std::format("{} joined by {}", diagram->boxes.size(), diagram->wires.size()) : std::string {};
        },
            {});
    }

    /** A node_tree for each node that feeds the network or that a slot holds, once each. */
    void add_nodes(AccessorTree& tree, const NetworkPtr& network)
    {
        AccessorTree nodes { .name = "nodes" };
        std::set<const Nodes::Node*> seen;
        const auto add = [&](const std::shared_ptr<Nodes::Node>& node) {
            if (node && nodes.trees.size() < k_listed_nodes && seen.insert(node.get()).second)
                nodes.trees.push_back(node_tree(node));
        };
        for (const auto& feed : all_feeds(*network))
            add(feed.node);
        for (size_t i = 0; i < std::min(network->get_node_count(), k_listed_elements); ++i)
            add(slot_node(*network, i));
        if (!nodes.trees.empty())
            tree.trees.push_back(std::move(nodes));
    }

}

Diagram network_diagram(const NetworkPtr& network)
{
    Diagram diagram;
    if (!network)
        return diagram;

    const size_t whole = network_box(diagram, network);
    join_feeds(diagram, network->get_feeds(), members_of(network), [whole](const NetworkFeed& feed) { return feed.element ? std::nullopt : std::optional(whole); });

    std::optional<size_t> before;
    for (const auto* op : operators_of(*network)) {
        const size_t box = diagram.box({ .of = op, .name = std::string(op->get_type_name()) });
        join_operator_feeds(diagram, network, op, box);
        if (at_an_end(*network, op)) {
            diagram.join(box, whole);
            continue;
        }
        if (before)
            diagram.join(*before, box);
        before = box;
    }
    if (before)
        diagram.join(*before, whole);
    return diagram;
}

size_t add_network(Diagram& diagram, const NetworkPtr& network)
{
    const size_t box = network_box(diagram, network);
    join_feeds(diagram, network->get_feeds(), members_of(network), [box](const NetworkFeed&) { return std::optional(box); });
    for (const auto* op : operators_of(*network))
        join_operator_feeds(diagram, network, op, box);
    return box;
}

Diagram element_diagram(const NetworkPtr& network)
{
    Diagram diagram;
    if (!network)
        return diagram;

    const size_t count = std::min<size_t>(network->get_node_count(), k_drawn_elements);
    const auto element = [&](size_t index) {
        const auto node = slot_node(*network, index);
        Diagram::Box made { .of = network.get(), .at = index + 1, .name = element_name(*network, index) };
        if (node) {
            made.name += ": " + Reflect::short_dynamic_type_name(*node);
            made.values = [trace = NodeTrace::of(node)] { return trace->samples(); };
        }
        return diagram.box(std::move(made));
    };
    const auto labelled = [](const std::string& name, double weight) {
        if (weight == 1.0)
            return name;
        return name.empty() ? std::format("{:.2g}", weight) : std::format("{} {:.2g}", name, weight);
    };

    for (size_t i = 0; i < count; ++i) {
        if (const auto node = slot_node(*network, i)) {
            const size_t box = element(i);
            for (const auto& [role, modulator] : node->get_modulators())
                diagram.join(add_modulators(diagram, modulator), box, std::string(modulator_label(role)));
        }
    }
    join_feeds(diagram, network->get_feeds(), members_of(network), [&](const NetworkFeed& feed) {
        return feed.element && *feed.element < count ? std::optional(element(*feed.element)) : std::nullopt;
    });
    for (const auto& link : network->get_links()) {
        if (link.from < count && link.to < count) {
            const size_t from = element(link.from);
            diagram.join(from, element(link.to), labelled(link.by ? std::string(link.by->get_type_name()) : std::string {}, link.weight));
        }
    }
    for (const auto* op : operators_of(*network)) {
        const auto* combine = dynamic_cast<const CombineOperator*>(op);
        if (!combine)
            continue;
        const auto& weights = *combine->weights();
        for (size_t out = 0; out < combine->get_output_count(); ++out) {
            const bool own = combine->output(out).has_combine();
            for (size_t i = 0; i < std::min(count, weights.rows()); ++i) {
                const double weight = own ? 1.0 : weights.get(i, out);
                if (weight == 0.0)
                    continue;
                const size_t from = element(i);
                diagram.join(from, diagram.box({ .of = combine, .at = out + 1, .name = std::format("out {}", out) }), labelled({}, weight));
            }
        }
    }
    return diagram;
}

AccessorTree network_tree(const NetworkPtr& network)
{
    if (!network)
        return {};

    const std::weak_ptr<NodeNetwork> weak = network;
    AccessorTree tree { .name = Reflect::short_dynamic_type_name(*network) };

    tree.add(accessor<bool>(
        [weak]() -> std::optional<bool> {
            const auto held = weak.lock();
            return held ? std::optional(held->is_enabled()) : std::nullopt;
        },
        [weak](const bool& on) {
            if (const auto held = weak.lock())
                held->set_enabled(on);
        },
        "enabled"));
    add_choices(tree, network);

    if (sounds(*network)) {
        add_row<NodeNetwork>(tree, network, "last block", [](NodeNetwork& of) { return of.get_audio_buffer().value_or(std::vector<double> {}); });
        tree.values.back().facets.set(Live {});
    }
    if (!side_by_side(*network).empty()) {
        add_row<NodeNetwork>(tree, network, "across its elements", [](NodeNetwork& of) { return side_by_side(of); });
        tree.values.back().facets.set(Live {});
    }
    add_diagram(tree, network, "fed by", &network_diagram);
    add_diagram(tree, network, "joined", &element_diagram);

    add_members(tree, members_of(network), network->get_feeds());
    add_elements(tree, network);
    add_nodes(tree, network);
    if (const auto all = operators_of(*network); !all.empty()) {
        AccessorTree operators { .name = "operators" };
        for (size_t i = 0; i < all.size(); ++i)
            operators.trees.push_back(operator_tree(network, all[i], i));
        tree.trees.push_back(std::move(operators));
    }

    tree.stale = [weak, made_of = shape_of(network)] {
        const auto held = weak.lock();
        return held && shape_of(held) != made_of;
    };
    tree.remake = [weak] { return network_tree(weak.lock()); };
    return tree;
}

} // namespace MayaFlux::Portal::Forma
