#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#include "Layers.hpp"
#include "WeightPacking.hpp"

#include <expected>

/**
 * @file InferenceGraph.hpp
 * @brief A trained model as a value: its steps, its weights and the state it keeps.
 */

namespace MayaFlux::Kakshya {
class TensorContainer;
}

namespace MayaFlux::Yantra {

struct DependencyStage;

/**
 * @brief A float32 layout of this shape, whose axes have the roles of another's.
 *
 * Axes keep their roles when only extents of 1 come or go between the two shapes, and have none otherwise.
 */
[[nodiscard]] MAYAFLUX_API Kakshya::TensorSpec with_roles_of(const Kakshya::TensorSpec& of, std::vector<uint64_t> shape);

/**
 * @brief The Slice a run makes, given none, one or both of its numbers.
 * @param numbers Where it begins, and then how many it takes.
 */
[[nodiscard]] inline TensorKernels::Slice with_numbers(TensorKernels::Slice layer, std::span<const uint32_t> numbers)
{
    layer.first = numbers.empty() ? layer.first : numbers[0];
    layer.count = numbers.size() < 2 ? layer.count : numbers[1];
    return layer;
}

/**
 * @struct InferencePlan
 * @brief The shape of every value of an InferenceGraph for one size of input, and where each lies in memory.
 */
struct InferencePlan {
    /** @brief Which memory a value lies in. */
    enum class Home : uint8_t {
        Input, ///< The memory the input was given in
        Scratch, ///< One buffer shared by the values nobody reads after the run
        Weight, ///< That of the weight a Constant gives, which nothing writes over
        State, ///< That of the state a Recall gives, which is then read and changed where it lies
        Own ///< A buffer of its own, readable after the run
    };

    /**
     * @struct Place
     * @brief Where one value lies.
     */
    struct Place {
        Home home { Home::Scratch };
        /** The value whose memory this is: its own index, or that of the value it is a Reshape of. */
        uint32_t root {};
        /** First float in the scratch buffer. 0 in the others. */
        size_t offset {};
        /** Index of the weight, for a value whose home is one. */
        uint32_t weight {};
        /** Index of the state, for a value whose home is one. */
        uint32_t state {};
    };

    /**
     * @struct Step
     * @brief What one step needs besides its values.
     */
    struct Step {
        /** First float of memory the step works in, for a step that needs some. */
        std::optional<size_t> work;
        /** The step works in place, so its first input is copied to the result first. */
        bool copies_input { false };
        /** Steps with the same number need nothing of each other and run at the same time. */
        uint32_t group {};
    };

    std::vector<Kakshya::TensorSpec> values; ///< Layout of each value, by its index
    std::vector<Place> places; ///< Place of each value, by its index
    std::vector<Step> steps; ///< One for each step of the graph
    std::vector<std::vector<uint64_t>> states; ///< Shape of each state when the run begins
    std::vector<std::vector<uint64_t>> next_states; ///< Shape of each after it, another only for one that grows
    std::vector<uint32_t> order; ///< The steps in the order they run, group after group
    size_t scratch {}; ///< Floats the scratch buffer needs
};

/**
 * @class InferenceGraph
 * @brief A trained model as a list of typed steps over values, weights and state.
 *
 * The graph describes a model and runs nothing. It is a plain value, made in code
 * or read from data, and plan() works out every shape and where everything lies,
 * or says which step cannot run and why. That needs no device.
 *
 * Values hold float32 in C order. A layer names its extents channels first, and a
 * value whose axes have roles is refused where a kernel needs channels on an axis
 * that has another role, even when the extents agree.
 *
 * @code
 * InferenceGraph graph;
 * const auto audio = graph.input(TensorSpec::contiguous(TensorDType::of<float>(), { 1, 1, 0 }));
 * const auto taps = graph.weight({ "conv.weight", { 8, 1, 5 } });
 * const auto filtered = graph.add(TensorKernels::Conv1d { .c_in = 1, .c_out = 8, .kernel = 5 }, { audio }, { taps });
 * graph.output(filtered);
 * @endcode
 */
class MAYAFLUX_API InferenceGraph {
public:
    /** @brief A value of this graph: an input, or what a step gives. */
    struct Value {
        uint32_t index {};
    };

    /** @brief A weight of this graph. A run only reads it. */
    struct Weight {
        uint32_t index {};
    };

    /** @brief State of this graph, zero at first. */
    struct State {
        uint32_t index {};
    };

    /** @brief A number of this graph, given at each run. */
    struct Number {
        uint32_t index {};
    };

    /** @brief What a run finds in a state. */
    enum class StateUse : uint8_t {
        Carried, ///< What the run before left, for a stream
        Fresh ///< Zeros, as if every run were the first
    };

    /**
     * @struct Stream
     * @brief How a model is run over a signal that arrives in parts.
     *
     * A sample is one entry along an axis of the input, with all the input has beside it: a number, a value for each
     * of several sensors, a row of features, or a picture. Result r stands at sample r * hop_size. What a model
     * carries in its states needs no context.
     */
    struct Stream {
        /** Samples from one result to the next. Where settings are read from a file, 0 has them worked out. */
        uint32_t hop_size {};
        /** Samples a result reads before the one it stands at. Silence stands before the first. */
        uint32_t before {};
        /** Samples it reads from that one on. */
        uint32_t after {};
        /** Results on either side of it that it depends on. They are run again with it and dropped. */
        uint32_t context {};
        /** Most results one run gives. The memory of a run grows with it. */
        uint32_t max_results { 512 };
        /** Axis of the input the samples follow each other along. Found where one extent is free, or only one is not 1. */
        std::optional<uint32_t> axis {};

        bool operator==(const Stream&) const = default;
    };

    /**
     * @struct StreamedInput
     * @brief The inputs that are streams, and the numbers that cut what a run gives to the results asked for.
     */
    struct StreamedInput {
        /**
         * @struct Cut
         * @brief Where the results asked for begin and how many there are, for outputs of one size.
         */
        struct Cut {
            /** Extent one result has in the output. */
            uint32_t size {};
            Number first;
            Number count;
        };

        /**
         * @struct Result
         * @brief How the results lie in an output or a kept value that grows with the input.
         */
        struct Result {
            Value value;
            /** Axis the results follow each other along. */
            uint32_t axis {};
            /** Shape of the value over one result. */
            std::vector<uint64_t> shape;
        };

        /** @brief One input that is a stream. Its settings name the axis. */
        struct Along {
            Value input;
            Stream settings;
        };

        /** The first of them, and its settings. */
        Value input;
        Stream settings;
        /** The others, whose samples arrive beside those of the first. */
        std::vector<Along> beside;
        std::vector<Cut> cuts;
        /** One for each output and kept value that grows with the input, as outputs() and kept() name them. */
        std::vector<Result> results;

        /** @brief Every input that is a stream, the first ahead. */
        [[nodiscard]] std::vector<Along> every() const
        {
            std::vector<Along> out { { .input = input, .settings = settings } };
            out.insert(out.end(), beside.begin(), beside.end());
            return out;
        }
    };

    /**
     * @struct CustomCall
     * @brief What a Custom step is given when it runs: a device address for everything it named.
     */
    struct CustomCall {
        std::span<const Kakshya::TensorSpec> inputs;
        std::span<const uint64_t> input_addresses;
        std::span<const uint64_t> weight_addresses;
        std::span<const uint64_t> state_addresses;
        std::span<const uint32_t> numbers;
        const Kakshya::TensorSpec& result;
        uint64_t result_address {};
    };

    /**
     * @struct Custom
     * @brief A step made of the caller's own functions, for a kernel the graph has no layer for.
     */
    struct Custom {
        /** The layout of the result for these inputs, or why they cannot be taken. It is the same whatever the numbers are. */
        std::function<std::expected<Kakshya::TensorSpec, std::string>(std::span<const Kakshya::TensorSpec>)> shape;
        /** The stages that write the result. They may run beside those of steps that share nothing with this one, so they touch only what the call names. They read the inputs and never write them, but for the first of a step that is in_place. */
        std::function<std::vector<DependencyStage>(const CustomCall&)> stages;
        /**
         * The stages change the first input where it lies, to a result of as many elements. They find its values at
         * result_address, which is also its input address, and what they leave alone stays as it was. The step
         * takes the memory of the input, or a copy when something else still reads it.
         */
        bool in_place { false };
    };

    /** @brief Every kind of step. */
    using Layer = std::variant<
        TensorKernels::FrameAudio, TensorKernels::Conv1d, TensorKernels::GroupedConv1d, TensorKernels::Conv2d, TensorKernels::Conv3d, TensorKernels::ConvTranspose,
        TensorKernels::Linear, TensorKernels::Lstm, TensorKernels::Gru, TensorKernels::Rnn, TensorKernels::Recall, TensorKernels::Retain, TensorKernels::Normalize, TensorKernels::Rotate, TensorKernels::Softmax,
        TensorKernels::AttentionScores, TensorKernels::AttentionMix, TensorKernels::DeformAttention,
        TensorKernels::Add, TensorKernels::Combine, TensorKernels::Map, TensorKernels::Pad, TensorKernels::Reduce, TensorKernels::Scan, TensorKernels::Fourier, TensorKernels::Magnitude,
        TensorKernels::MaxPool, TensorKernels::Pool, TensorKernels::PixelShuffle, TensorKernels::Resize, TensorKernels::GridSample, TensorKernels::Largest, TensorKernels::Sort, TensorKernels::Gather, TensorKernels::Scatter,
        TensorKernels::Constant, TensorKernels::Positions, TensorKernels::Lookup, TensorKernels::Columns, TensorKernels::Concat, TensorKernels::Slice,
        TensorKernels::Permute, TensorKernels::Reshape, Custom>;

    /**
     * @struct Step
     * @brief One layer with what it reads and the value it gives.
     */
    struct Step {
        /** @brief Along which axis of the result there are only so many, and the value of one number that says how many. */
        struct Limit {
            Value count;
            uint32_t axis {};
        };

        Layer layer;
        std::vector<Value> from;
        std::vector<Weight> weights;
        std::vector<State> states;
        std::vector<Number> numbers;
        Value result;
        std::optional<Limit> limit {};
    };

    /**
     * @struct Part
     * @brief A run of another weight.
     */
    struct Part {
        Weight of;
        size_t first {};
    };

    /**
     * @struct WeightSource
     * @brief Where a weight comes from: a tensor of the checkpoint, values held here or on the device, or part of another weight.
     */
    struct WeightSource {
        std::variant<TensorKernels::TensorRequirement, std::shared_ptr<const Kakshya::TensorData>, std::shared_ptr<Kakshya::TensorContainer>, Part> from;
        std::vector<uint64_t> shape;
    };

    /**
     * @brief Declare an input.
     * @param spec A contiguous float32 layout. An extent of 0 is free and is given to plan().
     */
    Value input(Kakshya::TensorSpec spec);

    /** @brief A weight read from the checkpoint, by the name and shape it has there. */
    Weight weight(TensorKernels::TensorRequirement tensor);

    /** @brief A weight whose values are given here, such as one computed or folded from others. */
    Weight weight(Kakshya::TensorData values);

    /**
     * @brief A weight that lies on the device already, such as InferenceExecutionContext::weight gives of another context.
     *
     * It is read where it is and kept for as long as the graph is, so models that share
     * weights hold them once.
     *
     * @param held A tensor of float32 held on the device, whose values are in place before the graph first runs.
     */
    Weight weight(std::shared_ptr<Kakshya::TensorContainer> held);

    /**
     * @brief A run of another weight under a shape of its own, such as the queries in PyTorch's in_proj_weight.
     * @param of The weight it lies in.
     * @param first Elements of that weight before it.
     * @param shape Shape of the run.
     */
    Weight part(Weight of, size_t first, std::vector<uint64_t> shape);

    /**
     * @brief State of this shape.
     *
     * Extents of 0 ahead of the last two follow the input of the recurrent layer that keeps it. Only a Fresh state has those.
     * A Carried one may have a first extent of 0, a row for each of those a Recall is given. Where there are more than in the
     * run before, the earlier rows keep what they hold.
     * A Carried one may also have one extent of 0 anywhere that no Recall is given a length for. It grows: it begins with
     * nothing along that axis, and is then as long as what the run before left in it with Retain.
     *
     * @param start What it holds at first, and in a row that is new.
     */
    State state(std::vector<uint64_t> shape, StateUse use = StateUse::Carried, float start = 0.0F);

    /** @brief State that is carried from run to run and holds what this weight does at first, in its shape. */
    State state_from(Weight start);

    /**
     * @brief Let an input be what a value of the run before was, on the device and with nothing to set.
     *
     * For a model that is given its state and gives it back, or any result that feeds the next run:
     * @code
     * auto cell = *read_exported_model("cell.pt2");
     * const auto inputs = cell.graph.inputs();
     * const auto outputs = cell.graph.outputs();
     * cell.graph.carry(inputs[1], outputs[1]);
     * cell.graph.carry(inputs[2], outputs[2]);
     * @endcode
     *
     * It is no longer one of inputs(). Every next is taken as the run leaves it, so two may change places.
     * InferenceExecutionContext::reset_state starts again. The next value is the input's shape, which steps added before
     * this call can see to. Call it before stream().
     *
     * A carried input may grow, such as the keys and values a model that generates joins to those of every step before. Its
     * length along the one extent that is free is then that of the next value, and the first run is given none of it:
     * @code
     * step.graph.carry(inputs[1], outputs[1]);
     * step.graph.carry(inputs[2], outputs[2]);
     * @endcode
     *
     * @param input An input, of a fixed shape but for one extent at most.
     * @param next A value of this graph.
     * @param start What the input holds in the first run, and in a row that is new.
     * @param rows For an input whose first extent is free and that does not grow, another input with as many rows. Rows are
     *        added and taken away at the end, and the others keep what they hold.
     * @throws std::invalid_argument When the value is not an input, is the stream, has more than one free extent, or has
     *         rows and no free first extent.
     */
    void carry(Value input, Value next, float start = 0.0F, std::optional<Value> rows = std::nullopt);

    /**
     * @brief Declare a number that each run is given.
     *
     * For what a run decides and its inputs do not say, such as which frames of a result are wanted:
     * @code
     * const auto first = graph.number();
     * const auto count = graph.number();
     * graph.output(graph.add(TensorKernels::Slice { .axis = 0 }, { scores }, { first, count }));
     * @endcode
     */
    Number number();

    /**
     * @brief Declare that an input is a stream, of which each run is given the next part.
     *
     * InferenceExecutionContext::advance then takes samples in parts of any size and works out
     * what each run reads. Call this once the outputs and kept values are declared:
     * @code
     * auto model = *read_exported_model("pitch.pt2");
     * model.graph.stream(model.graph.inputs()[0], { .hop_size = 256, .after = 256, .context = 11 });
     * @endcode
     *
     * With context, each output and kept value that grows with the input is cut to the results
     * asked for, and outputs() and kept() then name what is left. Take the values from there.
     *
     * The settings say what the model is, and a context that is too short gives other numbers than
     * one run over the whole signal does. A model that attends to all of its input, or averages
     * over it, has no context that is long enough.
     *
     * @param input An input of a fixed shape but for one extent at most. One that leaves its length free runs over as many results
     *        as there are, and one of a fixed length over one result at a time.
     * @param settings What a result reads. Numbers the graph has already are taken as 1 to find how the outputs grow.
     * @throws std::invalid_argument When the settings do not describe the graph, with the reason: an output does not
     *         grow by the same extent for every result, state is carried and there is context, or state starts
     *         from zero on every run and there is none.
     */
    void stream(Value input, Stream settings);

    /**
     * @brief Declare that several inputs are streams, such as sound and the pictures that go with it.
     *
     * Result r stands at sample r * hop_size of each, by its own hop, so they may come at different paces and in
     * parts of different sizes. InferenceExecutionContext::append takes the next samples of each, and a result is there
     * once every input has what it reads.
     *
     * @throws std::invalid_argument As above, and when an input is named twice or the contexts differ.
     */
    void stream(std::span<const StreamedInput::Along> inputs);

    /**
     * @brief As above, with the settings worked out from the layers. See stream_settings.
     * @throws std::invalid_argument When they cannot be, with the step that prevents it.
     */
    void stream(Value input);

    /**
     * @brief Work out how this graph reads an input as a stream, from its strides, windows and padding.
     *
     * The hop is the strides multiplied, and the context reaches as far as the padding inside the model does. A
     * recurrent layer needs none where its state is carried. What has to see the whole signal cannot be a stream:
     * attention, a normalisation, sum or transform along the signal, or a layer that reads it backwards. Nothing
     * can be said of a Custom step that reads the signal.
     *
     * @param input An input that leaves its length free, and nothing else.
     * @return The settings, with the default max_results, or the first step that prevents them and the reason.
     */
    [[nodiscard]] std::expected<Stream, std::string> stream_settings(Value input) const;

    /**
     * @brief Append a step.
     * @param layer What the step does.
     * @param from Values it reads, in the order its layer names them.
     * @param weights Weights it reads: the weight and then the bias, where a layer has both.
     * @param states State it continues.
     * @param numbers Numbers it reads at each run. A Slice takes where it begins and then how many, and a Custom step any.
     * @return The value it gives.
     */
    Value add(Layer layer, std::vector<Value> from, std::vector<Weight> weights = {}, std::vector<State> states = {}, std::vector<Number> numbers = {});

    /** @brief As above, for a step that reads numbers and neither weights nor state. */
    template <std::same_as<Number> Named>
    Value add(Layer layer, std::vector<Value> from, std::initializer_list<Named> numbers)
    {
        return add(std::move(layer), std::move(from), {}, {}, std::vector<Number>(numbers));
    }

    /**
     * @brief Compute only as many of a value's entries as a count made on the device says.
     *
     * For values that have room for the most there can be, such as the points a model finds in a frame, of which
     * there are often few. The entries past the count then hold anything, so nothing may read them: cut them
     * off, or fill them by a Combine with Positions.
     *
     * It saves work where the kernel goes along that axis last: the first axis, past any of 1, of a Map, Combine,
     * Add, Slice, Gather, Permute, Pad, Reduce or Conv1d, and the last axis of a Linear. Any other step runs over all.
     *
     * @param of What a step gives.
     * @param count A value of one number, made before that step. One that is no whole number is rounded up.
     * @param axis Axis of the value the entries lie along.
     * @throws std::invalid_argument When no step gives the value, or the count is made after it.
     */
    void limit(Value of, Value count, uint32_t axis = 0);

    /** @brief Give a value memory of its own, so that it can be read after a run or taken by something else on the device. */
    void keep(Value value);

    /** @brief As keep, and name it as a result of the model. InferenceExecutionContext::submit sends it to the host with the run. */
    void output(Value value);

    /**
     * @brief Keep a value and call it by a name, by which named() gives it.
     *
     * For what a model works out on its way, such as what one of its layers gives. One name may have several values.
     */
    void name(Value value, std::string name);

    /**
     * @brief The values of a name, in the order they were given it. Empty for one that nothing has.
     * @code
     * const auto block = context.graph().named("encoder.layers.3");
     * const auto features = context.tensor(block.front());
     * @endcode
     */
    [[nodiscard]] std::vector<Value> named(std::string_view name) const;

    /** @brief Every name and its value, in the order they were given. */
    [[nodiscard]] const std::vector<std::pair<std::string, Value>>& names() const noexcept { return m_names; }

    /**
     * @brief Let go of the values of the weights held here, once they are on a device.
     *
     * The graph keeps their shapes and can still be planned. A context cannot be made from it again.
     */
    void release_values();

    /**
     * @brief Take out the steps nothing reads the result of, and the weights only they read.
     *
     * A step that keeps state stays. Values keep their index, and what part() and weight() gave before no longer
     * names a weight. Call it once the outputs and kept values are declared, as read_exported_model does.
     */
    void drop_unread();

    /**
     * @brief Keep weights on the device in half precision, which takes half the memory. Off unless asked for.
     *
     * For a model whose weights are too large for a card, or that was published in half precision, in which case
     * nothing is lost. Any other loses what a half cannot hold, about 3 digits being left. It is not faster.
     *
     * Those a Linear, a Lookup, a Conv1d or a Conv2d reads are halved, which in a large model is nearly all. Biases and
     * the weights of other layers stay float32, as does one with a value past 65504 and what is computed from them all.
     *
     * Set it before a context is made.
     */
    void halve_weights(bool halve = true) { m_halves_weights = halve; }
    [[nodiscard]] bool halves_weights() const noexcept { return m_halves_weights; }

    /**
     * @brief How much more scratch memory a plan may take to run steps at the same time.
     *
     * Steps that need nothing of each other run together where their values do not share
     * memory, which takes more of it than one step after another does.
     *
     * @param most Times what one after another takes. 1.25 unless set. Below 1 every step runs by itself.
     */
    void memory_for_concurrency(float most) { m_concurrency_memory = most; }

    /**
     * @brief Work out every shape and place for these inputs.
     *
     * @param inputs Layout of each input, in the order they were declared.
     * @param numbers The numbers, in the order they were declared.
     * @param lengths How long each state is now along the extent it grows by, in the order of states(). None is nothing for all.
     * @return The plan, or the first step that cannot run with its position, its layer and the reason.
     */
    [[nodiscard]] std::expected<InferencePlan, std::string> plan(
        std::span<const Kakshya::TensorSpec> inputs, std::span<const uint32_t> numbers = {}, std::span<const uint64_t> lengths = {}) const;

    /** @brief The axis a state grows along, or nothing for one that does not. */
    [[nodiscard]] std::optional<size_t> grows_along(State state) const;

    /** @brief Whether a plan of this graph is also the one for other numbers, which costs less to ask than to plan. */
    [[nodiscard]] bool holds_for(const InferencePlan& plan, std::span<const uint32_t> numbers) const;

    [[nodiscard]] const std::vector<Step>& steps() const noexcept { return m_steps; }
    [[nodiscard]] const std::vector<WeightSource>& weights() const noexcept { return m_weights; }
    /** @brief Shape of each state. */
    [[nodiscard]] const std::vector<std::vector<uint64_t>>& states() const noexcept { return m_states; }
    /** @brief What each state holds at first. */
    [[nodiscard]] const std::vector<float>& state_starts() const noexcept { return m_starts; }
    /** @brief The weight each state begins as, for those that begin as one. */
    [[nodiscard]] const std::vector<std::optional<Weight>>& start_weights() const noexcept { return m_start_weights; }
    /** @brief The states every run starts from zero. */
    [[nodiscard]] const std::vector<State>& fresh_states() const noexcept { return m_fresh; }
    /** @brief How many numbers each run is given. */
    [[nodiscard]] uint32_t number_count() const noexcept { return m_numbers; }
    /** @brief The input that is a stream, if one was declared. */
    [[nodiscard]] const std::optional<StreamedInput>& streamed() const noexcept { return m_streamed; }
    /** @brief What each input was declared as. */
    [[nodiscard]] const std::vector<Kakshya::TensorSpec>& input_specs() const noexcept { return m_input_specs; }
    [[nodiscard]] const std::vector<Value>& inputs() const noexcept { return m_inputs; }
    [[nodiscard]] const std::vector<Value>& kept() const noexcept { return m_kept; }
    [[nodiscard]] const std::vector<Value>& outputs() const noexcept { return m_outputs; }

private:
    std::vector<Kakshya::TensorSpec> m_input_specs;
    std::vector<Value> m_inputs;
    std::vector<WeightSource> m_weights;
    std::vector<std::vector<uint64_t>> m_states;
    std::vector<float> m_starts;
    std::vector<std::optional<Weight>> m_start_weights;
    std::vector<State> m_fresh;
    std::vector<Step> m_steps;
    std::vector<Value> m_kept;
    std::vector<Value> m_outputs;
    std::vector<std::pair<std::string, Value>> m_names;
    std::optional<StreamedInput> m_streamed;
    uint32_t m_values { 0 };
    uint32_t m_numbers { 0 };
    float m_concurrency_memory { 1.25F };
    bool m_halves_weights { false };
};

MF_DESCRIBE(InferenceGraph::Stream)

} // namespace MayaFlux::Yantra
#include "InferenceGraph.describe.hpp"
