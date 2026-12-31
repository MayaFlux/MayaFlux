#include "NodeInspect.hpp"

#include "Rows.hpp"

#include "MayaFlux/Kakshya/NDData/VertexAccess.hpp"
#include "MayaFlux/Nodes/Conduit/NodeChain.hpp"
#include "MayaFlux/Nodes/Graphics/GpuComputeNode.hpp"
#include "MayaFlux/Nodes/Graphics/LineSegmentsNode.hpp"
#include "MayaFlux/Nodes/Graphics/MeshWriterNode.hpp"
#include "MayaFlux/Nodes/Graphics/TextureNode.hpp"
#include "MayaFlux/Nodes/Graphics/TopologyGeneratorNode.hpp"
#include "MayaFlux/Nodes/Node.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Grips.hpp"
#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux::Portal::Forma {

// -----------------------------------------------------------------------------
// What a node puts out
// -----------------------------------------------------------------------------

/** Twice what is given out, so that a reader is not overtaken while it copies. */
struct NodeTrace::Ring {
    std::array<std::atomic<double>, 2 * k_kept> values {};
    std::atomic<uint64_t> written {};

    void put(double value)
    {
        const uint64_t at = written.load(std::memory_order_relaxed);
        values[at % values.size()].store(value, std::memory_order_relaxed);
        written.store(at + 1, std::memory_order_release);
    }
};

namespace {

    Memory::SnapshotCell<std::vector<std::weak_ptr<NodeTrace>>> g_traces;

    /** The node whose hooks are told what @p node puts out. */
    std::shared_ptr<Nodes::Node> speaking(std::shared_ptr<Nodes::Node> node)
    {
        while (const auto chain = std::dynamic_pointer_cast<Nodes::ChainNode>(node)) {
            if (chain->nodes().empty())
                break;
            node = chain->nodes().back();
        }
        return node;
    }

}

std::shared_ptr<NodeTrace> NodeTrace::of(const std::shared_ptr<Nodes::Node>& node)
{
    const auto source = speaking(node);
    if (!source)
        return nullptr;

    const auto known = [&source](const std::vector<std::weak_ptr<NodeTrace>>& traces) -> std::shared_ptr<NodeTrace> {
        for (const auto& entry : traces) {
            if (auto trace = entry.lock(); trace && trace->m_node.lock() == source)
                return trace;
        }
        return nullptr;
    };
    if (const auto traces = g_traces.read()) {
        if (auto trace = known(*traces))
            return trace;
    }

    const std::shared_ptr<NodeTrace> made(new NodeTrace(source));
    std::shared_ptr<NodeTrace> kept;
    g_traces.update([&](std::vector<std::weak_ptr<NodeTrace>>& traces) {
        kept = known(traces);
        if (kept)
            return false;
        std::erase_if(traces, [](const auto& entry) { return entry.expired(); });
        traces.push_back(made);
        return true;
    });
    if (kept)
        return kept;
    made->listen();
    return made;
}

NodeTrace::NodeTrace(const std::shared_ptr<Nodes::Node>& node)
    : m_node(node)
    , m_ring(std::make_shared<Ring>())
{
}

NodeTrace::~NodeTrace()
{
    if (const auto node = m_node.lock(); node && m_hook != 0)
        node->unhook(m_hook);
}

void NodeTrace::listen()
{
    if (const auto node = m_node.lock())
        m_hook = node->on_tick([ring = m_ring](Nodes::NodeContext& context) { ring->put(context.value); });
}

std::vector<double> NodeTrace::samples() const
{
    const uint64_t end = m_ring->written.load(std::memory_order_acquire);
    const uint64_t count = std::min<uint64_t>(end, k_kept);
    std::vector<double> out(count);
    for (uint64_t i = 0; i < count; ++i)
        out[i] = m_ring->values[(end - count + i) % m_ring->values.size()].load(std::memory_order_relaxed);
    return out;
}

// -----------------------------------------------------------------------------
// A node as a tree
// -----------------------------------------------------------------------------

std::string_view modulator_label(Nodes::ModulatorRole role)
{
    switch (role) {
    case Nodes::ModulatorRole::FrequencyMod:
        return "freq";
    case Nodes::ModulatorRole::AmplitudeMod:
        return "amp";
    case Nodes::ModulatorRole::SignalMod:
        return "sig";
    case Nodes::ModulatorRole::Lhs:
        return "lhs";
    case Nodes::ModulatorRole::Rhs:
        return "rhs";
    case Nodes::ModulatorRole::ChainLink:
        return "->";
    default:
        return "mod";
    }
}

Accessor traced(const std::shared_ptr<Nodes::Node>& node, std::string name)
{
    auto out = accessor<std::vector<double>>(
        [weak = std::weak_ptr<Nodes::Node>(node), trace = NodeTrace::of(node)]() -> std::optional<std::vector<double>> {
            return weak.expired() ? std::nullopt : std::optional(trace->samples());
        },
        {}, std::move(name));
    out.facets.set(Live {});
    return out;
}

namespace {

    using Modulators = std::vector<std::pair<Nodes::ModulatorRole, std::shared_ptr<Nodes::Node>>>;

    /** What a node that writes for the GPU holds. Its output is always 0 and it tells no hook of a tick. */
    void add_graphics_rows(AccessorTree& tree, const std::shared_ptr<Nodes::Node>& node)
    {
        using namespace Nodes::GpuSync;

        internal::add_row<GeometryWriterNode>(tree, node, "vertices", [](const GeometryWriterNode& of) { return of.get_vertex_count(); });
        internal::add_row<GeometryWriterNode>(tree, node, "indices", [](const GeometryWriterNode& of) { return of.get_index_count(); });
        internal::add_row<GeometryWriterNode>(tree, node, "topology", [](const GeometryWriterNode& of) {
            return std::string(Reflect::enum_to_string(of.get_primitive_topology()));
        });
        internal::add_row<GeometryWriterNode>(tree, node, "vertex bytes", [](const GeometryWriterNode& of) { return of.get_vertex_stride(); });
        internal::add_row<GeometryWriterNode>(tree, node, "vertex holds", [](const GeometryWriterNode& of) {
            std::string out;
            if (const auto layout = of.get_vertex_layout()) {
                for (const auto& attribute : layout->attributes)
                    out += (out.empty() ? "" : ", ") + attribute.name;
            }
            return out.empty() ? std::string("no layout") : out;
        });

        internal::add_row<PathGeneratorNode>(tree, node, "control points", [](const PathGeneratorNode& of) { return of.get_control_point_count(); });
        internal::add_row<LineSegmentsNode>(tree, node, "segments", [](const LineSegmentsNode& of) { return of.get_segment_count(); });
        internal::add_row<TopologyGeneratorNode>(tree, node, "points", [](const TopologyGeneratorNode& of) { return of.get_point_count(); });
        internal::add_row<TopologyGeneratorNode>(tree, node, "connections", [](const TopologyGeneratorNode& of) { return of.get_connection_count(); });
        internal::add_row<MeshWriterNode>(tree, node, "faces", [](const MeshWriterNode& of) { return of.get_mesh_face_count(); });

        internal::add_row<TextureNode>(tree, node, "size", [](const TextureNode& of) { return std::format("{} x {}", of.get_width(), of.get_height()); });
        internal::add_row<TextureNode>(tree, node, "pixel bytes", [](const TextureNode& of) { return of.get_buffer_size(); });

        internal::add_row<GpuComputeNode>(tree, node, "dispatch", [](const GpuComputeNode& of) {
            return std::string(of.is_pending() ? "pending" : of.is_ready() ? "ready" : "idle");
        });
        internal::add_row<Nodes::GpuSync::GpuSync>(tree, node, "waits for upload", [](const Nodes::GpuSync::GpuSync& of) { return of.needs_gpu_update(); });
    }

    AccessorTree tree_of(const std::shared_ptr<Nodes::Node>& node, bool root)
    {
        if (!node)
            return {};

        const std::weak_ptr<Nodes::Node> weak = node;
        AccessorTree tree { .name = Reflect::short_dynamic_type_name(*node) };

        const bool graphics = std::dynamic_pointer_cast<Nodes::GpuSync::GpuSync>(node) != nullptr;
        if (graphics) {
            add_graphics_rows(tree, node);
            if (const auto geometry = std::dynamic_pointer_cast<Nodes::GpuSync::GeometryWriterNode>(node))
                tree.trees.push_back(vertex_members(geometry));
        } else {
            internal::add_row<Nodes::Node>(tree, node, "value", [](Nodes::Node& of) { return of.get_last_output(); });
            tree.add(traced(node));
        }
        internal::add_row<Nodes::Node>(tree, node, "registered on", [](const Nodes::Node& of) {
            const auto token = of.m_registered_token.load();
            return token ? std::string(Reflect::enum_to_string(*token)) : std::string("no root of its own");
        });
        if (!graphics)
            internal::add_row<Nodes::Node>(tree, node, "channels", [](const Nodes::Node& of) {
                const uint32_t mask = of.get_channel_mask().load();
                return mask == 0 ? std::string("none") : value_text(Nodes::get_active_channels(mask));
            });

        const Modulators modulators = node->get_modulators();
        if (root && !modulators.empty()) {
            auto& diagram = tree.add(accessor<Diagram>(
                [weak]() -> std::optional<Diagram> {
                    const auto held = weak.lock();
                    if (!held)
                        return std::nullopt;
                    Diagram drawn;
                    add_modulators(drawn, held);
                    return drawn;
                },
                {}, "modulators"));
            diagram.set_codec(
                [weak] {
                    const auto held = weak.lock();
                    return held ? std::to_string(held->get_modulators().size()) : std::string {};
                },
                {});
        }

        std::vector<std::pair<Nodes::ModulatorRole, const Nodes::Node*>> made_of;
        for (const auto& [role, modulator] : modulators) {
            made_of.emplace_back(role, modulator.get());
            auto& below = tree.trees.emplace_back(tree_of(modulator, false));
            below.name = std::format("{}: {}", modulator_label(role), below.name);
        }
        tree.stale = [weak, made_of = std::move(made_of)] {
            const auto held = weak.lock();
            return held && !std::ranges::equal(held->get_modulators(), made_of, [](const auto& now, const auto& before) {
                return now.first == before.first && now.second.get() == before.second;
            });
        };
        tree.remake = [weak, root] { return tree_of(weak.lock(), root); };
        return tree;
    }

}

AccessorTree node_tree(const std::shared_ptr<Nodes::Node>& node)
{
    return tree_of(node, true);
}

size_t add_modulators(Diagram& diagram, const std::shared_ptr<Nodes::Node>& node)
{
    const size_t before = diagram.boxes.size();
    Diagram::Box made { .of = node.get(), .name = Reflect::short_dynamic_type_name(*node) };
    if (!std::dynamic_pointer_cast<Nodes::GpuSync::GpuSync>(node))
        made.values = [trace = NodeTrace::of(node)] { return trace->samples(); };
    const size_t box = diagram.box(std::move(made));
    if (box == before) {
        for (const auto& [role, modulator] : node->get_modulators())
            diagram.join(add_modulators(diagram, modulator), box, std::string(modulator_label(role)));
    }
    return box;
}

PresentOptions node_inspect_options()
{
    auto options = inspect_options();
    options.grips = [scrub = scrub_grip()](const Accessor&) { return std::vector { scrub }; };
    return options;
}

} // namespace MayaFlux::Portal::Forma
