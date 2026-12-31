#include "PipelineInspect.hpp"

#include "Rows.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Kakshya/SignalSourceContainer.hpp"
#include "MayaFlux/Kriya/BufferPipeline.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    using internal::add_row;
    using internal::numbered;
    using internal::opening;
    using Kriya::BufferCapture;
    using Kriya::BufferOperation;
    using Kriya::BufferPipeline;
    using Kriya::PipelineEnd;

    using PipelinePtr = std::shared_ptr<BufferPipeline>;
    using BufferPtr = std::shared_ptr<Buffers::Buffer>;

    constexpr size_t k_drawn_operations = 64;
    constexpr size_t k_across = 5; ///< Operations side by side before they go from the top down

    std::string capture_said(const BufferCapture& capture)
    {
        using Mode = BufferCapture::CaptureMode;
        const auto blocks = [&capture] {
            return capture.get_cycle_count() > 1 ? std::format(", {} blocks", capture.get_cycle_count()) : std::string {};
        };
        switch (capture.get_mode()) {
        case Mode::WINDOWED:
            return std::format(", window {}, overlap {:.2g}", capture.get_window_size(), capture.get_overlap_ratio());
        case Mode::CIRCULAR:
            return std::format(", the last {}", capture.get_circular_size());
        case Mode::TRIGGERED:
            return ", on a condition" + blocks();
        default:
            return blocks();
        }
    }

    std::string operation_said(const BufferOperation& operation)
    {
        std::string out(Reflect::enum_to_string(operation.get_type()));
        if (const auto* capture = operation.get_capture())
            out += capture_said(*capture);
        if (operation.get_cycle_interval() > 1)
            out += std::format(", every {}", operation.get_cycle_interval());
        return out;
    }

    /** The box of something read or written. An audio buffer draws the block it holds. */
    size_t add_end(Diagram& diagram, const PipelineEnd& end)
    {
        return std::visit([&diagram](const auto& held) {
            using Held = typename std::remove_cvref_t<decltype(held)>::element_type;
            Diagram::Box box { .of = held.get() };
            if constexpr (std::same_as<Held, Core::VKImage>) {
                box.name = std::string(Reflect::short_type_name<Held>());
            } else {
                box.name = Reflect::short_dynamic_type_name(*held);
            }
            if constexpr (std::same_as<Held, Buffers::Buffer>) {
                if (const auto audio = std::dynamic_pointer_cast<Buffers::AudioBuffer>(held)) {
                    box.values = [weak = std::weak_ptr<const Buffers::AudioBuffer>(audio)] {
                        const auto now = weak.lock();
                        return now ? now->get_data() : std::vector<double> {};
                    };
                }
            }
            return diagram.box(std::move(box));
        },
            end);
    }

    /** Every buffer read or written, once. */
    std::vector<BufferPtr> buffers_of(const BufferPipeline& pipeline)
    {
        std::vector<BufferPtr> out;
        for (const auto& operation : pipeline.operations()) {
            for (const auto& ends : { operation.sources(), operation.targets() }) {
                for (const auto& end : ends) {
                    const auto* buffer = std::get_if<BufferPtr>(&end);
                    if (buffer && !std::ranges::contains(out, *buffer))
                        out.push_back(*buffer);
                }
            }
        }
        return out;
    }

    std::tuple<size_t, size_t, bool> shape_of(const BufferPipeline& pipeline)
    {
        return { pipeline.operations().size(), pipeline.branches().size(), pipeline.dropped_samples() > 0 };
    }

}

Diagram pipeline_diagram(const PipelinePtr& pipeline)
{
    Diagram diagram;
    if (!pipeline)
        return diagram;

    const auto& operations = pipeline->operations();
    diagram.down = operations.size() > k_across;
    std::optional<size_t> left;
    std::optional<size_t> gate;
    for (size_t i = 0; i < std::min(operations.size(), k_drawn_operations); ++i) {
        const auto& operation = operations[i];
        std::vector<size_t> from;
        for (const auto& source : operation.sources())
            from.push_back(add_end(diagram, source));
        const bool is_gate = operation.get_type() == BufferOperation::OpType::CONDITION;
        if ((is_gate || operation.takes_data()) && left)
            from.push_back(*left);
        if (gate && !BufferOperation::is_capture_phase_operation(operation))
            from.push_back(*gate);

        const size_t box = diagram.box({
            .of = pipeline.get(),
            .at = i,
            .name = operation_said(operation),
            .marked = [weak = std::weak_ptr<BufferPipeline>(pipeline), i] {
                const auto held = weak.lock();
                return held && held->is_running() && held->ran(i);
            },
        });
        for (const size_t source : from)
            diagram.join(source, box);
        for (const auto& target : operation.targets())
            diagram.join(box, add_end(diagram, target));
        if (is_gate) {
            gate = box;
            if (left)
                left = box;
        } else if (operation.leaves_data()) {
            left = box;
        }
    }
    return diagram;
}

AccessorTree pipeline_tree(const PipelinePtr& pipeline)
{
    if (!pipeline)
        return {};

    const std::weak_ptr<BufferPipeline> weak = pipeline;
    AccessorTree tree { .name = std::string(Reflect::short_type_name<BufferPipeline>()), .key = pipeline.get() };
    add_row<BufferPipeline>(tree, pipeline, "now", [](BufferPipeline& of) { return std::string(of.is_running() ? "runs" : "does not run"); });
    add_row<BufferPipeline>(tree, pipeline, "cycle", [](BufferPipeline& of) { return of.get_current_cycle(); });
    add_row<BufferPipeline>(tree, pipeline, "strategy", [](BufferPipeline& of) { return of.get_strategy(); });
    if (pipeline->dropped_samples() > 0)
        add_row<BufferPipeline>(tree, pipeline, "samples dropped", [](BufferPipeline& of) { return of.dropped_samples(); });
    add_row<BufferPipeline>(tree, pipeline, "operations", [weak](BufferPipeline&) { return pipeline_diagram(weak.lock()); });

    std::map<std::string, size_t> seen;
    for (const auto& buffer : buffers_of(*pipeline)) {
        AccessorTree one { .name = numbered(seen, Reflect::short_dynamic_type_name(*buffer)), .key = buffer.get() };
        one.add(opening(buffer));
        tree.trees.push_back(std::move(one));
    }
    for (const auto& branch : pipeline->branches()) {
        auto one = pipeline_tree(branch);
        one.name = numbered(seen, "branch");
        tree.trees.push_back(std::move(one));
    }

    tree.stale = [weak, made_of = shape_of(*pipeline)] {
        const auto held = weak.lock();
        return held && shape_of(*held) != made_of;
    };
    tree.remake = [weak] { return pipeline_tree(weak.lock()); };
    return tree;
}

} // namespace MayaFlux::Portal::Forma
