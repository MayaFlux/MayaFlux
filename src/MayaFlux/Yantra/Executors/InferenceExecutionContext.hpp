#pragma once

#include "GpuExecutionContext.hpp"

#include "MayaFlux/Yantra/Inference/ExportedModel.hpp"

/**
 * @file InferenceExecutionContext.hpp
 * @brief The context that runs an InferenceGraph on the device.
 */

namespace MayaFlux::Yantra {

/**
 * @class InferenceExecutionContext
 * @brief Runs any InferenceGraph: tensors in, tensors out, state carried from run to run.
 *
 * Uploads the weights once, plans the graph for the size of its inputs, again
 * whenever that size changes, and records its steps. Everything between the
 * inputs and what the graph keeps stays on the device.
 *
 * Give the inputs with set(), then record() and read(), which waits, or submit()
 * and poll ready(). A graph with one input and one output is also an operation:
 * @code
 * auto context = std::make_shared<InferenceExecutionContext>(graph, weights);
 * auto operation = std::make_shared<GpuTransformer<std::shared_ptr<Kakshya::TensorContainer>>>(context);
 * @endcode
 */
class InferenceExecutionContext : public GpuExecutionContext<std::shared_ptr<Kakshya::TensorContainer>> {
public:
    using Tensor = std::shared_ptr<Kakshya::TensorContainer>;

    /**
     * @brief Whether a set holds every weight the graph reads from a checkpoint, in a type that converts to float32.
     * @return Empty when it does, otherwise the first missing tensor or shape mismatch, or the tensor that does not convert.
     */
    [[nodiscard]] MAYAFLUX_API static std::string diagnose(const InferenceGraph& graph, const Kakshya::TensorSet& weights);

    /**
     * @brief Upload the weights and prepare to run.
     * @param graph The model.
     * @param weights A set that diagnose accepts. Other element types than float32 are converted. Not kept.
     * @param recording Recording to append to. A null recording gives the context its own, compute isolated.
     * @throws std::invalid_argument When diagnose refuses the set, before the device is touched, or a weight cannot be read.
     * @throws std::runtime_error When no device is available.
     */
    MAYAFLUX_API InferenceExecutionContext(InferenceGraph graph, const Kakshya::TensorSet& weights,
        std::shared_ptr<GpuDispatchRecorder> recording = nullptr);
    /** @brief As above, for a model read from a file with read_exported_model. */
    MAYAFLUX_API explicit InferenceExecutionContext(const ExportedModel& model, std::shared_ptr<GpuDispatchRecorder> recording = nullptr);
    MAYAFLUX_API ~InferenceExecutionContext() override;

    InferenceExecutionContext(const InferenceExecutionContext&) = delete;
    InferenceExecutionContext& operator=(const InferenceExecutionContext&) = delete;
    InferenceExecutionContext(InferenceExecutionContext&&) = delete;
    InferenceExecutionContext& operator=(InferenceExecutionContext&&) = delete;

    /** @brief The model it runs. */
    [[nodiscard]] const InferenceGraph& graph() const noexcept { return m_graph; }

    /** @brief The recording it appends to. */
    [[nodiscard]] const std::shared_ptr<GpuDispatchRecorder>& recording() const noexcept { return m_recording; }

    /**
     * @brief Give an input its values. They stay until it is set again.
     * @throws std::invalid_argument When the value is not an input, or the shape does not hold as many values.
     */
    MAYAFLUX_API void set(InferenceGraph::Value input, std::vector<uint64_t> shape, std::span<const float> values);

    /**
     * @brief Read an input from device memory, with no copy.
     * @param input The input.
     * @param shape Its shape, in C order.
     * @param device_address Address of float32 values that work earlier on this recording wrote, or that were handed over to it.
     * @throws std::invalid_argument When the value is not an input or the address is 0.
     */
    MAYAFLUX_API void set(InferenceGraph::Value input, std::vector<uint64_t> shape, uint64_t device_address);

    /**
     * @brief Plan for the inputs set last and make room for them, without running.
     *
     * What the graph keeps and gives out then has its buffers, so slot() can be
     * bound to a consumer before the first run.
     *
     * @throws std::invalid_argument When the graph cannot run on inputs of these shapes, with the step and the reason.
     * @throws std::logic_error When an input was never set, or an earlier submit has not been taken.
     */
    MAYAFLUX_API void prepare();

    /**
     * @brief Record one run of the graph over the inputs set last. Nothing is submitted.
     * @throws std::invalid_argument When the graph cannot run on inputs of these shapes, with the step and the reason.
     * @throws std::logic_error When an input was never set, or an earlier submit has not been taken.
     */
    MAYAFLUX_API void record();

    /**
     * @brief Submit what is recorded without waiting. One run is outstanding until take().
     * @throws std::logic_error When an earlier submit has not been taken.
     */
    MAYAFLUX_API void submit();

    /** @brief True from submit until take answers true. */
    [[nodiscard]] bool busy() const noexcept { return m_outstanding.has_value(); }

    /** @brief True when nothing is outstanding or the run has completed. Never waits. */
    [[nodiscard]] MAYAFLUX_API bool ready() const;

    /**
     * @brief Take the outstanding run once it has completed, so that its values can be read without waiting.
     * @return False when nothing is outstanding or it has not completed. Never waits.
     */
    MAYAFLUX_API bool take();

    /** @brief Wait for an outstanding run and forget it. */
    MAYAFLUX_API void discard();

    /** @brief Zero every state, before the next run recorded. */
    MAYAFLUX_API void reset_state();

    /** @brief The layout a value has in the latest plan. Nothing before prepare or the first run. */
    [[nodiscard]] MAYAFLUX_API std::optional<Kakshya::TensorSpec> spec(InferenceGraph::Value value) const;

    /**
     * @brief The buffer of a value the graph keeps or gives out. The next run writes it again.
     * @return Empty before prepare or the first run, for any other value, and for an input read from device memory.
     */
    [[nodiscard]] MAYAFLUX_API SharedSlot slot(InferenceGraph::Value value) const;

    /**
     * @brief The same buffer as a tensor that stays on the device until the host reads it.
     * @return Null where slot is empty.
     */
    [[nodiscard]] MAYAFLUX_API Tensor tensor(InferenceGraph::Value value) const;

    /**
     * @brief Copy a kept value or an output to the host. Waits for what was recorded.
     * @return Empty where slot is empty.
     */
    [[nodiscard]] MAYAFLUX_API std::vector<float> read(InferenceGraph::Value value);

    /**
     * @brief Run a graph with one input and one output, and wait for the output.
     * @param values The input in C order. An extent the graph leaves free follows from how many there are.
     * @throws std::logic_error When the graph has more inputs or outputs, or an earlier submit has not been taken.
     * @throws std::invalid_argument When the graph cannot run on that many values, with the reason.
     */
    [[nodiscard]] MAYAFLUX_API std::vector<float> run(std::span<const float> values);

    /**
     * @brief Run the graph on one tensor and wait for its output, as a host tensor of its own.
     *
     * Other element types than float32 are converted. State continues from the last run.
     *
     * @throws std::logic_error When the graph does not have exactly one input and one output.
     * @throws std::invalid_argument When there is no tensor, or the graph cannot run on it.
     */
    MAYAFLUX_API output_type execute(const input_type& input, const ExecutionContext& ctx) override;

protected:
    /** @brief None: every kernel reaches its memory by address. */
    [[nodiscard]] MAYAFLUX_API std::vector<GpuBufferBinding> declare_buffer_bindings() const override;

private:
    struct Given {
        std::vector<uint64_t> shape;
        std::optional<uint64_t> device_address;
    };

    struct Packed {
        size_t buffer {};
        size_t offset {};
    };

    void upload_weights(const Kakshya::TensorSet& weights);
    void refuse_outstanding() const;
    [[nodiscard]] size_t input_index(InferenceGraph::Value input) const;
    void replan();
    void ensure_memory();
    [[nodiscard]] uint64_t value_address(uint32_t value) const;
    [[nodiscard]] uint64_t weight_address(uint32_t weight) const;

    InferenceGraph m_graph;
    std::shared_ptr<GpuDispatchRecorder> m_recording;
    std::vector<Packed> m_weights;
    std::vector<std::optional<Given>> m_given;
    std::vector<std::vector<uint64_t>> m_planned;
    std::optional<InferencePlan> m_plan;
    std::optional<Portal::Graphics::FenceID> m_outstanding;
};

} // namespace MayaFlux::Yantra
