#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Yantra/Data/PixelLayout.hpp"
#include "MayaFlux/Yantra/Executors/GpuResourceManager.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"
#include "MayaFlux/Yantra/Transformers/Transformer.hpp"

/**
 * @file InferenceOperation.hpp
 * @brief Any model exported from PyTorch as an operation, named by its file.
 */

namespace MayaFlux::Yantra {

class InferenceExecutionContext;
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
};

MF_DESCRIBE(InferenceConfig)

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

        /** @brief Record the model of a file over values of this shape. The context it gives back holds the results. */
        InferenceExecutionContext& record(const InferenceConfig& config, const std::vector<uint64_t>& shape, std::span<const float> values);

        /** @brief Record it over a tensor. */
        InferenceExecutionContext& record(const InferenceConfig& config, const Tensor& tensor);

        /** @brief Record it over channels of one length, as [channels, samples]. */
        InferenceExecutionContext& record(const InferenceConfig& config, const FloatChannels& channels);

        /** @brief Record it over a picture, read by the layout of the settings. */
        InferenceExecutionContext& record(const InferenceConfig& config, const std::shared_ptr<Core::VKImage>& image);

        /** @brief Record it over whatever an operation was given. A container that holds a picture is given as one. */
        template <ComputeData InputType>
        InferenceExecutionContext& record(const InferenceConfig& config, Datum<InputType>& input)
        {
            if constexpr (TensorContainerData<InputType>) {
                return record(config, input.data);
            } else {
                if constexpr (std::same_as<InputType, std::shared_ptr<Kakshya::SignalSourceContainer>>) {
                    if (const auto image = OperationHelper::extract_image(input.data)) {
                        return record(config, image);
                    }
                }
                return record(config, std::get<0>(OperationHelper::extract_structured_float(input)));
            }
        }

        /** @brief The one output of what was recorded last. */
        [[nodiscard]] Tensor output() const;

        /** @brief The one output of what was recorded last as a picture. Waits for it. See PixelExchange::picture. */
        [[nodiscard]] std::shared_ptr<Kakshya::SignalSourceContainer> picture();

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

        /** @brief Load the model of a file when it is not the one held, and give the shape it takes these values in. */
        [[nodiscard]] std::vector<uint64_t> prepare(const InferenceConfig& config, const std::vector<uint64_t>& shape);

        /** @brief Load the model of a file when it is not the one held, and give the shape of its input. */
        const std::vector<uint64_t>& load(const InferenceConfig& config);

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

        /** @brief True for any input that is there. Whether it fits the model is said by the run. */
        bool validate_input(const input_type& input) const override { return has_input<InputType>(input); }

        /**
         * @brief Start a run without waiting for it. Poll ready, then collect.
         *
         * One run is outstanding at a time. With this an Earshot can hook the operation, and a program that
         * draws can keep drawing while the model runs.
         *
         * @return False when an earlier run has not been collected, or there is no input.
         * @throws std::runtime_error As a run that is waited for does.
         */
        bool submit(const input_type& input)
        {
            if (m_outstanding || !validate_input(input)) {
                return false;
            }
            input_type given = input;
            static_cast<void>(m_model.template record<InputType>(this->template config<InferenceConfig>(), given));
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
            output_type out = answer(m_model);
            this->carry(*m_outstanding, out);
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
            static_cast<void>(m_model.template record<InputType>(this->template config<InferenceConfig>(), input));
            return answer(m_model);
        }

    private:
        HeldModel m_model;
        std::optional<input_type> m_outstanding;
    };

}

/**
 * @class InferenceOperation
 * @brief Runs a model exported from PyTorch, in a matrix, a chain, a pipeline or a view.
 *
 * Its settings are the file and how its weights are kept. The model takes one input and gives one output,
 * which is a tensor of the shape it has in PyTorch:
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
 * Every run starts from zero state. For a model with more outputs, or one whose
 * answer is neither, use ModelOperation. For a stream, or for a model with
 * more inputs, use an InferenceExecutionContext.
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
 * The model takes one input, as InferenceOperation does, and gives any number of outputs. A function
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
 * Every run starts from zero state.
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
