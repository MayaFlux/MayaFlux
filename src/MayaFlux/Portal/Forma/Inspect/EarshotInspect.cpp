#include "EarshotInspect.hpp"

#include "PipelineRows.hpp"
#include "Rows.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Kriya/Earshot.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    using internal::add_said;
    using internal::numbered;
    using internal::Snapshot;
    using Kriya::EarshotHook;
    using Kriya::EarshotState;

    std::string hook_said(const EarshotHook& hook) { return hook.type == typeid(void) ? "function" : internal::name_of(hook.type); }

    AccessorTree hook_tree(const std::shared_ptr<Snapshot<EarshotState>>& snapshot, size_t index, std::string name)
    {
        AccessorTree tree { .name = std::move(name) };
        const auto add = [&](std::string row, auto say) {
            add_said(tree, snapshot, std::move(row), [index, say](const EarshotState& state) {
                return index < state.hooks.size() ? std::string(say(state.hooks[index])) : std::string {};
            });
        };
        add("cut", [](const EarshotHook& hook) { return std::to_string(hook.cut); });
        add("given", [](const EarshotHook& hook) { return hook.spans ? "spans" : "deliveries"; });
        add("now", [](const EarshotHook& hook) { return hook.running ? "runs" : "is free"; });
        add("waiting", [](const EarshotHook& hook) { return std::format("{} of {}", hook.waiting, Kriya::Earshot::k_backlog); });
        return tree;
    }

    template <typename Held>
    void add_opening(AccessorTree& tree, const std::shared_ptr<Held>& held, std::string name)
    {
        AccessorTree one { .name = std::move(name), .key = held.get() };
        one.add(internal::opening(held));
        tree.trees.push_back(std::move(one));
    }

}

Diagram earshot_diagram(const EarshotState& state)
{
    Diagram diagram;
    if (!state.cuts || state.cuts->empty())
        return diagram;

    const void* of = state.cuts->front().buffers.front().get();
    const size_t cuts = state.cuts->size();
    std::vector<size_t> heard;
    for (size_t i = 0; i < cuts; ++i) {
        const auto& cut = (*state.cuts)[i];
        std::vector<size_t> from;
        for (const auto& buffer : cut.buffers)
            from.push_back(internal::add_end(diagram, std::static_pointer_cast<Buffers::Buffer>(buffer)));
        heard.push_back(diagram.box({ .of = of, .at = i + 1, .name = std::format("cut {}: {}", i, internal::operation_said(cut.capture)) }));
        for (const size_t source : from)
            diagram.join(source, heard.back());
        if (cut.record)
            diagram.join(heard.back(), internal::add_end(diagram, std::static_pointer_cast<Kakshya::SignalSourceContainer>(cut.record)));
    }
    for (size_t i = 0; i < state.hooks.size(); ++i) {
        const auto& hook = state.hooks[i];
        const size_t box = diagram.box({ .of = of, .at = cuts + 1 + i, .name = hook_said(hook) });
        if (hook.cut < heard.size())
            diagram.join(heard[hook.cut], box, hook.spans ? "spans" : "");
    }
    return diagram;
}

AccessorTree earshot_tree(std::function<std::optional<EarshotState>()> read)
{
    const auto now = read ? read() : std::nullopt;
    if (!now)
        return {};

    const auto snapshot = std::make_shared<Snapshot<EarshotState>>(read);
    AccessorTree tree { .name = std::string(Reflect::short_type_name<Kriya::Earshot>()) };
    Snapshot<EarshotState>::follow(tree, snapshot);
    add_said(tree, snapshot, "now", [](const EarshotState& state) { return std::string(state.listening ? "listens" : "does not listen"); });
    add_said(tree, snapshot, "span", [](const EarshotState& state) { return state.open_seconds > 0.0 ? std::format("open for {:.2f} s", state.open_seconds) : std::string("none open"); });
    add_said(tree, snapshot, "dropped", [](const EarshotState& state) { return std::format("{} deliveries, {} samples", state.dropped, state.lost); });
    add_said(tree, snapshot, "hears", [weak = std::weak_ptr<Snapshot<EarshotState>>(snapshot)](const EarshotState& state) {
        auto diagram = earshot_diagram(state);
        const size_t cuts = state.cuts ? state.cuts->size() : 0;
        const void* of = cuts > 0 ? state.cuts->front().buffers.front().get() : nullptr;
        for (auto& box : diagram.boxes) {
            if (box.of != of || box.at <= cuts)
                continue;
            box.marked = [weak, index = box.at - cuts - 1] {
                const auto held = weak.lock();
                const auto latest = held ? held->now() : std::nullopt;
                return latest && index < latest->hooks.size() && latest->hooks[index].running;
            };
        }
        return diagram;
    });

    std::map<std::string, size_t> seen;
    for (size_t i = 0; i < now->hooks.size(); ++i)
        tree.trees.push_back(hook_tree(snapshot, i, numbered(seen, hook_said(now->hooks[i]))));

    std::set<const void*> told;
    for (const auto& cut : *now->cuts) {
        for (const auto& buffer : cut.buffers) {
            if (told.insert(buffer.get()).second)
                add_opening(tree, std::static_pointer_cast<Buffers::Buffer>(buffer), numbered(seen, Reflect::short_dynamic_type_name(*buffer)));
        }
    }
    if (const auto pipeline = now->pipeline.lock())
        add_opening(tree, pipeline, std::string(Reflect::short_type_name<Kriya::BufferPipeline>()));

    tree.stale = [snapshot, hooks = now->hooks.size(), cuts = now->cuts->size()] {
        const auto latest = snapshot->now();
        return latest && (latest->hooks.size() != hooks || latest->cuts->size() != cuts);
    };
    tree.remake = [read = std::move(read)] { return earshot_tree(read); };
    return tree;
}

} // namespace MayaFlux::Portal::Forma
