#include "BufferInspect.hpp"

#include "MayaFlux/Buffers/BufferProcessingChain.hpp"
#include "MayaFlux/Buffers/Root/RootAudioBuffer.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    /** What runs on a buffer, as BufferManager::process_channel() does it. */
    std::vector<std::shared_ptr<Buffers::BufferProcessor>> processors_of(const std::shared_ptr<Buffers::AudioBuffer>& buffer)
    {
        std::vector<std::shared_ptr<Buffers::BufferProcessor>> out;
        const auto add = [&out](std::shared_ptr<Buffers::BufferProcessor> processor) {
            if (processor)
                out.push_back(std::move(processor));
        };
        add(buffer->get_default_processor());
        if (const auto chain = buffer->get_processing_chain()) {
            const bool channel = std::dynamic_pointer_cast<Buffers::RootAudioBuffer>(buffer) != nullptr;
            if (!channel)
                add(chain->get_preprocessor(buffer));
            for (const auto& processor : chain->get_processors(buffer))
                add(processor);
            if (!channel)
                add(chain->get_postprocessor(buffer));
            add(chain->get_final_processor(buffer));
        }
        return out;
    }

}

Diagram buffer_diagram(const std::shared_ptr<Buffers::AudioBuffer>& buffer)
{
    Diagram diagram { .down = true };
    if (!buffer)
        return diagram;

    std::optional<size_t> before;
    const auto next = [&](Diagram::Box made) {
        const size_t box = diagram.box(std::move(made));
        if (before)
            diagram.join(*before, box);
        before = box;
    };
    const auto processors = processors_of(buffer);
    for (size_t i = 0; i < processors.size(); ++i)
        next({ .of = processors[i].get(), .at = i, .name = Reflect::short_dynamic_type_name(*processors[i], '<') });
    next({ .of = buffer.get(), .name = Reflect::short_dynamic_type_name(*buffer) });
    return diagram;
}

AccessorTree buffer_tree(const std::shared_ptr<Buffers::AudioBuffer>& buffer)
{
    if (!buffer)
        return {};

    const std::weak_ptr<Buffers::AudioBuffer> weak = buffer;
    AccessorTree tree { .name = Reflect::short_dynamic_type_name(*buffer) };
    auto& block = tree.add(accessor<std::vector<double>>(
        [weak]() -> std::optional<std::vector<double>> {
            const std::shared_ptr<const Buffers::AudioBuffer> held = weak.lock();
            return held ? std::optional(held->get_data()) : std::nullopt;
        },
        {}, "block"));
    block.facets.set(Live {});
    block.facets.set(ControlRange { .low = -1.0, .high = 1.0 });
    tree.add(accessor<Diagram>(
        [weak]() -> std::optional<Diagram> {
            const auto held = weak.lock();
            return held ? std::optional(buffer_diagram(held)) : std::nullopt;
        },
        {}, "chain"));
    return tree;
}

} // namespace MayaFlux::Portal::Forma
