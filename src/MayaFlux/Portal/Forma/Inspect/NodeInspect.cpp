#include "NodeInspect.hpp"

#include "MayaFlux/Kakshya/NDData/VertexAccess.hpp"
#include "MayaFlux/Kinesis/Discrete/Analysis.hpp"
#include "MayaFlux/Nodes/Conduit/NodeChain.hpp"
#include "MayaFlux/Nodes/Graphics/GpuComputeNode.hpp"
#include "MayaFlux/Nodes/Graphics/LineSegmentsNode.hpp"
#include "MayaFlux/Nodes/Graphics/MeshWriterNode.hpp"
#include "MayaFlux/Nodes/Graphics/TextureNode.hpp"
#include "MayaFlux/Nodes/Graphics/TopologyGeneratorNode.hpp"
#include "MayaFlux/Nodes/Node.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Layer.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Dressing.hpp"
#include "MayaFlux/Portal/Forma/Primitives/FormFactory.hpp"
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

    /** A row for a node that is a @p T, read from it each time. Nothing for another node. */
    template <typename T, typename Read>
    void add_row(AccessorTree& tree, const std::shared_ptr<Nodes::Node>& node, std::string name, Read read)
    {
        const auto typed = std::dynamic_pointer_cast<T>(node);
        if (!typed)
            return;
        using Value = std::invoke_result_t<Read&, T&>;
        tree.add(accessor<Value>(
            [weak = std::weak_ptr<T>(typed), read = std::move(read)]() -> std::optional<Value> {
                const auto held = weak.lock();
                return held ? std::optional<Value>(read(*held)) : std::nullopt;
            },
            {}, std::move(name)));
    }

    /** What a node that writes for the GPU holds. Its output is always 0 and it tells no hook of a tick. */
    void add_graphics_rows(AccessorTree& tree, const std::shared_ptr<Nodes::Node>& node)
    {
        using namespace Nodes::GpuSync;

        add_row<GeometryWriterNode>(tree, node, "vertices", [](const GeometryWriterNode& of) { return of.get_vertex_count(); });
        add_row<GeometryWriterNode>(tree, node, "indices", [](const GeometryWriterNode& of) { return of.get_index_count(); });
        add_row<GeometryWriterNode>(tree, node, "topology", [](const GeometryWriterNode& of) {
            return std::string(Reflect::enum_to_string(of.get_primitive_topology()));
        });
        add_row<GeometryWriterNode>(tree, node, "vertex bytes", [](const GeometryWriterNode& of) { return of.get_vertex_stride(); });
        add_row<GeometryWriterNode>(tree, node, "vertex holds", [](const GeometryWriterNode& of) {
            std::string out;
            if (const auto layout = of.get_vertex_layout()) {
                for (const auto& attribute : layout->attributes)
                    out += (out.empty() ? "" : ", ") + attribute.name;
            }
            return out.empty() ? std::string("no layout") : out;
        });

        add_row<PathGeneratorNode>(tree, node, "control points", [](const PathGeneratorNode& of) { return of.get_control_point_count(); });
        add_row<LineSegmentsNode>(tree, node, "segments", [](const LineSegmentsNode& of) { return of.get_segment_count(); });
        add_row<TopologyGeneratorNode>(tree, node, "points", [](const TopologyGeneratorNode& of) { return of.get_point_count(); });
        add_row<TopologyGeneratorNode>(tree, node, "connections", [](const TopologyGeneratorNode& of) { return of.get_connection_count(); });
        add_row<MeshWriterNode>(tree, node, "faces", [](const MeshWriterNode& of) { return of.get_mesh_face_count(); });

        add_row<TextureNode>(tree, node, "size", [](const TextureNode& of) { return std::format("{} x {}", of.get_width(), of.get_height()); });
        add_row<TextureNode>(tree, node, "pixel bytes", [](const TextureNode& of) { return of.get_buffer_size(); });

        add_row<GpuComputeNode>(tree, node, "dispatch", [](const GpuComputeNode& of) {
            return std::string(of.is_pending() ? "pending" : of.is_ready() ? "ready" : "idle");
        });
        add_row<Nodes::GpuSync::GpuSync>(tree, node, "waits for upload", [](const Nodes::GpuSync::GpuSync& of) { return of.needs_gpu_update(); });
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
            add_row<Nodes::Node>(tree, node, "value", [](Nodes::Node& of) { return of.get_last_output(); });
            tree.add(traced(node));
        }
        add_row<Nodes::Node>(tree, node, "registered on", [](const Nodes::Node& of) {
            const auto token = of.m_registered_token.load();
            return token ? std::string(Reflect::enum_to_string(*token)) : std::string("no root of its own");
        });
        if (!graphics)
            add_row<Nodes::Node>(tree, node, "channels", [](const Nodes::Node& of) {
                const uint32_t mask = of.get_channel_mask().load();
                return mask == 0 ? std::string("none") : value_text(Nodes::get_active_channels(mask));
            });

        const Modulators modulators = node->get_modulators();
        if (root && !modulators.empty()) {
            auto& diagram = tree.add(accessor<Nodes::ModulatorTree>(
                [weak]() -> std::optional<Nodes::ModulatorTree> {
                    const auto held = weak.lock();
                    return held ? std::optional(Nodes::ModulatorTree { .node = held, .modulators = held->get_modulator_tree() }) : std::nullopt;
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

// -----------------------------------------------------------------------------
// Modulators as a diagram
// -----------------------------------------------------------------------------

namespace {

    constexpr float k_box_rows = 3.F;
    constexpr float k_lane_rows = 3.6F;
    constexpr float k_gap_share = 0.28F;
    constexpr size_t k_wire_steps = 12;
    constexpr uint32_t k_draw_every = 2;
    constexpr uint32_t k_look_every = 30;

    using Shapes = std::vector<float>;

    void add_box(Shapes& out, const Kinesis::AABB2D& box, const glm::vec4& color)
    {
        out.insert(out.end(), { box.min.x, box.max.x, box.min.y, box.max.y, color.r, color.g, color.b });
    }

    void add_line(Shapes& out, glm::vec2 from, glm::vec2 to, const glm::vec4& color)
    {
        out.insert(out.end(), { from.x, from.y, to.x, to.y, color.r, color.g, color.b });
    }

    /** One diagram on screen: the boxes, the lines over them and the text over those. */
    struct Diagram {
        struct Spot {
            const Nodes::Node* node {};
            std::shared_ptr<NodeTrace> trace;
            std::string name;
            size_t column {};
            Kinesis::AABB2D box {};
        };

        struct Wire {
            size_t from {};
            size_t to {};
            Nodes::ModulatorRole role {};

            bool operator==(const Wire&) const = default;
        };

        std::weak_ptr<Presented> view;
        const Accessor* accessor {};
        Mapped<Shapes> boxes;
        Mapped<Shapes> lines;
        std::weak_ptr<Arranged> node;
        std::vector<Spot> spots;
        std::vector<Wire> wires;
        std::vector<std::pair<glm::vec2, glm::vec2>> ends; ///< Of each wire
        std::vector<Pastelle::Label> labels;
        std::vector<uint32_t> owned;
        uint32_t frames {};

        static size_t visit(std::vector<Spot>& spots, std::vector<Wire>& wires, const Nodes::ModulatorTree& at, size_t column)
        {
            const auto found = std::ranges::find(spots, at.node.get(), &Spot::node);
            const auto index = static_cast<size_t>(found - spots.begin());
            if (found == spots.end())
                spots.push_back({ .node = at.node.get(), .trace = NodeTrace::of(at.node), .name = Reflect::short_dynamic_type_name(*at.node) });
            spots[index].column = std::max(spots[index].column, column);
            for (const auto& modulator : at.modulators) {
                const Wire made { .from = visit(spots, wires, modulator, column + 1), .to = index, .role = modulator.role };
                if (!std::ranges::contains(wires, made))
                    wires.push_back(made);
            }
            return index;
        }

        /** Look at the nodes again. @return Whether they or their wires are not what they were. */
        bool look()
        {
            const auto now = accessor->as<Nodes::ModulatorTree>()->read();
            std::vector<Spot> next;
            std::vector<Wire> joined;
            if (now)
                visit(next, joined, *now, 0);
            if (joined == wires && std::ranges::equal(next, spots, {}, &Spot::node, &Spot::node))
                return false;
            spots = std::move(next);
            wires = std::move(joined);
            return true;
        }

        [[nodiscard]] float rows() const
        {
            size_t most = 1;
            for (const auto& spot : spots)
                most = std::max<size_t>(most, std::ranges::count(spots, spot.column, &Spot::column));
            return k_lane_rows * static_cast<float>(most);
        }

        void lay(const Kinesis::AABB2D& area)
        {
            const auto shown = view.lock();
            if (!shown || shown->closed())
                return;

            auto& surface = shown->surface();
            const auto metrics = Pastelle::Metrics::of(surface);
            const auto& look = shown->options().look;
            const float row_tall = area.height() / rows();

            size_t columns = 1;
            for (const auto& spot : spots)
                columns = std::max(columns, spot.column + 1);
            float named = 0.F;
            for (const auto& one : wires)
                named = std::max<float>(named, metrics.width_of(std::string(modulator_label(one.role))));
            const float share = area.width() / static_cast<float>(columns);
            const float gap = std::min<float>(std::max<float>(share * k_gap_share, named), share * 0.5F);

            auto across = Arranged::group(row(gap));
            for (size_t i = columns; i-- > 0;) {
                const auto lanes = across->add(Arranged::group(column()));
                lanes->claim.share = { 1.F, 1.F };
                for (auto& spot : spots) {
                    if (spot.column != i)
                        continue;
                    lanes->add(Arranged::leaf({ .share = { 1.F, 1.F } }, [&spot, tall = k_box_rows * row_tall](const Kinesis::AABB2D& lane) {
                        const float low = lane.center().y - 0.5F * tall;
                        spot.box = { .min = { lane.min.x, low }, .max = { lane.max.x, low + tall } };
                    }));
                }
            }
            across->arrange({ .min = area.min + metrics.pad, .max = area.max - metrics.pad }, surface.extent());

            Shapes drawn;
            add_box(drawn, area, look.well);
            for (const auto& spot : spots) {
                add_box(drawn, spot.box, look.control);
                add_box(drawn, well_of(spot, metrics.pixel, row_tall), look.well);
            }
            boxes.state->write(std::move(drawn));
            boxes.sync(&surface.layer());
            surface.layer().set_bounds(boxes.element.id, area);

            ends.clear();
            std::vector<float> arrived(spots.size());
            for (const auto& one : wires) {
                const auto& to = spots[one.to].box;
                const auto arriving = static_cast<float>(std::ranges::count(wires, one.to, &Wire::to));
                const float down = ++arrived[one.to] / (arriving + 1.F);
                ends.emplace_back(glm::vec2 { spots[one.from].box.max.x, spots[one.from].box.center().y },
                    glm::vec2 { to.min.x, to.max.y - down * to.height() });
            }

            const bool fresh = labels.empty();
            size_t said = 0;
            const auto say = [&](const Kinesis::AABB2D& box, const std::string& text, const glm::vec4& color) {
                if (fresh) {
                    labels.push_back(Pastelle::label(surface, metrics, owned, box, text, color));
                    surface.layer().relate(boxes.element.id, labels.back().id);
                } else {
                    Pastelle::relabel(surface, metrics, labels[said++], box, text, color);
                }
            };
            for (const auto& spot : spots)
                say({ .min = { spot.box.min.x, spot.box.max.y - row_tall }, .max = spot.box.max }, spot.name, look.text);
            for (size_t i = 0; i < wires.size(); ++i) {
                const glm::vec2 end = ends[i].second;
                say({ .min = { end.x - gap, end.y }, .max = { end.x, end.y + metrics.row } }, std::string(modulator_label(wires[i].role)), look.faded);
            }
            draw(*shown);
        }

        /** Where a box draws its trace: under its name. */
        static Kinesis::AABB2D well_of(const Spot& spot, glm::vec2 pixel, float row_tall)
        {
            return { .min = spot.box.min + 2.F * pixel, .max = { spot.box.max.x - 2.F * pixel.x, spot.box.max.y - row_tall } };
        }

        /** The wires, and in each box the lowest to the highest value of every pixel across. */
        void draw(Presented& shown)
        {
            const auto& look = shown.options().look;
            const glm::vec2 pixel = 2.F / glm::max(glm::vec2(shown.surface().extent()), glm::vec2(1.F));
            Shapes drawn;
            for (const auto& [from, to] : ends) {
                const auto at = [&](size_t step) {
                    const float t = static_cast<float>(step) / static_cast<float>(k_wire_steps);
                    return glm::vec2 { glm::mix(from.x, to.x, t), glm::mix(from.y, to.y, glm::smoothstep(0.F, 1.F, t)) };
                };
                for (size_t step = 0; step < k_wire_steps; ++step)
                    add_line(drawn, at(step), at(step + 1), look.branch);
            }
            for (const auto& spot : spots) {
                const auto values = spot.trace ? spot.trace->samples() : std::vector<double> {};
                if (values.empty())
                    continue;
                const auto well = well_of(spot, pixel, spot.box.height() / k_box_rows);
                const auto [low, high] = std::ranges::minmax(values);
                const auto lift = [&, low = low, span = high - low](double value) {
                    const double along = span > 0.0 ? (value - low) / span : 0.5;
                    return well.min.y + static_cast<float>(along) * (well.height() - pixel.y);
                };
                const auto window = static_cast<uint32_t>(std::max<size_t>(values.size() / std::max<size_t>(static_cast<size_t>(well.width() / pixel.x), 1), 1));
                const size_t across = values.size() / window;
                const auto least = Kinesis::Discrete::min(values, across, window, window);
                const auto most = Kinesis::Discrete::max(values, across, window, window);
                for (size_t i = 0; i < across; ++i) {
                    const float x = well.min.x + well.width() * (static_cast<float>(i) + 0.5F) / static_cast<float>(across);
                    add_line(drawn, { x, lift(least[i]) }, { x, lift(most[i]) + pixel.y }, look.chosen);
                }
            }
            lines.state->write(std::move(drawn));
            lines.sync(&shown.surface().layer());
        }

        void follow()
        {
            const auto shown = view.lock();
            if (!shown || shown->closed())
                return;
            ++frames;
            if (frames % k_look_every == 0 && look()) {
                shown->surface().destroy(owned);
                labels.clear();
                if (const auto held = node.lock())
                    held->claim.pixels.y = rows() * shown->row_pixels();
                shown->arrange(shown->options().area);
            } else if (const auto* element = shown->surface().layer().get(boxes.element.id); frames % k_draw_every == 0 && element && element->visible) {
                draw(*shown);
            }
        }
    };

}

Grip modulator_grip()
{
    return {
        .rows = k_lane_rows,
        .place = [](Presented& view, const Accessor& accessor) -> std::shared_ptr<Arranged> {
            if (!accessor.as<Nodes::ModulatorTree>())
                return nullptr;

            const auto diagram = std::make_shared<Diagram>();
            diagram->view = view.weak_from_this();
            diagram->accessor = &accessor;
            static_cast<void>(diagram->look());

            auto& surface = view.surface();
            const auto shape = [&surface](GeometryFn<Shapes> geometry, Graphics::PrimitiveTopology topology) {
                auto made = internal::atelier().create_element<Shapes>(surface, std::move(geometry), Shapes {}, topology);
                surface.layer().set_interactive(made.element.id, false);
                return made;
            };
            diagram->boxes = shape(Geometry::tinted_boxes(Pastelle::Metrics::of(surface).pixel, 3.F), Graphics::PrimitiveTopology::TRIANGLE_LIST);
            diagram->lines = shape(Geometry::tinted_lines(1.5F), Graphics::PrimitiveTopology::LINE_LIST);
            const uint32_t id = diagram->boxes.element.id;
            surface.layer().relate(id, diagram->lines.element.id);
            view.adopt(id);
            view.watch(id, [diagram] { diagram->follow(); });

            auto node = Arranged::element(surface.layer_ptr(), id,
                { .pixels = { 0.F, diagram->rows() * view.row_pixels() }, .share = { 1.F, 0.F } },
                [weak = std::weak_ptr<Diagram>(diagram)](const Kinesis::AABB2D& box) {
                    if (const auto held = weak.lock())
                        held->lay(box);
                });
            diagram->node = node;
            return node;
        },
    };
}

PresentOptions node_inspect_options()
{
    auto options = inspect_options();
    options.grips = [scrub = scrub_grip()](const Accessor&) { return std::vector { scrub }; };
    return options;
}

} // namespace MayaFlux::Portal::Forma
