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
 * Everything it records goes to its recording as pieces, and nothing is submitted
 * before a result is asked for. Contexts on any number of threads may share a
 * recording. One context is used by one thread at a time, and what tensor() gives
 * by any.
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
     *        Anything else, such as a field of a volume, is read as it is when the recording is submitted, so submit right after record().
     * @throws std::invalid_argument When the value is not an input or the address is 0.
     */
    MAYAFLUX_API void set(InferenceGraph::Value input, std::vector<uint64_t> shape, uint64_t device_address);

    /**
     * @brief Give an input the values of a tensor.
     *
     * One that a context on the same kind of queue left on the device is read where it
     * is, and kept until the input is set again and every run that reads it has
     * completed. Its own work runs first, and is submitted here when it lies on another
     * recording. Any other tensor is read by the host and converted to float32.
     *
     * @param input The input.
     * @param shape Its shape, which may divide the elements of the tensor differently.
     * @param values The tensor.
     * @throws std::invalid_argument When the value is not an input, there is no tensor, it holds another number of
     *         elements than the shape, or it cannot be read.
     * @throws std::runtime_error When the device work that writes the tensor failed.
     */
    MAYAFLUX_API void set(InferenceGraph::Value input, std::vector<uint64_t> shape, const Tensor& values);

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
    [[nodiscard]] bool busy() const noexcept { return m_busy; }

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
     * @brief The values as a tensor that stays on the device until the host reads it.
     *
     * It is a result of its own: later runs write elsewhere for as long as it is held,
     * and it outlives this context. Reading it, or waiting for it, submits what is needed.
     *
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
     * @brief Run the graph on one tensor and give its output as tensor() does, without waiting.
     *
     * The input is taken as set() takes a tensor. State continues from the last run.
     *
     * @throws std::logic_error When the graph does not have exactly one input and one output.
     * @throws std::invalid_argument When there is no tensor, or the graph cannot run on it.
     * @throws std::runtime_error When the device work that writes the input failed.
     */
    MAYAFLUX_API output_type execute(const input_type& input, const ExecutionContext& ctx) override;

protected:
    /** @brief None: every kernel reaches its memory by address. */
    [[nodiscard]] MAYAFLUX_API std::vector<GpuBufferBinding> declare_buffer_bindings() const override;

private:
    struct Given {
        std::vector<uint64_t> shape;
        std::optional<uint64_t> device_address;
        std::shared_ptr<const void> hold;
    };

    struct Packed {
        size_t buffer {};
        size_t offset {};
    };

    void upload_weights(const Kakshya::TensorSet& weights);
    void refuse_outstanding() const;
    void zero_states();

    /** @brief Record work into a piece of its own and push it. One that throws leaves nothing behind. */
    void record_piece(const std::function<void(GpuDispatchRecorder::Piece&)>& work);

    /** @brief A buffer of this size that no tensor given out still reads. */
    void make_room(uint32_t set, size_t binding, uint64_t floats, Portal::Graphics::BufferUsageHint hint);

    /** @brief What last wrote a value, or null before anything did. */
    [[nodiscard]] std::shared_ptr<Kakshya::DeviceWork> work_of(InferenceGraph::Value value) const;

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
    std::shared_ptr<GpuDispatchRecorder::Piece> m_last;
    std::shared_ptr<GpuDispatchRecorder::Piece> m_run;
    std::shared_ptr<GpuDispatchRecorder::Piece> m_outstanding;
    bool m_busy { false };
    /** What the tensors given out of each buffer share, by set and binding. Gone once all of them are. */
    mutable std::map<std::pair<uint32_t, size_t>, std::weak_ptr<const void>> m_given_out;
};

} // namespace MayaFlux::Yantra
