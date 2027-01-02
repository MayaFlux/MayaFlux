#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Yantra/Data/PixelLayout.hpp"
#include "MayaFlux/Yantra/Executors/GpuResourceManager.hpp"
#include "MayaFlux/Yantra/Inference/InferenceRecords.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"
#include "MayaFlux/Yantra/Transformers/Transformer.hpp"

/**
 * @file InferenceOperation.hpp
 * @brief Any model exported from PyTorch as an operation, named by its file.
 */

namespace MayaFlux::Yantra {

class PixelExchange;

/**
 * @struct InferenceConfig
 * @brief Settings of an InferenceOperation.
 */
struct InferenceConfig : OperationConfig {
    /** The .pt2 file of the model, from the working directory or the project root. Naming another loads it on the next run. */
    std::string model_path;
    /** Keep the weights in half precision, for a model that is large or was published so. See InferenceGraph::halve_weights. */
    bool half_weights { false };
    /** How a picture is given to the model. Sides of 0 are the model's own, where it has one size. */
    PixelLayout pixels {};
    /** Go on from what the run before left: the state of recurrent layers, and the buffers a model writes to. Off starts every run anew. */
    bool keeps_state { false };
    /**
     * The data is the next part of a stream, of any length, and a run gives the results it completes. Says how the model
     * reads the stream, or with a hop_size of 0 has that worked out from its layers. State is then kept.
     */
    std::optional<InferenceGraph::Stream> stream {};
    /** Layers whose results the answer has on its facets as LayerResults, by their name in PyTorch. read_exported_layers lists them. */
    std::vector<std::string> inside {};
};

MF_DESCRIBE(InferenceConfig)

/**
 * @struct LayerResults
 * @brief What the layers named by InferenceConfig::inside gave in a run. On the facets of the answer, and on the device until it is read.
 */
struct LayerResults {
    struct Layer {
        /** Its name in PyTorch. */
        std::string name;
        /** Each tensor it gave, call after call where the model runs it more than once. */
        std::vector<std::shared_ptr<Kakshya::TensorContainer>> values;
    };

    /** In the order the settings name them. */
    std::vector<Layer> layers;

    /** @brief The first tensor of a layer, or null for one that was not asked for. */
    [[nodiscard]] std::shared_ptr<Kakshya::TensorContainer> of(std::string_view name) const
    {
        const auto found = std::ranges::find(layers, name, &Layer::name);
        return found == layers.end() || found->values.empty() ? nullptr : found->values.front();
    }
};

/**
 * @struct StreamedResults
 * @brief Which results of a stream an answer has. On the facets of the answers of an operation whose data is one.
 */
struct StreamedResults {
    /** Index in the stream of the first. Result r stands at sample r * hop_size. */
    uint64_t first {};
    size_t count {};
};

MF_DESCRIBE(StreamedResults)

namespace detail {

    /** @brief The model an operation holds, read when it is first run. */
    class MAYAFLUX_API HeldModel {
    public:
        using Tensor = std::shared_ptr<Kakshya::TensorContainer>;

        /** @param any_outputs Whether the model may give more than one output. */
        explicit HeldModel(bool any_outputs = false);
        ~HeldModel();
        HeldModel(const HeldModel&) = delete;
        HeldModel& operator=(const HeldModel&) = delete;
        HeldModel(HeldModel&&) = delete;
        HeldModel& operator=(HeldModel&&) = delete;

        /** @brief Let the model have any number of outputs. */
        void allow_outputs() { m_any_outputs = true; }

        /** @brief Say that an input is given something other than the data. */
        void feed(size_t input);

        /** @brief Say that an input is what an output of the run before was. The model is loaded again. */
        void carry(size_t input, size_t output);

        /** @brief Say that an input other than the data is a stream as well. The model is loaded again. */
        void stream(size_t input, InferenceGraph::Stream settings);

        /** @brief Whether an input is the next part of a stream, for the model held. */
        [[nodiscard]] bool is_streamed(size_t input) const;

        /** @brief Let the next run also end the stream. */
        void end_stream() { m_ends = true; }

        /** @brief What the last run gave of a stream, or nothing for a model without one. */
        [[nodiscard]] const std::optional<StreamedResults>& results() const noexcept { return m_results; }

        /** @brief Begin the next run as the first. */
        void restart() { m_restarts = true; }

        /**
         * @brief Load the model of a file when it is not the one held.
         * @throws std::runtime_error When there is none, it cannot run, or not exactly one input is left for the data.
         */
        void load(const InferenceConfig& config);

        /** @brief How many times a model was loaded. What an input was given goes with the model. */
        [[nodiscard]] size_t loads() const noexcept { return m_loads; }

        /** @brief The input that takes the data, of the model held: the one nothing feeds. */
        [[nodiscard]] size_t data_input() const;

        /** @brief Give an input of the model held values of this shape. They stay until it is given others. */
        void set(const InferenceConfig& config, size_t input, const std::vector<uint64_t>& shape, std::span<const float> values);

        /** @brief Give it a tensor. */
        void set(const InferenceConfig& config, size_t input, const Tensor& tensor);

        /** @brief Give it channels of one length, as [channels, samples]. */
        void set(const InferenceConfig& config, size_t input, const FloatChannels& channels);

        /** @brief Give it a picture, read by the layout of the settings. */
        void set(const InferenceConfig& config, size_t input, const std::shared_ptr<Core::VKImage>& image);

        /** @brief Give it whatever an operation was given. A container that holds a picture is given as one. */
        template <ComputeData InputType>
        void set(const InferenceConfig& config, size_t input, Datum<InputType>& given)
        {
            if constexpr (TensorContainerData<InputType>) {
                set(config, input, given.data);
            } else {
                if constexpr (std::same_as<InputType, std::shared_ptr<Kakshya::SignalSourceContainer>>) {
                    if (const auto image = OperationHelper::extract_image(given.data)) {
                        set(config, input, image);
                        return;
                    }
                }
                set(config, input, std::get<0>(OperationHelper::extract_structured_float(given)));
            }
        }

        /** @brief Begin a run, before its inputs are given: go on from the run before, or anew. */
        void begin(const InferenceConfig& config);

        /** @brief Record a run over what the inputs were given. False when that completes no result of a stream. */
        [[nodiscard]] bool record();

        /** @brief Refuse to run because an input is fed from a record that is not there, or from a member that holds nothing. */
        [[noreturn]] static void refuse_feed(size_t input, std::string_view record, bool found);

        /** @brief The one output of what was recorded last. */
        [[nodiscard]] Tensor output() const;

        /** @brief The one output of what was recorded last as a picture. Waits for it. See PixelExchange::picture. */
        [[nodiscard]] std::shared_ptr<Kakshya::SignalSourceContainer> picture();

        /** @brief What the layers that were asked for gave in the run recorded last. */
        [[nodiscard]] LayerResults layers() const;

        /** @brief Give an input a list of numbers, which fills the shape the model has where one extent of that is free. */
        void set_list(const InferenceConfig& config, size_t input, std::span<const float> values);

        /** @brief The context of the model held. Null before the first run. */
        [[nodiscard]] InferenceExecutionContext* context() const noexcept;

        /** @brief Send what was recorded to the device without waiting. */
        void submit();

        /** @brief True when nothing is outstanding or it has completed. Never waits. */
        [[nodiscard]] bool ready() const;

        /** @brief Take what is outstanding once it has completed. False otherwise. */
        [[nodiscard]] bool take();

        /** @brief See InferenceOperation::share_recording. */
        void share_recording(std::shared_ptr<GpuDispatchRecorder> recording);

    private:
        struct Loaded;

        /** @brief The shape an input takes values of this one in. */
        [[nodiscard]] std::vector<uint64_t> prepare(const InferenceConfig& config, size_t input, const std::vector<uint64_t>& shape) const;

        /** @brief Refuse a model that does not have one input left for the data, or has outputs nothing takes. */
        void check(const InferenceConfig& config, const std::vector<std::vector<uint64_t>>& inputs, size_t outputs) const;

        /** @brief Whether something is fed or carried into an input. */
        [[nodiscard]] bool is_taken(size_t input) const;

        /** @brief The shape the model held declares for an input, by its place in the model's forward(). */
        [[nodiscard]] const std::vector<uint64_t>& wanted_by(size_t input) const;

        std::vector<size_t> m_fed;
        /** Inputs, and the output each is next time. */
        std::vector<std::pair<size_t, size_t>> m_carried;
        /** Inputs beside the data that are streams. */
        std::vector<std::pair<size_t, InferenceGraph::Stream>> m_streams;
        std::optional<StreamedResults> m_results;
        bool m_restarts { false };
        bool m_ends { false };
        size_t m_loads { 0 };
        std::unique_ptr<Loaded> m_loaded;
        std::unique_ptr<PixelExchange> m_pixels;
        std::shared_ptr<GpuDispatchRecorder> m_recording;
        bool m_any_outputs;
    };

    /** @brief Whether there is an input at all. Whether it fits the model is said by the run. */
    template <ComputeData InputType>
    [[nodiscard]] bool has_input(const Datum<InputType>& input)
    {
        if constexpr (requires { input.data == nullptr; }) {
            return input.data != nullptr;
        } else {
            return !input.data.empty();
        }
    }

    /** @brief A member of a record that is numbers, and so stays what it is for as long as the record does. */
    template <typename Value>
    inline constexpr bool is_numbers_v = RecordCell<Value>::width > 0 || RecordList<Value>::is;

    /** @brief Give an input what a member of a record holds. False when it holds nothing. */
    template <typename Value>
    bool give_member(HeldModel& model, const InferenceConfig& config, size_t input, const Value& value)
    {
        using Source = std::shared_ptr<Kakshya::SignalSourceContainer>;
        if constexpr (requires { value == nullptr; }) {
            if (value == nullptr) {
                return false;
            }
        }
        if constexpr (std::convertible_to<Value, HeldModel::Tensor>) {
            model.set(config, input, HeldModel::Tensor(value));
        } else if constexpr (std::same_as<Value, Kakshya::TensorData>) {
            model.set(config, input, std::make_shared<Kakshya::TensorContainer>(value));
        } else if constexpr (std::convertible_to<Value, std::shared_ptr<Core::VKImage>>) {
            model.set(config, input, std::shared_ptr<Core::VKImage>(value));
        } else if constexpr (std::convertible_to<Value, Source>) {
            Datum<Source> given { Source(value) };
            model.set(config, input, given);
        } else if constexpr (RecordCell<Value>::width > 0) {
            std::array<float, RecordCell<Value>::width> cell;
            RecordCell<Value>::to(value, cell.data());
            model.set(config, input, { cell.size() }, cell);
        } else if constexpr (RecordList<Value>::is) {
            using Cell = typename RecordList<Value>::Cell;
            if (value.empty()) {
                return false;
            }
            std::vector<float> cells(value.size() * Cell::width);
            for (size_t row = 0; row < value.size(); ++row) {
                Cell::to(value[row], cells.data() + row * Cell::width);
            }
            if constexpr (Cell::width == 1) {
                model.set_list(config, input, cells);
            } else {
                model.set(config, input, { value.size(), Cell::width }, cells);
            }
        } else {
            static_assert(ComputeData<Value>, "An input is fed from a tensor, a picture, a signal container, numbers, glm vectors, arrays or lists of those, or ComputeData");
            Datum<Value> given { value };
            model.set(config, input, given);
        }
        return true;
    }

    /**
     * @class ModelRunner
     * @brief What InferenceOperation and ModelOperation share: the model, its settings, and a run that is waited for or not.
     */
    template <ComputeData InputType, ComputeData OutputType>
    class ModelRunner : public Transformer<InputType, OutputType> {
    public:
        using input_type = Datum<InputType>;
        using output_type = Datum<OutputType>;
        using supports = Supports<InferenceConfig>;

        static constexpr Target target = targets::vulkan;

        [[nodiscard]] ConfigRefs configs() const override { return this->stored_configs(supports {}); }

        [[nodiscard]] TransformationType get_transformation_type() const override { return TransformationType::CUSTOM; }

        /**
         * @brief Append every run to this recording, whatever the input was made on.
         *
         * Give several operations the same one to put them, and any other work, in one
         * submission. Give one of its own to an operation that should not join its input: the
         * work before it then starts while the rest is being recorded. A model that is loaded
         * already is loaded again when the recording is for the other queue.
         *
         * @param recording Null for what an operation does by itself, which is to go on with the recording of its input.
         */
        void share_recording(std::shared_ptr<GpuDispatchRecorder> recording) { m_model.share_recording(std::move(recording)); }

        /**
         * @brief Take an input of the model from a member of a record that travels with the data.
         *
         * An input that nothing feeds takes the data itself, and there has to be exactly one. Inputs are
         * counted from 0, as the model's forward() in PyTorch takes them. The member is a tensor, a picture,
         * a signal container, a number, a glm vector, an array or a list of those, or what an operation takes.
         * Further member pointers reach into it, and optionals on the way are passed through.
         *
         * The record comes from the facets of the input, where an earlier operation, FluentExecutor::keep or
         * a dependency left it. Where the input carries none, it is the one this operation holds: see hold().
         * @code
         * struct Prompt {
         *     std::vector<uint32_t> tokens;
         * };
         *
         * ContainerInferenceOperation match(InferenceConfig { {}, "models/clip.pt2" });
         * match.feed(0, &Prompt::tokens);
         * match.hold(Prompt { .tokens = words });
         * const auto score = match.apply_operation(camera);
         * @endcode
         *
         * A list of numbers fills the shape of the input where one length of that is free, so the features
         * another model left flat, such as PhonemeAnalysis::embeddings, go in as the rows they are. Numbers go to the device once for each record, and a tensor that is there already is read where it is.
         * A run is refused while there is no such record, or its member holds nothing.
         */
        template <typename Member, typename... Rest>
            requires std::is_member_object_pointer_v<Member>
        void feed(size_t input, Member member, Rest... rest)
        {
            using Record = typename member_of<Member>::record_type;
            this->template needs<Record>();
            m_model.feed(input);
            std::erase_if(m_feeds, [input](const Feed& feed) { return feed.input == input; });
            using Fed = std::remove_cvref_t<decltype(*member_at(std::declval<const Record&>(), member, rest...))>;
            m_feeds.push_back({ .input = input, .numbers = is_numbers_v<Fed>, .give = [member, rest...](ModelRunner& self, Feed& feed, const input_type& from) {
                const Record* record = self.template record_for<Record>(from);
                const auto* value = record ? member_at(*record, member, rest...) : nullptr;
                if (value && is_numbers_v<Fed> && feed.given == value && feed.load == self.m_model.loads() && !self.m_model.is_streamed(feed.input)) {
                    return;
                }
                feed.given = nullptr;
                if (!value || !give_member(self.m_model, self.template config<InferenceConfig>(), feed.input, *value)) {
                    HeldModel::refuse_feed(feed.input, Reflect::short_type_name<Record>(), record != nullptr);
                }
                if constexpr (is_numbers_v<Fed>) {
                    if (!feed.kept.template share<Record>(from.facets)) {
                        feed.kept.template share<Record>(self.stored_facets());
                    }
                    feed.given = value;
                    feed.load = self.m_model.loads();
                } } });
        }

        /**
         * @brief Let an input be what an output of the run before was.
         *
         * For a model that is given its state and gives it back, such as one that generates and joins the keys and
         * values of each step to those before. Nothing has to be set, and nothing leaves the device. An input whose
         * length varies along one extent grows with the output and begins with nothing, and any other begins with zeros.
         * @code
         * TensorInferenceOperation step(InferenceConfig { {}, "models/step.pt2" });
         * step.carry(1, 1);
         * step.carry(2, 2);
         * @endcode
         *
         * Both are counted from 0, as the model's forward() in PyTorch takes and gives them. The answer of an
         * InferenceOperation is the first output. See reset_state().
         */
        void carry(size_t input, size_t output)
        {
            m_model.carry(input, output);
            m_model.allow_outputs();
        }

        /**
         * @brief Let a fed input be a stream too, beside the data.
         *
         * For a model that hears and sees, such as one of sound and the pictures that go with it. Each run takes the
         * next part of both, in whatever lengths they came, and gives the results both have enough for. The data
         * itself is a stream by InferenceConfig::stream.
         */
        void stream(size_t input, InferenceGraph::Stream settings) { m_model.stream(input, settings); }

        /** @brief Let the next run also end the stream: its last results read silence, and the data after that begins another. */
        void end_stream() { m_model.end_stream(); }

        /** @brief Begin the next run as the first, when state is kept or carried or the data is a stream. */
        void reset_state() { m_model.restart(); }

        /**
         * @brief Leave a record on the facets of the answer, for the operations after this one.
         *
         * For the outputs that are not the answer: another model takes them with feed(), and a chain with
         * take(). Several functions may each leave a record of their own. The answer of an InferenceOperation
         * is then the first output, and it may have more.
         * @code
         * encoder.attach([](InferenceExecutionContext& context) {
         *     return Encoded { .states = context.tensor(context.graph().outputs()[1]) };
         * });
         * decoder.feed(1, &Encoded::states);
         * @endcode
         *
         * @param make Given the context of the run, returns the record. Tensors stay on the device. What it reads waits for the run.
         */
        template <typename Make>
            requires std::is_class_v<std::invoke_result_t<Make&, InferenceExecutionContext&>>
        void attach(Make make)
        {
            this->template gives<std::invoke_result_t<Make&, InferenceExecutionContext&>>();
            m_model.allow_outputs();
            m_attached.push_back([make = std::move(make)](InferenceExecutionContext& context, Facets& facets) mutable { facets.set(make(context)); });
        }

        /** @brief True for any input that is there. Whether it fits the model is said by the run. */
        bool validate_input(const input_type& input) const override { return has_input<InputType>(input); }

        /**
         * @brief Start a run without waiting for it. Poll ready, then collect.
         *
         * One run is outstanding at a time. With this an Earshot can hook the operation, and a program that
         * draws can keep drawing while the model runs.
         *
         * Data that completes no result of a stream is taken, and there is then nothing to collect.
         *
         * @return False when an earlier run has not been collected, or there is no input.
         * @throws std::runtime_error As a run that is waited for does.
         */
        bool submit(const input_type& input)
        {
            if (m_outstanding || !validate_input(input)) {
                return false;
            }
            input_type given = this->resolved(input);
            if (!record_run(given)) {
                return true;
            }
            m_model.submit();
            m_outstanding.emplace();
            m_outstanding->facets = std::move(given.facets);
            m_outstanding->metadata = std::move(given.metadata);
            return true;
        }

        /** @brief True when nothing is outstanding or the run has completed. Never waits. */
        [[nodiscard]] bool ready() const { return m_model.ready(); }

        /** @brief The answer of the outstanding run, once it has completed. Nothing otherwise. Never waits for the model. */
        [[nodiscard]] std::optional<output_type> collect()
        {
            if (!m_outstanding || !m_model.take()) {
                return std::nullopt;
            }
            output_type out = whole_answer();
            Transformer<InputType, OutputType>::carry(*m_outstanding, out);
            m_outstanding.reset();
            return out;
        }

    protected:
        explicit ModelRunner(bool any_outputs)
            : m_model(any_outputs)
        {
        }

        /** @brief What the operation gives for the run recorded last. */
        [[nodiscard]] virtual output_type answer(HeldModel& model) = 0;

        /** @throws std::runtime_error When there is no such file, the model cannot run, or the input does not fit it, with the reason. */
        output_type transform_implementation(input_type& input) override
        {
            return record_run(input) ? whole_answer() : output_type {};
        }

    private:
        struct Feed {
            size_t input {};
            bool numbers { false };
            std::function<void(ModelRunner&, Feed&, const input_type&)> give {};
            /** The numbers the input has now, the record they lie in, and the model they were given to. */
            const void* given { nullptr };
            Facets kept {};
            size_t load { 0 };
        };

        /**
         * What is on the device goes first: the model then joins the recording that made it, and what the host
         * uploads after that goes in the same submission.
         */
        [[nodiscard]] bool record_run(input_type& input)
        {
            const auto& config = this->template config<InferenceConfig>();
            m_model.load(config);
            m_model.begin(config);
            const auto give = [&](bool numbers) {
                for (auto& feed : m_feeds) {
                    if (feed.numbers == numbers) {
                        feed.give(*this, feed, input);
                    }
                }
            };
            bool held = false;
            if constexpr (TensorContainerData<InputType>) {
                held = input.data->is_held();
            }
            if (held) {
                m_model.template set<InputType>(config, m_model.data_input(), input);
            }
            give(false);
            if (!held) {
                m_model.template set<InputType>(config, m_model.data_input(), input);
            }
            give(true);
            return m_model.record();
        }

        [[nodiscard]] output_type whole_answer()
        {
            output_type out = answer(m_model);
            if (const auto& results = m_model.results()) {
                out.facets.set(*results);
            }
            if (!this->template config<InferenceConfig>().inside.empty()) {
                out.facets.set(m_model.layers());
            }
            for (const auto& attached : m_attached) {
                attached(*m_model.context(), out.facets);
            }
            return out;
        }

        HeldModel m_model;
        std::vector<Feed> m_feeds;
        std::vector<std::function<void(InferenceExecutionContext&, Facets&)>> m_attached;
        std::optional<input_type> m_outstanding;
    };

}

/**
 * @class InferenceOperation
 * @brief Runs a model exported from PyTorch, in a matrix, a chain, a pipeline or a view.
 *
 * Its settings are the file and how its weights are kept. The model gives one output, which is a
 * tensor of the shape it has in PyTorch:
 * @code
 * auto detector = std::make_shared<DataInferenceOperation>(InferenceConfig { {}, "models/detector.pt2" });
 * matrix->add_operation("detector", detector);
 * @endcode
 *
 * The result stays on the device until something reads it, and nothing runs
 * before that. It is its own: later runs do not write over it. Another model that
 * takes it reads it where it is, and a chain of them goes to the device as one
 * submission. is_ready() and wait() follow it without reading.
 *
 * The input is a tensor, channels of samples, or a signal container, and
 * channels are read as [channels, samples]. Axes of 1 may be missing or extra:
 * a list of samples fits a model of [1, 1, samples]. Any other shape than the
 * model's is refused. Nothing is converted to the sample rate a model was
 * trained at.
 *
 * A container that holds a picture, such as a texture, a video or a camera, is given as one: read on the device
 * into [1, channels, height, width] by InferenceConfig::pixels, in the size the model has. A model that gives
 * planes can answer with a picture too, which the next operation or a draw takes as any other:
 * @code
 * PictureInferenceOperation depth(InferenceConfig { {}, "models/depth_anything.pt2" });
 *
 * if (depth.submit(camera)) { ... }
 * if (const auto seen = depth.collect()) {
 *     show(Kakshya::to_image(seen->data));
 * }
 * @endcode
 *
 * apply_operation gives a tensor at once and a picture once the model has run. Where a program draws, use
 * submit, ready and collect, which never wait for the model.
 *
 * With InferenceConfig::inside the results of layers inside the model come along, as LayerResults on the facets.
 *
 * The data is one input. For a model with more, feed() names the record each of the others
 * comes from, and attach() leaves a record of further outputs for the operations after.
 *
 * Every run starts anew. With InferenceConfig::keeps_state it goes on from the one before, as a model that
 * hears or writes one step at a time does, and carry() does that for a model that is given its state. For a
 * model whose answer is neither a tensor nor a picture, use ModelOperation.
 *
 * With InferenceConfig::stream the data is the next part of a stream: sound, rows of sensor values, or a picture at a
 * time for a model that looks at many. What later results still read stays on the device. An answer has the results
 * the part completed, at most max_results of them with the rest in the next, and StreamedResults on its facets says
 * which. collect gives nothing for a part that completed none, and apply_operation a null answer.
 * @code
 * TensorInferenceOperation watch(InferenceConfig { .model_path = "models/actions.pt2",
 *     .stream = InferenceGraph::Stream { .hop_size = 4, .after = 16, .axis = 1 } });
 * @endcode
 *
 * @tparam InputType What it takes. See the names below.
 * @tparam OutputType A tensor, or a signal container for a picture.
 */
template <ComputeData InputType = std::shared_ptr<Kakshya::TensorContainer>, ComputeData OutputType = std::shared_ptr<Kakshya::TensorContainer>>
    requires(TensorContainerData<OutputType> || std::same_as<OutputType, std::shared_ptr<Kakshya::SignalSourceContainer>>)
class InferenceOperation : public detail::ModelRunner<InputType, OutputType> {
public:
    using Tensor = std::shared_ptr<Kakshya::TensorContainer>;
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;

    explicit InferenceOperation(InferenceConfig config = {})
        : detail::ModelRunner<InputType, OutputType>(false)
    {
        this->set_config(std::move(config));
    }

protected:
    [[nodiscard]] std::string get_transformer_name() const override { return "InferenceOperation"; }

    [[nodiscard]] output_type answer(detail::HeldModel& model) override
    {
        if constexpr (TensorContainerData<OutputType>) {
            return output_type(model.output());
        } else {
            const auto picture = model.picture();
            return output_type(picture, picture);
        }
    }
};

/**
 * @class ModelOperation
 * @brief Runs a model exported from PyTorch and answers in the type the rest of a program works with.
 *
 * The model takes its inputs as InferenceOperation does, and gives any number of outputs. A function
 * makes the answer of them, and the answer is any type operations pass on: a RegionGroup, a mesh assembly, a
 * CompositeArray, a tensor, a matrix. InferenceRecords makes most of them from members of a struct.
 *
 * A class of its own names a model, its file and its answer once, for a registry, a grammar or a chain. A
 * registry makes it with the settings of default_config():
 * @code
 * struct OnsetFinder : ModelOperation<std::shared_ptr<Kakshya::SignalSourceContainer>, Kakshya::RegionGroup> {
 *     static InferenceConfig default_config() { return { {}, "models/onsets.pt2" }; }
 *
 *     explicit OnsetFinder(InferenceConfig config = default_config())
 *         : ModelOperation(std::move(config), [](InferenceExecutionContext& context) {
 *             const auto& outputs = context.graph().outputs();
 *             InferenceRecords<Onset> onsets;
 *             onsets.fill<&Onset::first>(outputs[0]).fill<&Onset::last>(outputs[1]).counted(outputs[2]);
 *             return onsets.regions<&Onset::first, &Onset::last>(context);
 *         })
 *     {
 *     }
 * };
 *
 * registry.add<OnsetFinder>();
 * @endcode
 *
 * State is kept from run to run as InferenceOperation says.
 *
 * @tparam InputType What it takes: a tensor, channels of samples or a signal container.
 * @tparam OutputType What it gives.
 */
template <ComputeData InputType, ComputeData OutputType>
class ModelOperation : public detail::ModelRunner<InputType, OutputType> {
public:
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;
    /** Makes the answer of a recorded run. What it reads waits for the run. */
    using Answer = std::function<OutputType(InferenceExecutionContext&)>;

    ModelOperation(InferenceConfig config, Answer answer)
        : detail::ModelRunner<InputType, OutputType>(true)
        , m_answer(std::move(answer))
    {
        this->set_config(std::move(config));
    }

protected:
    [[nodiscard]] std::string get_transformer_name() const override { return "ModelOperation"; }

    [[nodiscard]] output_type answer(detail::HeldModel& model) override { return output_type(m_answer(*model.context())); }

private:
    Answer m_answer;
};

/// Tensor -> Tensor
using TensorInferenceOperation = InferenceOperation<std::shared_ptr<Kakshya::TensorContainer>>;

/// Channels of samples -> Tensor
using DataInferenceOperation = InferenceOperation<std::vector<Kakshya::DataVariant>>;

/// Signal container, of sound or of a picture -> Tensor
using ContainerInferenceOperation = InferenceOperation<std::shared_ptr<Kakshya::SignalSourceContainer>>;

/// Signal container, of sound or of a picture -> a picture held on the device
using PictureInferenceOperation = InferenceOperation<std::shared_ptr<Kakshya::SignalSourceContainer>, std::shared_ptr<Kakshya::SignalSourceContainer>>;

} // namespace MayaFlux::Yantra
#include "InferenceOperation.describe.hpp"
