#include "NodeInspect.hpp"

#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Nodes/Conduit/NodeChain.hpp"
#include "MayaFlux/Nodes/Node.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Layer.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Dressing.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Geometry.hpp"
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

namespace {

    using Modulators = std::vector<std::pair<Nodes::ModulatorRole, std::shared_ptr<Nodes::Node>>>;

    std::string channels_of(uint32_t mask)
    {
        std::string out;
        for (uint32_t channel = 0; channel < 32; ++channel) {
            if ((mask >> channel) & 1U)
                out += (out.empty() ? "" : ", ") + std::to_string(channel);
        }
        return out.empty() ? "none" : out;
    }

    AccessorTree tree_of(const std::shared_ptr<Nodes::Node>& node, bool root)
    {
        if (!node)
            return {};

        const std::weak_ptr<Nodes::Node> weak = node;
        AccessorTree tree { .name = Reflect::short_dynamic_type_name(*node) };

        tree.add(accessor<double>(
            [weak]() -> std::optional<double> {
                const auto held = weak.lock();
                return held ? std::optional(held->get_last_output()) : std::nullopt;
            },
            {}, "value"));
        tree.add(accessor<std::vector<double>>(
            [weak, trace = NodeTrace::of(node)]() -> std::optional<std::vector<double>> {
                return weak.expired() ? std::nullopt : std::optional(trace->samples());
            },
            {}, "output"));
        tree.add(accessor<std::string>(
            [weak]() -> std::optional<std::string> {
                const auto held = weak.lock();
                if (!held)
                    return std::nullopt;
                const auto token = held->m_registered_token.load();
                return token ? std::string(Reflect::enum_to_string(*token)) : "no root of its own";
            },
            {}, "registered on"));
        tree.add(accessor<std::string>(
            [weak]() -> std::optional<std::string> {
                const auto held = weak.lock();
                return held ? std::optional(channels_of(held->get_channel_mask().load())) : std::nullopt;
            },
            {}, "channels"));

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
    constexpr float k_wire_pixels = 1.5F;
    constexpr size_t k_wire_steps = 12;
    constexpr uint32_t k_draw_every = 2;
    constexpr uint32_t k_look_every = 30;

    /** What the diagram draws, all but its text. */
    struct Plan {
        Kinesis::AABB2D area {};
        glm::vec2 pixel {};
        std::vector<Kinesis::AABB2D> boxes;
        std::vector<Kinesis::AABB2D> wells;
        std::vector<std::vector<double>> traces;
        std::vector<std::pair<glm::vec2, glm::vec2>> wires;
    };

    using Vertices = std::vector<Kakshya::Vertex>;

    void corners(Vertices& out, const std::array<glm::vec2, 4>& at, const glm::vec4& color)
    {
        for (const size_t i : { 0, 1, 2, 0, 2, 3 })
            out.push_back({ .position = { at[i].x, at[i].y, 0.F }, .color = glm::vec4(glm::vec3(color), 1.F) });
    }

    void filled(Vertices& out, const Kinesis::AABB2D& box, const glm::vec4& color)
    {
        corners(out, { box.min, { box.max.x, box.min.y }, box.max, { box.min.x, box.max.y } }, color);
    }

    /** A line that leaves level and arrives level. */
    void wire(Vertices& out, glm::vec2 from, glm::vec2 to, glm::vec2 pixel, const glm::vec4& color)
    {
        glm::vec2 last = from;
        for (size_t i = 1; i <= k_wire_steps; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(k_wire_steps);
            const glm::vec2 next { glm::mix(from.x, to.x, t), glm::mix(from.y, to.y, t * t * (3.F - 2.F * t)) };
            const glm::vec2 along = (next - last) / pixel;
            const float length = std::max(glm::length(along), 1.0e-6F);
            const glm::vec2 side = glm::vec2 { -along.y, along.x } / length * (0.5F * k_wire_pixels) * pixel;
            corners(out, { last - side, next - side, next + side, last + side }, color);
            last = next;
        }
    }

    /** The lowest and highest value of each column of pixels, scaled to what is there. */
    void trace(Vertices& out, const Kinesis::AABB2D& box, const std::vector<double>& values, glm::vec2 pixel, const glm::vec4& color)
    {
        double low = std::numeric_limits<double>::max();
        double high = std::numeric_limits<double>::lowest();
        for (const double value : values) {
            if (std::isfinite(value)) {
                low = std::min(low, value);
                high = std::max(high, value);
            }
        }
        const auto columns = std::min(static_cast<size_t>(std::max(box.width() / pixel.x, 1.F)), values.size());
        if (low > high || columns == 0)
            return;

        const double span = high > low ? high - low : 1.0;
        const float room = std::max(box.height() - pixel.y, 0.F);
        const float wide = box.width() / static_cast<float>(columns);
        const auto height = [&](double value) {
            return box.min.y + (high > low ? static_cast<float>((value - low) / span) : 0.5F) * room;
        };
        for (size_t column = 0; column < columns; ++column) {
            double least = std::numeric_limits<double>::max();
            double most = std::numeric_limits<double>::lowest();
            for (size_t i = column * values.size() / columns; i < (column + 1) * values.size() / columns; ++i) {
                if (std::isfinite(values[i])) {
                    least = std::min(least, values[i]);
                    most = std::max(most, values[i]);
                }
            }
            if (least > most)
                continue;
            const float x = box.min.x + wide * static_cast<float>(column);
            filled(out, { .min = { x, height(least) }, .max = { x + wide, height(most) + pixel.y } }, color);
        }
    }

    void draw_plan(const Plan& plan, std::vector<uint8_t>& out, Element& element)
    {
        const auto look = Pastelle::make_palette();
        Vertices verts;
        element.bounds_hint = plan.area;
        filled(verts, plan.area, look.well);
        for (const auto& [from, to] : plan.wires)
            wire(verts, from, to, plan.pixel, look.branch);
        for (const auto& box : plan.boxes)
            filled(verts, box, look.control);
        for (size_t i = 0; i < plan.wells.size(); ++i) {
            filled(verts, plan.wells[i], look.well);
            if (i < plan.traces.size())
                trace(verts, plan.wells[i], plan.traces[i], plan.pixel, look.chosen);
        }
        Geometry::write_verts(out, Kakshya::to_mesh_vertices(verts, { 0.F, 0.F }));
    }

    /** One diagram on screen. */
    struct Diagram {
        struct Spot {
            const Nodes::Node* node {};
            std::shared_ptr<NodeTrace> trace;
            std::string name;
            size_t column {};
            size_t lane {};
        };

        struct Wire {
            size_t from {};
            size_t to {};
            Nodes::ModulatorRole role {};

            bool operator==(const Wire&) const = default;
        };

        std::weak_ptr<Presented> view;
        const Accessor* accessor {};
        uint32_t id {};
        Mapped<Plan> mapped;
        std::weak_ptr<Arranged> node;
        std::vector<Spot> spots;
        std::vector<Wire> wires;
        std::vector<size_t> lanes; ///< How many spots each column has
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
            const auto* access = accessor->as<Nodes::ModulatorTree>();
            const auto now = access ? access->read() : std::nullopt;
            std::vector<Spot> next;
            std::vector<Wire> joined;
            if (now && now->node)
                visit(next, joined, *now, 0);
            if (joined == wires && std::ranges::equal(next, spots, {}, &Spot::node, &Spot::node))
                return false;

            spots = std::move(next);
            wires = std::move(joined);
            lanes.clear();
            for (auto& spot : spots) {
                lanes.resize(std::max(lanes.size(), spot.column + 1));
                spot.lane = lanes[spot.column]++;
            }
            return true;
        }

        [[nodiscard]] float rows() const
        {
            return k_lane_rows * static_cast<float>(lanes.empty() ? size_t { 1 } : std::ranges::max(lanes));
        }

        void lay(const Kinesis::AABB2D& area)
        {
            const auto shown = view.lock();
            if (!shown || shown->closed())
                return;

            auto& surface = shown->surface();
            const auto metrics = Pastelle::Metrics::of(surface);
            const auto& look = shown->options().look;
            Plan plan { .area = area, .pixel = metrics.pixel };

            const auto columns = static_cast<float>(std::max<size_t>(lanes.size(), 1));
            float named = 0.F;
            for (const auto& one : wires)
                named = std::max<float>(named, metrics.width_of(std::string(modulator_label(one.role))));
            const float column = area.width() / columns;
            const float gap = columns > 1.F ? std::min<float>(std::max<float>(column * k_gap_share, named), column * 0.5F) : 0.F;
            const float wide = (area.width() - 2.F * metrics.pad.x - gap * (columns - 1.F)) / columns;
            const float row = area.height() / rows();
            for (const auto& spot : spots) {
                const float right = area.max.x - metrics.pad.x - static_cast<float>(spot.column) * (wide + gap);
                const float lane = area.height() / static_cast<float>(lanes[spot.column]);
                const float middle = area.max.y - (static_cast<float>(spot.lane) + 0.5F) * lane;
                const Kinesis::AABB2D box { .min = { right - wide, middle - 0.5F * k_box_rows * row }, .max = { right, middle + 0.5F * k_box_rows * row } };
                plan.boxes.push_back(box);
                plan.wells.push_back({ .min = box.min + 2.F * metrics.pixel, .max = { box.max.x - 2.F * metrics.pixel.x, box.max.y - row } });
            }

            std::vector<size_t> arriving(spots.size());
            std::vector<size_t> arrived(spots.size());
            for (const auto& one : wires)
                ++arriving[one.to];
            for (const auto& one : wires) {
                const auto& to = plan.boxes[one.to];
                const float share = static_cast<float>(++arrived[one.to]) / static_cast<float>(arriving[one.to] + 1);
                plan.wires.emplace_back(glm::vec2 { plan.boxes[one.from].max.x, plan.boxes[one.from].center().y },
                    glm::vec2 { to.min.x, to.max.y - share * to.height() });
            }

            const bool fresh = labels.empty();
            const auto say = [&](size_t index, const Kinesis::AABB2D& box, const std::string& text, const glm::vec4& color) {
                if (fresh) {
                    labels.push_back(Pastelle::label(surface, metrics, owned, box, text, color));
                    surface.layer().relate(id, labels.back().id);
                } else {
                    Pastelle::relabel(surface, metrics, labels[index], box, text, color);
                }
            };
            for (size_t i = 0; i < spots.size(); ++i)
                say(i, { .min = { plan.boxes[i].min.x, plan.boxes[i].max.y - row }, .max = plan.boxes[i].max }, spots[i].name, look.text);
            for (size_t i = 0; i < wires.size(); ++i) {
                const glm::vec2 end = plan.wires[i].second;
                say(spots.size() + i, { .min = { end.x - gap, end.y }, .max = { end.x, end.y + metrics.row } },
                    std::string(modulator_label(wires[i].role)), look.faded);
            }
            draw(std::move(plan));
        }

        void draw(Plan plan)
        {
            const auto shown = view.lock();
            if (!shown || shown->closed())
                return;
            plan.traces.clear();
            for (const auto& spot : spots)
                plan.traces.push_back(spot.trace ? spot.trace->samples() : std::vector<double> {});
            mapped.state->write(std::move(plan));
            mapped.sync(&shown->surface().layer());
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
            } else if (const auto* element = shown->surface().layer().get(id); frames % k_draw_every == 0 && element && element->visible) {
                draw(mapped.state->value);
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

            Plan initial;
            initial.area = { .min = { 0.F, -0.1F }, .max = { 0.1F, 0.F } };
            initial.pixel = Pastelle::Metrics::of(view.surface()).pixel;
            diagram->mapped = internal::atelier().create_element<Plan>(view.surface(),
                [](const Plan& plan, std::vector<uint8_t>& out, Element& element) { draw_plan(plan, out, element); },
                std::move(initial), Graphics::PrimitiveTopology::TRIANGLE_LIST);
            const uint32_t id = diagram->mapped.element.id;
            diagram->id = id;
            view.adopt(id);
            view.watch(id, [diagram] { diagram->follow(); });

            auto node = Arranged::element(view.surface().layer_ptr(), id,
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
    options.drawings = [output = shape_grip(3.F, 10.F, 2), diagram = modulator_grip()](const Accessor& value) {
        return std::vector { value.as<Nodes::ModulatorTree>() ? diagram : output };
    };
    return options;
}

} // namespace MayaFlux::Portal::Forma
