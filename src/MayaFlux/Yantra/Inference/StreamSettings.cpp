#include "InferenceGraph.hpp"

#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux::Yantra {

namespace {

    using namespace TensorKernels;
    using Graph = InferenceGraph;
    using Shape = std::vector<uint64_t>;

    /** Why a step cannot run over a signal in parts. */
    struct Whole {
        std::string why;
    };

    /**
     * How a value lies along the signal: entry e of its axis reads the samples from e * apart + first up to e * apart + end.
     * Both are as wide as they may be where an entry does not begin at a whole sample.
     */
    struct Reach {
        size_t axis {};
        /** Samples from one entry to the next, as a fraction in its lowest terms. */
        int64_t samples { 1 };
        int64_t entries { 1 };
        int64_t first { 0 };
        int64_t end { 1 };
        /** It says how long the signal is, or where in a part an entry is, and nothing of the samples. */
        bool counts { false };

        /** A number of entries in samples, rounded down. */
        [[nodiscard]] int64_t down(int64_t steps) const
        {
            const int64_t product = steps * samples;
            return product >= 0 ? product / entries : -((-product + entries - 1) / entries);
        }
        [[nodiscard]] int64_t up(int64_t steps) const { return -down(-steps); }

        void scale(int64_t more_samples, int64_t more_entries)
        {
            samples *= more_samples;
            entries *= more_entries;
            const int64_t common = std::gcd(samples, entries);
            samples /= common;
            entries /= common;
        }

        /** Entry e now reads what entries e * stride + from up to e * stride + until did. */
        void window(int64_t stride, int64_t from, int64_t until)
        {
            first += down(from);
            end += up(until - 1);
            scale(stride, 1);
        }
    };

    [[nodiscard]] uint64_t product(const Shape& shape, size_t from, size_t until)
    {
        return std::accumulate(shape.begin() + static_cast<std::ptrdiff_t>(from), shape.begin() + static_cast<std::ptrdiff_t>(until), uint64_t { 1 }, std::multiplies<> {});
    }

    [[noreturn]] void whole(std::string why) { throw Whole { std::move(why) }; }

    /** What becomes of the reach of a step's first value that lies along the signal. */
    class Along {
    public:
        const Graph::Step& step;
        std::vector<Shape> from;
        /** Which of them lie along the signal. */
        std::vector<std::optional<Reach>> reaches;
        Shape result;

        /** Those of a step that gives every entry from the same entry of each value. */
        [[nodiscard]] Reach together() const
        {
            std::optional<Reach> out;
            for (size_t i = 0; i < reaches.size(); ++i) {
                if (!reaches[i]) {
                    continue;
                }
                Reach next = *reaches[i];
                next.axis += result.size() - from[i].size();
                if (next.counts) {
                    whole("counts from where a part begins, and not from the beginning of the signal");
                }
                if (!out) {
                    out = next;
                    continue;
                }
                if (out->axis != next.axis || out->samples != next.samples || out->entries != next.entries) {
                    whole("puts values together that do not go along the signal alike");
                }
                out->first = std::min(out->first, next.first);
                out->end = std::max(out->end, next.end);
            }
            return *out;
        }

        /** That of the one value a step reads along the signal. */
        [[nodiscard]] Reach only(size_t which = 0) const
        {
            if (!reaches[which] || std::ranges::count_if(reaches, [](const auto& reach) { return reach.has_value(); }) != 1) {
                whole("reads more than one value along the signal");
            }
            if (reaches[which]->counts) {
                whole("counts from where a part begins, and not from the beginning of the signal");
            }
            return *reaches[which];
        }

        /** As only, for a step that leaves the axis as it is and does not read along it. */
        [[nodiscard]] Reach beside(size_t axis, std::string_view does) const
        {
            const Reach reach = only();
            if (reach.axis == axis) {
                whole(std::format("{} the whole signal", does));
            }
            return reach;
        }

        /** A layer with a window along each of some last axes. */
        template <typename Windowed>
        [[nodiscard]] Reach windowed(size_t axes, Windowed axis_of) const
        {
            Reach reach = only();
            const size_t spatial = from[0].size() - axes;
            if (reach.axis >= spatial) {
                const auto [kernel, stride, pad, dilation] = axis_of(reach.axis - spatial);
                reach.window(stride, -int64_t { pad }, int64_t { dilation } * (int64_t { kernel } - 1) + 1 - int64_t { pad });
            } else if (reach.axis + 1 == spatial) {
                whole("has the signal along its channels");
            }
            return reach;
        }

        struct Window {
            uint32_t kernel;
            uint32_t stride;
            uint32_t pad;
            uint32_t dilation;
        };

        template <typename Axis>
        [[nodiscard]] static Window of(const Axis& axis) { return { axis.kernel, axis.stride, axis.pad, axis.dilation }; }

        Reach operator()(const FrameAudio& layer) const
        {
            Reach reach = only();
            reach.window(layer.chunk_size, 0, int64_t { layer.context } + layer.chunk_size);
            reach.axis = 0;
            return reach;
        }

        Reach operator()(const Conv1d& layer) const
        {
            return windowed(1, [&](size_t) { return Window { layer.kernel, layer.stride, layer.pad, layer.dilation }; });
        }

        Reach operator()(const GroupedConv1d& layer) const
        {
            return windowed(1, [&](size_t) { return Window { layer.kernel, layer.stride, layer.pad, 1 }; });
        }

        Reach operator()(const Conv2d& layer) const
        {
            return windowed(2, [&](size_t axis) {
                const auto along = axis == 0 ? layer.down() : layer.along();
                return Window { axis == 0 ? layer.kernel_h : layer.kernel_w, along.stride, along.pad, along.dilation };
            });
        }

        Reach operator()(const Conv3d& layer) const
        {
            return windowed(3, [&](size_t axis) { return of(axis == 0 ? layer.depth : axis == 1 ? layer.height : layer.width); });
        }

        Reach operator()(const Pool& layer) const
        {
            Reach reach = only();
            const size_t spatial = from[0].size() - 3;
            if (reach.axis >= spatial) {
                const auto window = of(reach.axis == spatial ? layer.depth : reach.axis == spatial + 1 ? layer.height : layer.width);
                reach.window(window.stride, -int64_t { window.pad }, int64_t { window.dilation } * (int64_t { window.kernel } - 1) + 1 - int64_t { window.pad });
            }
            return reach;
        }

        Reach operator()(const MaxPool& layer) const
        {
            Reach reach = only();
            if (reach.axis + 2 >= from[0].size()) {
                reach.window(layer.stride, -int64_t { layer.pad }, int64_t { layer.kernel } - layer.pad);
            }
            return reach;
        }

        Reach operator()(const ConvTranspose& layer) const
        {
            Reach reach = reaches[0] && reaches[0]->counts ? *reaches[0] : only();
            const size_t behind = from[0].size() - 1 - reach.axis;
            if (reach.axis == 1) {
                whole("has the signal along its channels");
            }
            if (reach.axis == 0) {
                return reach;
            }
            const auto& axis = behind == 0 ? layer.width : behind == 1 ? layer.height : layer.depth;
            reach.scale(1, axis.stride);
            reach.first += reach.down(int64_t { axis.pad } - int64_t { axis.dilation } * (int64_t { axis.kernel } - 1));
            reach.end += reach.up(axis.pad);
            return reach;
        }

        Reach operator()(const Linear& /*layer*/) const { return beside(from[0].size() - 2, "weighs"); }

        Reach operator()(const Lstm& layer) const { return recurrent(layer.reverse); }
        Reach operator()(const Gru& layer) const { return recurrent(layer.reverse); }
        Reach operator()(const Rnn& layer) const { return recurrent(layer.reverse); }

        Reach operator()(const Recall& /*layer*/) const { whole("has as many rows as the signal is long"); }
        Reach operator()(const Retain& /*layer*/) const { whole("keeps the whole signal for the next run"); }

        Reach operator()(const Normalize& layer) const { return beside(layer.axis, "normalises by"); }
        Reach operator()(const Rotate& /*layer*/) const { whole("turns each entry by where it is in the signal"); }
        Reach operator()(const Softmax& layer) const { return beside(layer.axis, "weighs"); }
        Reach operator()(const AttentionScores& /*layer*/) const { whole("attends to the whole signal"); }
        Reach operator()(const AttentionMix& /*layer*/) const { whole("attends to the whole signal"); }
        Reach operator()(const DeformAttention& /*layer*/) const { whole("attends to places anywhere in the signal"); }

        Reach operator()(const Add& /*layer*/) const { return together(); }
        Reach operator()(const Combine& /*layer*/) const { return together(); }

        Reach operator()(const Map& layer) const
        {
            Reach reach = reaches[0].value();
            if (reach.counts && layer.function == Activation::None && layer.scale == 0.0F) {
                reach.counts = false;
                reach.first = 0;
                reach.end = std::max<int64_t>(reach.up(1), 1);
                return reach;
            }
            return only();
        }

        Reach operator()(const Lookup& /*layer*/) const
        {
            Reach reach = only();
            ++reach.axis;
            return reach;
        }

        Reach operator()(const Positions& layer) const
        {
            Reach reach = *reaches[0];
            reach.counts = reach.axis == layer.like;
            reach.axis = 0;
            return reach;
        }

        Reach operator()(const Pad& layer) const
        {
            Reach reach = only();
            if (reach.axis == layer.axis) {
                reach.first -= reach.up(layer.before);
                reach.end -= reach.down(layer.before);
            }
            return reach;
        }

        Reach operator()(const Reduce& layer) const
        {
            Reach reach = beside(layer.axis, "joins");
            reach.axis -= result.size() < from[0].size() && reach.axis > layer.axis ? 1 : 0;
            return reach;
        }

        Reach operator()(const Scan& layer) const { return beside(layer.axis, "runs on over"); }
        Reach operator()(const Fourier& layer) const { return beside(layer.axis, "transforms"); }
        Reach operator()(const Sort& layer) const { return beside(layer.axis, "sorts"); }
        Reach operator()(const Largest& /*layer*/) const { return beside(from[0].size() - 1, "looks for the largest in"); }

        Reach operator()(const Magnitude& /*layer*/) const { return beside(1, "halves"); }

        Reach operator()(const PixelShuffle& layer) const
        {
            Reach reach = only();
            const size_t rank = from[0].size();
            if (reach.axis + 3 == rank) {
                whole("has the signal along its channels");
            }
            if (reach.axis + 2 >= rank) {
                reach.scale(1, layer.factor);
                reach.first -= reach.up(int64_t { layer.factor } - 1);
            }
            return reach;
        }

        Reach operator()(const Resize& /*layer*/) const
        {
            const Reach reach = only();
            if (reach.axis + 2 >= from[0].size()) {
                whole("makes one size of any length of signal");
            }
            return reach;
        }

        Reach operator()(const GridSample& /*layer*/) const
        {
            const Reach reach = together();
            if (reach.axis != 0) {
                whole("samples places anywhere in the signal");
            }
            return reach;
        }

        Reach operator()(const Gather& layer) const
        {
            const Reach reach = together();
            if (reach.axis == layer.axis) {
                whole("picks places anywhere in the signal");
            }
            return reach;
        }

        Reach operator()(const Scatter& layer) const
        {
            const Reach reach = together();
            if (reach.axis == layer.axis) {
                whole("writes places anywhere in the signal");
            }
            return reach;
        }

        Reach operator()(const Constant& /*layer*/) const { whole("reads the signal"); }

        Reach operator()(const Columns& /*layer*/) const { whole("copies a fixed number of columns"); }

        Reach operator()(const Concat& layer) const
        {
            const Reach reach = together();
            if (reach.axis == layer.axis) {
                whole("joins something to the end of the signal");
            }
            return reach;
        }

        Reach operator()(const Slice& layer) const
        {
            if (reaches.size() > 1 && reaches[0] && reaches[0]->axis != layer.axis && !reaches[1]) {
                Reach reach = *reaches[0];
                return reach;
            }
            if (!reaches[0]) {
                whole("cuts a value as long as the signal is");
            }
            Reach reach = *reaches[0];
            if (reach.counts) {
                whole("counts from where a part begins, and not from the beginning of the signal");
            }
            if (reach.axis != layer.axis) {
                return reach;
            }
            if (!step.numbers.empty() || layer.from_end || (from.size() < 2 && layer.count != 0)) {
                whole("takes a part of the signal that does not move with it");
            }
            reach.first += reach.down(layer.first);
            reach.end += reach.up(layer.first);
            return reach;
        }

        Reach operator()(const Permute& layer) const
        {
            Reach reach = *reaches[0];
            reach.axis = static_cast<size_t>(std::ranges::find(layer.order, static_cast<uint32_t>(reach.axis)) - layer.order.begin());
            return reach;
        }

        /** The axis may be split into more entries or take in those of axes behind it, as long as those ahead stay. */
        Reach operator()(const Reshape& /*layer*/) const
        {
            Reach reach = *reaches[0];
            const Shape& before = from[0];
            const uint64_t outer = product(before, 0, reach.axis);
            const uint64_t inner = product(before, reach.axis + 1, before.size());
            size_t axis = 0;
            uint64_t ahead = 1;
            while (axis < result.size() && (ahead < outer || (result[axis] == 1 && before[reach.axis] != 1))) {
                ahead *= result[axis++];
            }
            if (ahead != outer || axis == result.size()) {
                whole("splits the signal among other axes");
            }
            const uint64_t behind = product(result, axis + 1, result.size());
            if (inner % behind == 0) {
                const auto split = static_cast<int64_t>(inner / behind);
                reach.scale(1, split);
                reach.first -= reach.up(split - 1);
            } else if (behind % inner == 0) {
                const auto joined = static_cast<int64_t>(behind / inner);
                reach.window(joined, 0, joined);
            } else {
                whole("splits the signal among other axes");
            }
            reach.axis = axis;
            return reach;
        }

        Reach operator()(const Graph::Custom& /*layer*/) const { whole("reads the signal by functions of the program's own, which do not say how"); }

    private:
        [[nodiscard]] Reach recurrent(bool reverse) const
        {
            const Reach reach = only();
            if (reach.axis + 2 == from[0].size() && reverse) {
                whole("reads the signal from its end");
            }
            return reach;
        }
    };

}

std::expected<InferenceGraph::Stream, std::string> InferenceGraph::stream_settings(Value input) const
{
    const auto refuse = [](std::string why) { return std::unexpected(std::format("how the graph reads a stream cannot be worked out: {}", why)); };

    const auto at = std::ranges::find(m_inputs, input.index, &Value::index);
    if (at == m_inputs.end()) {
        return refuse(std::format("value {} is not an input", input.index));
    }
    if (m_streamed) {
        return refuse("the graph is one already");
    }
    const auto position = static_cast<size_t>(at - m_inputs.begin());
    const Shape& declared = m_input_specs[position].shape;
    const auto open = std::ranges::find(declared, 0U);
    if (open == declared.end() || std::ranges::count_if(declared, [](uint64_t extent) { return extent != 1; }) != 1) {
        return refuse(std::format("the input is {}, and a stream is one channel of any length", TensorKernels::detail::shape_text(declared)));
    }

    std::string why;
    const auto plan_for = [&](uint64_t length) -> std::optional<InferencePlan> {
        auto specs = m_input_specs;
        std::ranges::replace(specs[position].shape, uint64_t { 0 }, length);
        specs[position] = Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), specs[position].shape);
        auto plan = this->plan(specs, std::vector<uint32_t>(m_numbers, 1U));
        if (!plan) {
            why = std::move(plan.error());
            return std::nullopt;
        }
        return std::move(*plan);
    };
    std::optional<InferencePlan> plan;
    uint64_t longest = 0;
    for (const uint64_t length : { uint64_t { 65536 }, uint64_t { 16384 }, uint64_t { 4096 }, uint64_t { 1024 }, uint64_t { 256 }, uint64_t { 64 }, uint64_t { 16 } }) {
        if ((plan = plan_for(length))) {
            longest = length;
            break;
        }
    }
    if (!plan) {
        return refuse(why);
    }

    std::vector<std::optional<Reach>> reaches(m_values);
    reaches[input.index] = Reach { .axis = static_cast<size_t>(open - declared.begin()) };
    for (size_t i = 0; i < m_steps.size(); ++i) {
        const auto& step = m_steps[i];
        if (std::ranges::none_of(step.from, [&](Value value) { return reaches[value.index].has_value(); })) {
            continue;
        }
        Along along { .step = step, .from = {}, .reaches = {}, .result = plan->values[step.result.index].shape };
        for (const Value value : step.from) {
            along.from.push_back(plan->values[value.index].shape);
            along.reaches.push_back(reaches[value.index]);
        }
        try {
            reaches[step.result.index] = std::visit(along, step.layer);
        } catch (const Whole& reason) {
            return refuse(std::format("step {}, {}, {}", i, std::visit([]<typename T>(const T&) { return Reflect::short_type_name<T>(); }, step.layer), reason.why));
        }
    }

    Stream settings;
    int64_t hop = 1;
    std::vector<Value> growing;
    for (const auto& list : { m_outputs, m_kept }) {
        for (const Value value : list) {
            if (const auto& reach = reaches[value.index]) {
                if (reach->counts) {
                    return refuse(std::format("value {} counts from where a part begins, and not from the beginning of the signal", value.index));
                }
                hop = std::lcm(hop, reach->samples);
                growing.push_back(value);
            }
        }
    }
    if (growing.empty()) {
        return refuse("nothing the graph gives goes along the signal");
    }

    /** How many results a run over this many samples gives. None where the graph does not take so few. */
    const auto results_of = [&](uint64_t length) -> uint64_t {
        const auto some = plan_for(length);
        uint64_t results = some ? std::numeric_limits<uint64_t>::max() : 0;
        for (const Value value : some ? growing : std::vector<Value> {}) {
            const auto& reach = *reaches[value.index];
            results = std::min(results, some->values[value.index].shape[reach.axis] / static_cast<uint64_t>(hop / reach.samples * reach.entries));
        }
        return results;
    };
    const uint64_t results = results_of(longest);
    if (results == 0) {
        return refuse(std::format("{} samples do not give one result", longest));
    }
    uint64_t least = longest > static_cast<uint64_t>(hop) ? longest - static_cast<uint64_t>(hop) + 1 : 1;
    for (uint64_t most = longest; least < most;) {
        const uint64_t middle = least + (most - least) / 2;
        if (results_of(middle) == results) {
            most = middle;
        } else {
            least = middle + 1;
        }
    }
    const int64_t alone = static_cast<int64_t>(least) - static_cast<int64_t>(results - 1) * hop;
    if (alone + hop <= 1) {
        return refuse("it pads so far that it gives more results than the signal has to say");
    }
    const int64_t after = std::max<int64_t>(alone, 1);

    int64_t context = 0;
    for (const Value value : growing) {
        const auto& reach = *reaches[value.index];
        const int64_t last = reach.up(hop / reach.samples * reach.entries - 1);
        context = std::max({ context, (-reach.first + hop - 1) / hop, (reach.end + last - after + hop - 1) / hop });
    }
    settings.hop_size = static_cast<uint32_t>(hop);
    settings.after = static_cast<uint32_t>(after);
    settings.context = static_cast<uint32_t>(context);
    return settings;
}

void InferenceGraph::stream(Value input)
{
    const auto settings = stream_settings(input);
    if (!settings) {
        TensorKernels::detail::refuse(std::format("InferenceGraph: {}", settings.error()));
    }
    stream(input, *settings);
}

} // namespace MayaFlux::Yantra
