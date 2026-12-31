#include "ChimeraInspect.hpp"

#include "PipelineInspect.hpp"
#include "PipelineRows.hpp"
#include "Rows.hpp"

#include "MayaFlux/Buffers/Textures/TextureArrayBuffer.hpp"
#include "MayaFlux/Kakshya/SignalSourceContainer.hpp"
#include "MayaFlux/Kriya/BufferPipeline.hpp"
#include "MayaFlux/Kriya/Chimera.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    using internal::add_said;
    using internal::Snapshot;
    using Kriya::ChimeraLayer;
    using Kriya::ChimeraState;

    std::string layer_name(size_t index) { return std::format("layer {}", index); }

    bool is_fed(const ChimeraLayer& layer)
    {
        return !layer.waits && !layer.missed && (layer.still || layer.image || (layer.recorded && layer.entered));
    }

    std::string does(const ChimeraLayer& layer)
    {
        if (!layer.recorded && !layer.image && !layer.still)
            return "has no source";
        if (layer.waits)
            return "waits";
        if (layer.missed)
            return "holds, its moment is not there";
        return is_fed(layer) ? "shows" : "has nothing yet";
    }

    std::string source_said(const ChimeraLayer& layer)
    {
        if (layer.recorded)
            return Reflect::short_dynamic_type_name(*layer.recorded);
        return layer.image ? "image" : layer.still ? "still" : "-";
    }

    std::string moves(const ChimeraLayer& layer)
    {
        if (!layer.recorded)
            return "-";
        return layer.lag ? std::format("{:.3g} s behind", *layer.lag) : std::format("speed {:.3g}", layer.speed);
    }

    AccessorTree layer_tree(const std::shared_ptr<Snapshot<ChimeraState>>& snapshot, size_t index)
    {
        AccessorTree tree { .name = layer_name(index) };
        const auto add = [&](std::string name, auto say) {
            add_said(tree, snapshot, std::move(name), [index, say](const ChimeraState& state) {
                return index < state.layers.size() ? std::string(say(state.layers[index])) : std::string {};
            });
        };
        add("now", does);
        add("from", source_said);
        add("level", [](const ChimeraLayer& layer) { return std::format("{:.3g}", layer.level); });
        add("reads", moves);
        add("frame", [](const ChimeraLayer& layer) {
            return layer.recorded && layer.entered ? std::format("{:.1f} of {}", layer.position, layer.head) : std::string("-");
        });
        return tree;
    }

}

Diagram chimera_diagram(const ChimeraState& state)
{
    Diagram diagram;
    const size_t into = diagram.box({
        .of = state.buffer.get(),
        .name = state.buffer ? Reflect::short_dynamic_type_name(*state.buffer) : std::string {},
    });
    for (size_t i = 0; i < state.layers.size(); ++i) {
        const auto& layer = state.layers[i];
        const size_t box = diagram.box({ .of = state.buffer.get(), .at = i + 1, .name = layer_name(i) });
        if (layer.recorded)
            diagram.join(internal::add_end(diagram, layer.recorded), box);
        else if (layer.image)
            diagram.join(internal::add_end(diagram, layer.image), box);
        else if (layer.still)
            diagram.join(diagram.box({ .of = state.buffer.get(), .at = state.layers.size() + 1 + i, .name = "still" }), box);
        diagram.join(box, into);
    }
    return diagram;
}

AccessorTree chimera_tree(std::function<std::optional<ChimeraState>()> read)
{
    const auto now = read ? read() : std::nullopt;
    if (!now)
        return {};

    const auto snapshot = std::make_shared<Snapshot<ChimeraState>>(std::move(read));
    AccessorTree tree { .name = std::string(Reflect::short_type_name<Kriya::Chimera>()) };
    Snapshot<ChimeraState>::follow(tree, snapshot);
    add_said(tree, snapshot, "now", [](const ChimeraState& state) { return std::string(state.pipeline && state.pipeline->is_running() ? "runs" : "holds its last frames"); });
    add_said(tree, snapshot, "frame", [](const ChimeraState& state) { return state.frame; });
    add_said(tree, snapshot, "layers", [weak = std::weak_ptr<Snapshot<ChimeraState>>(snapshot)](const ChimeraState& state) {
        auto diagram = chimera_diagram(state);
        for (auto& box : diagram.boxes) {
            if (box.of != state.buffer.get() || box.at == 0 || box.at > state.layers.size())
                continue;
            box.marked = [weak, index = box.at - 1] {
                const auto held = weak.lock();
                const auto latest = held ? held->now() : std::nullopt;
                return latest && index < latest->layers.size() && latest->pipeline && latest->pipeline->is_running() && is_fed(latest->layers[index]);
            };
        }
        return diagram;
    });

    for (size_t i = 0; i < now->layers.size(); ++i)
        tree.trees.push_back(layer_tree(snapshot, i));
    if (const auto buffer = std::static_pointer_cast<Buffers::Buffer>(now->buffer)) {
        AccessorTree one { .name = Reflect::short_dynamic_type_name(*buffer), .key = buffer.get() };
        one.add(internal::opening(buffer));
        tree.trees.push_back(std::move(one));
    }
    if (now->pipeline)
        tree.trees.push_back(pipeline_tree(now->pipeline));
    return tree;
}

} // namespace MayaFlux::Portal::Forma
