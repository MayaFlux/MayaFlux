#include "TapSetInspect.hpp"

#include "PipelineRows.hpp"
#include "Rows.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kriya/TapSet.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    using internal::add_said;
    using internal::Snapshot;
    using Kriya::TapState;
    using Taps = std::vector<TapState>;

    std::string tap_name(size_t index) { return std::format("tap {}", index); }
    std::string channel_name(const Buffers::AudioBuffer& buffer) { return std::format("channel {}", buffer.get_channel_id()); }

    /** The buffer of each output that is still there. */
    std::vector<std::shared_ptr<Buffers::AudioBuffer>> buffers_of(const TapState& tap)
    {
        std::vector<std::shared_ptr<Buffers::AudioBuffer>> out;
        for (const auto& voice : tap.voices) {
            if (const auto sampler = voice.sampler.lock())
                out.push_back(sampler->get_buffer());
        }
        return out;
    }

    AccessorTree tap_tree(const std::shared_ptr<Snapshot<Taps>>& snapshot, size_t index)
    {
        AccessorTree tree { .name = tap_name(index) };
        const auto add = [&](std::string name, auto say) {
            add_said(tree, snapshot, std::move(name), [index, say](const Taps& taps) {
                return index < taps.size() ? std::string(say(taps[index])) : std::string {};
            });
        };
        add("now", [](const TapState& tap) { return tap.waits ? "waits to enter" : tap.sounds ? "sounds"
                                                                                               : "is silent"; });
        add("enters", [](const TapState& tap) { return tap.enters_after > 0.0 ? std::format("after {:.3g} s", tap.enters_after) : std::string("at once"); });
        add("speed", [](const TapState& tap) { return tap.lagged ? std::string("by its lag") : std::format("{:.4g}", tap.speed); });
        add("level", [](const TapState& tap) { return std::format("{:.3g}", tap.level); });
        add("at", [](const TapState& tap) { return tap.position && !tap.waits ? std::to_string(*tap.position) : std::string("-"); });
        add("on", [](const TapState& tap) {
            std::string out;
            for (const auto& buffer : buffers_of(tap))
                out += (out.empty() ? "" : ", ") + channel_name(*buffer);
            return out;
        });
        return tree;
    }

}

Diagram taps_diagram(const Taps& taps)
{
    Diagram diagram;
    const void* of = nullptr;
    for (size_t i = 0; i < taps.size(); ++i) {
        const auto& tap = taps[i];
        const auto sampler = tap.voices.empty() ? nullptr : tap.voices.front().sampler.lock();
        if (!sampler)
            continue;
        if (!of)
            of = sampler.get();
        const size_t stream = internal::add_end(diagram, std::static_pointer_cast<Kakshya::SignalSourceContainer>(sampler->get_stream()));
        const size_t box = diagram.box({ .of = of, .at = i, .name = tap_name(i) });
        diagram.join(stream, box);
        for (const auto& buffer : buffers_of(tap)) {
            const size_t to = internal::add_end(diagram, std::static_pointer_cast<Buffers::Buffer>(buffer));
            diagram.boxes[to].name = channel_name(*buffer);
            diagram.join(box, to);
        }
    }
    return diagram;
}

AccessorTree taps_tree(std::function<std::optional<Taps>()> read)
{
    const auto now = read ? read() : std::nullopt;
    if (!now)
        return {};

    const auto snapshot = std::make_shared<Snapshot<Taps>>(std::move(read));
    AccessorTree tree { .name = std::string(Reflect::short_type_name<Kriya::TapSet>()) };
    Snapshot<Taps>::follow(tree, snapshot);
    add_said(tree, snapshot, "taps", [weak = std::weak_ptr<Snapshot<Taps>>(snapshot)](const Taps& taps) {
        auto diagram = taps_diagram(taps);
        std::set<const void*> samplers;
        for (const auto& tap : taps) {
            for (const auto& voice : tap.voices)
                samplers.insert(voice.sampler.lock().get());
        }
        for (auto& box : diagram.boxes) {
            if (!samplers.contains(box.of))
                continue;
            box.marked = [weak, i = box.at] {
                const auto held = weak.lock();
                const auto latest = held ? held->now() : std::nullopt;
                return latest && i < latest->size() && (*latest)[i].sounds;
            };
        }
        return diagram;
    });
    for (size_t i = 0; i < now->size(); ++i)
        tree.trees.push_back(tap_tree(snapshot, i));

    std::set<const void*> told;
    for (const auto& tap : *now) {
        for (const auto& buffer : buffers_of(tap)) {
            if (!told.insert(buffer.get()).second)
                continue;
            AccessorTree one { .name = channel_name(*buffer), .key = buffer.get() };
            one.add(internal::opening(std::static_pointer_cast<Buffers::Buffer>(buffer)));
            tree.trees.push_back(std::move(one));
        }
    }
    return tree;
}

} // namespace MayaFlux::Portal::Forma
