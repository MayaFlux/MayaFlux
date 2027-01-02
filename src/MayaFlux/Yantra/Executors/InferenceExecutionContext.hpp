#pragma once

#include "GpuExecutionContext.hpp"

#include "MayaFlux/Yantra/Inference/ExportedModel.hpp"

/**
 * @file InferenceExecutionContext.hpp
 * @brief The context that runs an InferenceGraph on the device.
 */

namespace MayaFlux::Yantra {

class ReadBack;
class RecordedWork;

/**
 * @class InferenceExecutionContext
 * @brief Runs any InferenceGraph: tensors in, tensors out, state carried from run to run.
 *
 * Uploads the weights once, plans the graph for the size of its inputs, again
 * whenever that size changes, and records its steps. Everything between the
 * inputs and what the graph keeps stays on the device.
 *
 * Everything it records goes to a recording as pieces, and nothing is submitted
 * before a result is asked for. One context is used by one thread at a time, and
 * what tensor() gives by any.
 *
 * A context that was given no recording goes on with the one its input was made on,
 * so a chain of them goes to the device as one submission, on whichever threads they
 * are. A recording the caller gave or asked for belongs to the caller: the context
 * stays on it, and no other joins it by itself. So share_recording() puts several
 * contexts or other work together, and a recording for one context alone lets the
 * work before it start while the rest is being recorded.
 *
 * Give the inputs with set(), then record() and read(), which waits, or submit()
 * and poll ready(). An input the graph declares a stream is given to advance() instead,
 * in parts of any size. A graph with one input and one output is also an operation:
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
     * @param recording Recording to append to. Without one the context has its own, compute isolated, and joins that of its inputs.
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

    /** @brief The model it runs. Values the graph held for its weights are on the device and no longer in it. */
    [[nodiscard]] const InferenceGraph& graph() const noexcept { return m_graph; }

    /**
     * @brief Append to this recording from now on, whatever the inputs are made on.
     *
     * What was recorded before is submitted. Ask for slots that others import after this.
     *
     * @param recording One that agrees about compute isolation. Null gives the context its own again, and lets it join others.
     * @throws std::invalid_argument When the recording disagrees about compute isolation.
     * @throws std::runtime_error When device work that writes an input failed.
     */
    MAYAFLUX_API void share_recording(std::shared_ptr<GpuDispatchRecorder> recording);

    /** @brief Whether it records for the queue of compute work alone. Only such contexts read each other's results in place. */
    [[nodiscard]] bool is_compute_isolated() const noexcept { return m_recording->compute_isolated(); }

    /**
     * @brief The recording to put other work on beside this context's.
     *
     * The context appends to it from now on, as with share_recording. One that was
     * given none gets a new one for this, and what it recorded before is submitted.
     */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<GpuDispatchRecorder> recording();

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
     * completed. Its own work runs first. This context goes on behind it on the same
     * recording, unless a caller gave either of them theirs or slot() was asked for. The
     * work is submitted here then. One of float32 that device_tensor uploaded is read where
     * it is as well, with no recording to join. Any other tensor is read by the host and
     * converted to float32.
     *
     * The roles of the tensor's axes go with the values through the graph and label its results. They never make
     * it refuse an input.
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
     * @brief Give a number of the graph its value. It stays until it is set again.
     *
     * The graph is planned again only when the number changes the size of a value.
     *
     * @throws std::invalid_argument When the graph has no such number.
     */
    MAYAFLUX_API void set(InferenceGraph::Number number, uint32_t value);

    /**
     * @brief Take the next samples of the graph's stream, and set what the next run reads.
     *
     * Parts of any size give the results one part would. Samples that later results still
     * read are kept on the device, and each goes there once.
     * @code
     * for (size_t count = context.advance(samples); count > 0; count = context.advance({})) {
     *     context.record();
     *     results.push_back(context.tensor(context.graph().outputs().front()));
     * }
     * @endcode
     *
     * @param samples The samples after those of the last call. None asks for what those before still give.
     * @param flush_tail Also end the stream. It has a result for each whole hop, and one when it is shorter, and reads
     *        silence past its end. The samples after its last result start another, from zero state.
     * @return How many results the next run gives, at most the max_results of the stream. With 0 there is nothing to record.
     * @throws std::logic_error When the graph declares no stream, an earlier submit has not been taken, or samples
     *         are given to a stream that has ended and still has results to give.
     */
    [[nodiscard]] MAYAFLUX_API size_t advance(std::span<const float> samples, bool flush_tail = false);

    /**
     * @brief As above, for samples in a tensor, such as the sound another model gives or the picture of a frame.
     *
     * Those a context on the same kind of queue left on the device are taken where they are, as set() takes a tensor.
     *
     * @param samples The samples, in the shape of the input with any length along its stream. Axes of 1 may be missing.
     *        Null or an empty tensor is as none.
     * @throws std::invalid_argument When the tensor has another shape or cannot be read.
     * @throws std::runtime_error When the device work that writes it failed.
     */
    template <std::same_as<Tensor> Given>
    [[nodiscard]] size_t advance(const Given& samples, bool flush_tail = false)
    {
        return advance_by(samples, flush_tail);
    }

    /**
     * @brief Take the next samples of one of several streams, without working out what they complete.
     *
     * For a graph with more than one. Append what has arrived to each, and then ask advance() for the results:
     * @code
     * context.append(sound, samples);
     * context.append(pictures, pixels.tensor(frame, layout));
     * while (context.advance({}) > 0) {
     *     context.record();
     * }
     * @endcode
     *
     * @param input An input the graph declares a stream.
     * @param samples As for advance.
     * @throws std::invalid_argument When the input is no stream, or the samples are not whole ones of it.
     * @throws std::logic_error As advance.
     */
    MAYAFLUX_API void append(InferenceGraph::Value input, std::span<const float> samples);
    MAYAFLUX_API void append(InferenceGraph::Value input, const Tensor& samples);

    /** @brief Index in the stream of the first result that advance has not given yet. 0 once the stream has ended. */
    [[nodiscard]] uint64_t next_result() const noexcept { return m_come.next; }

    /**
     * @brief Make room for an input that other work on this recording writes, in place of set().
     *
     * What is in the buffer stays while it is large enough. The context stays on the
     * recording it has from then on, as with slot().
     *
     * @return The buffer, for import_shared or its address. It follows the context when it grows.
     * @throws std::invalid_argument When the value is not an input or the shape holds nothing.
     */
    [[nodiscard]] MAYAFLUX_API SharedSlot input_slot(InferenceGraph::Value input, std::vector<uint64_t> shape);

    /**
     * @brief Plan for the inputs set last and make room for them, without running.
     *
     * What the graph keeps and gives out then has its buffers, so slot() can be
     * bound to a consumer before the first run. A stream that has not been given to
     * advance() yet is planned for one result.
     *
     * @throws std::invalid_argument When the graph cannot run on inputs of these shapes, with the step and the reason.
     * @throws std::logic_error When an input or a number was never set, or an earlier submit has not been taken.
     */
    MAYAFLUX_API void prepare();

    /**
     * @brief Record one run of the graph over the inputs set last. Nothing is submitted.
     * @throws std::invalid_argument When the graph cannot run on inputs of these shapes, with the step and the reason.
     * @throws std::logic_error When an input or a number was never set, or an earlier submit has not been taken.
     */
    MAYAFLUX_API void record();

    /**
     * @brief Submit what is recorded without waiting. One run is outstanding until take().
     *
     * The outputs of the run go to the host with it. Once take() has answered true, read() of an output waits for
     * nothing. A value the graph only keeps is copied when it is read.
     *
     * @throws std::logic_error When an earlier submit has not been taken.
     */
    MAYAFLUX_API void submit();

    /** @brief True from submit until take answers true. */
    [[nodiscard]] bool busy() const noexcept { return m_busy; }

    /** @brief True when nothing is outstanding or the run has completed. Never waits. */
    [[nodiscard]] MAYAFLUX_API bool ready() const;

    /**
     * @brief Take the outstanding run once it has completed, so that its outputs can be read without waiting.
     * @return False when nothing is outstanding or it has not completed. Never waits.
     */
    MAYAFLUX_API bool take();

    /** @brief Wait for an outstanding run and forget it. */
    MAYAFLUX_API void discard();

    /** @brief Put every state back to what it starts from, before the next run recorded, and forget the samples of a stream. */
    MAYAFLUX_API void reset_state();

    /** @brief The layout a value has in the latest plan. Nothing before prepare or the first run. */
    [[nodiscard]] MAYAFLUX_API std::optional<Kakshya::TensorSpec> spec(InferenceGraph::Value value) const;

    /**
     * @brief The buffer of a value the graph keeps or gives out. The next run writes it again.
     *
     * The context stays on the recording it has from then on, unless share_recording or recording changes it.
     *
     * @return Empty before prepare or the first run, for any other value, and for an input read from device memory.
     */
    [[nodiscard]] MAYAFLUX_API SharedSlot slot(InferenceGraph::Value value) const;

    /**
     * @brief The values as a tensor that stays on the device until the host reads it.
     *
     * It is a result of its own: later runs write elsewhere for as long as it is held,
     * and it outlives this context. Reading it, or waiting for it, submits what is needed.
     * Its axes have the roles that followed from those of the inputs.
     *
     * @return Null where slot is empty.
     */
    [[nodiscard]] MAYAFLUX_API Tensor tensor(InferenceGraph::Value value) const;

    /**
     * @brief Part of a value as a tensor, such as one plane or one person of several.
     *
     * As above, and only the part is read by the host. Another model takes it where it lies.
     *
     * @param value A value the graph keeps or gives out.
     * @param first Elements of the value before it.
     * @param layout Shape of the part, contiguous float32, with the roles and the name it is to have.
     * @return Null where slot is empty.
     * @throws std::invalid_argument When the value does not hold as much, or the layout is another.
     */
    [[nodiscard]] MAYAFLUX_API Tensor tensor(InferenceGraph::Value value, uint64_t first, Kakshya::TensorSpec layout) const;

    /**
     * @brief A weight as a tensor on the device, to be given to another graph on the same kind of queue.
     *
     * It holds the memory, so it outlives this context.
     *
     * @throws std::invalid_argument When there is no such weight, or it is kept in half precision, which another graph
     *         does not read. See InferenceGraph::halve_weights.
     */
    [[nodiscard]] MAYAFLUX_API Tensor weight(InferenceGraph::Weight weight) const;

    /**
     * @brief Submit what is recorded and give a kept value or an output to another recording.
     *
     * For a compute shader on another queue that reads slot(). See
     * GpuResourceManager::hand_over_shared. The recording becomes the caller's, as with recording().
     *
     * @throws std::invalid_argument Where slot is empty.
     */
    MAYAFLUX_API void hand_over(InferenceGraph::Value value, GpuDispatchRecorder& next);

    /**
     * @brief Copy a kept value or an output to the host. Waits for what was recorded.
     * @return Empty where slot is empty.
     */
    [[nodiscard]] MAYAFLUX_API std::vector<float> read(InferenceGraph::Value value);

    /**
     * @brief As above for count elements from first on. Nothing else is copied.
     * @throws std::invalid_argument When the value does not hold as many.
     */
    [[nodiscard]] MAYAFLUX_API std::vector<float> read(InferenceGraph::Value value, uint64_t first, uint64_t count);

    /**
     * @brief Run a graph with one input and one output, and wait for the output.
     * @param values The input in C order. An extent the graph leaves free follows from how many there are.
     *        A stream takes them as advance() does and gives the results they complete, which may be none.
     * @throws std::logic_error When the graph has more inputs or outputs, or an earlier submit has not been taken.
     * @throws std::invalid_argument When the graph cannot run on that many values, with the reason.
     */
    [[nodiscard]] MAYAFLUX_API std::vector<float> run(std::span<const float> values);

    /**
     * @brief Run the graph on one tensor and give its output as tensor() does, without waiting.
     *
     * The input is taken as set() takes a tensor. State continues from the last run. A stream takes
     * the tensor as its next samples, as advance() does, and gives the results they complete: an
     * empty tensor when there are none, and at most the max_results of the stream.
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
        /** Its shape, and the roles of its axes where they are known. */
        Kakshya::TensorSpec spec;
        std::optional<uint64_t> device_address;
        std::shared_ptr<const void> hold;
        /** What writes the values. It is on the queue, or on the recording of this context. */
        std::shared_ptr<RecordedWork> work;
    };

    /**
     * How far one stream has come. Its samples are on the device from first to on_device, and those after that still in
     * fresh. A sample is outer runs of inner floats, which lie apart in the input where outer is not 1. On the device they
     * lie as they do there, [outer, room, inner], and in fresh one sample after another.
     */
    struct Heard {
        size_t input {};
        InferenceGraph::Stream settings;
        uint64_t outer { 1 };
        uint64_t inner { 1 };
        std::vector<float> fresh;
        /** Floats of fresh that are on the device already. */
        size_t fresh_from {};
        /** Index in the stream of the first sample a result still reads. */
        uint64_t first {};
        uint64_t on_device {};
        uint64_t received {};
        /** Samples its buffer has room for. */
        uint64_t room {};

        [[nodiscard]] uint64_t floats() const noexcept { return outer * inner; }
    };

    /** How far the results of all streams have come. */
    struct Come {
        uint64_t next {};
        bool ending { false };
        /** The one before has ended, and its state is still there. */
        bool follows_another { false };
    };

    /** A state whose size varies, and where every state lies when a run begins. */
    struct Kept {
        /** Floats of it that hold something. */
        uint64_t held {};
        /** How long it is along the axis it grows by. */
        uint64_t length {};
        /** Where the run reads it, which is not where it writes the next one when that took other memory. */
        uint64_t address {};
        std::shared_ptr<const void> hold;
    };

    struct Packed {
        size_t buffer {};
        size_t offset {};
        /** Where it lies when that is not in a buffer of this context. */
        uint64_t address {};
        /** In half precision, two values to each float of offset. */
        bool half { false };
    };

    void upload_weights(const Kakshya::TensorSet& weights);
    void refuse_outstanding() const;
    void refuse_streamed(size_t input) const;
    void zero_states();
    /** @brief Put what the graph gives as their first values in the states that begin as a weight. */
    void copy_starts();
    /** @brief Make a state this long. What it held stays, and what is new holds what the state starts from. */
    void keep_rows(size_t state, uint64_t floats);
    /** @brief Give a state other memory with room for this much and some more. The run that is recorded keeps the present one. */
    void renew_state(size_t state, uint64_t floats);

    /** @brief Upload the values of an input. */
    void give(size_t input, std::vector<uint64_t> shape, std::span<const float> values);
    [[nodiscard]] MAYAFLUX_API size_t advance_by(const Tensor& samples, bool flush_tail);
    [[nodiscard]] Heard& heard_as(InferenceGraph::Value input);
    void take_samples(Heard& heard, std::span<const float> samples);
    void take_samples(Heard& heard, const Tensor& samples);
    /** @brief Forget every sample and result, and keep the buffers. */
    void forget_streams();
    /** @brief Refuse a part that cannot come now, and start another stream where one has ended. */
    void begin_part(bool has_samples);
    /** @brief Set what the next run reads of the samples there are, and answer how many results it gives. */
    [[nodiscard]] size_t next_part(bool flush_tail);
    /** @brief Say how many samples the input of each stream is, and that of its results those from lead on are asked for. */
    void cut_stream(std::span<const uint64_t> samples, uint64_t lead, uint64_t count);
    /** @brief Give the input the samples from first up to last. */
    void give_heard(Heard& heard, int64_t first, int64_t last);
    /** @brief Put the samples before this one on the device. */
    void put_heard(Heard& heard, uint64_t until);
    /** @brief Make the device buffer hold every sample from the first that is read up to this one. */
    void ensure_heard(Heard& heard, uint64_t until);
    /** @brief Call use(index, address, count) for each run of samples that lie together on the device. */
    void for_each_heard(const Heard& heard, uint64_t from, uint64_t until, const std::function<void(uint64_t, uint64_t, uint64_t)>& use) const;
    /** @brief Where the samples of a stream lie, by its place among the streams. */
    [[nodiscard]] size_t stream_binding(const Heard& heard) const { return static_cast<size_t>(&heard - m_heard.data()); }
    /** @brief What writes a tensor that can be read where it lies, this context then being behind it. Null for any other. */
    [[nodiscard]] std::shared_ptr<RecordedWork> held_here(const Tensor& values, std::string_view what);
    void refuse_past(InferenceGraph::Value value, uint64_t first, uint64_t count) const;
    [[nodiscard]] std::vector<DependencyStage> stages_of(uint32_t step) const;
    /** @brief Plan and make room for the inputs that were set. */
    void plan_run();

    /** @brief Go on with another recording, behind everything this context has recorded or reads. */
    void move_to(std::shared_ptr<GpuDispatchRecorder> recording);

    [[nodiscard]] SharedSlot held_slot(InferenceGraph::Value value) const;

    /** @brief Record work into a piece of its own and push it. One that throws leaves nothing behind. */
    void record_piece(const std::function<void(GpuDispatchRecorder::Piece&)>& work);

    /** @brief A buffer of this size that no tensor given out still reads. */
    void make_room(uint32_t set, size_t binding, uint64_t floats, Portal::Graphics::BufferUsageHint hint);

    /** @brief What last wrote a value, or null before anything did. */
    [[nodiscard]] std::shared_ptr<RecordedWork> work_of(InferenceGraph::Value value) const;

    [[nodiscard]] size_t input_index(InferenceGraph::Value input) const;
    void replan();
    void ensure_memory();
    [[nodiscard]] uint64_t value_address(uint32_t value) const;
    [[nodiscard]] uint64_t weight_address(uint32_t weight) const;

    InferenceGraph m_graph;
    std::shared_ptr<GpuDispatchRecorder> m_recording;
    /** False once the caller gave the recording or asked for it. */
    bool m_recording_is_private;
    /** False once the recording is the caller's or a slot was given out. */
    mutable bool m_joins;
    std::vector<Packed> m_weights;
    std::vector<std::optional<Given>> m_given;
    std::vector<std::optional<uint32_t>> m_numbers;
    std::vector<Kept> m_kept_states;
    std::vector<Kakshya::TensorSpec> m_planned;
    std::vector<uint32_t> m_planned_numbers;
    std::vector<uint64_t> m_planned_lengths;
    std::optional<InferencePlan> m_plan;
    std::vector<Heard> m_heard;
    Come m_come;
    std::shared_ptr<RecordedWork> m_last;
    std::shared_ptr<RecordedWork> m_run;
    std::shared_ptr<RecordedWork> m_outstanding;
    /** The outputs submit() sent to the host, by where they lie. */
    std::map<uint32_t, std::shared_ptr<ReadBack>> m_reading;
    bool m_busy { false };
    /** What the tensors given out of each buffer share, by set and binding. Gone once all of them are. */
    mutable std::map<std::pair<uint32_t, size_t>, std::weak_ptr<const void>> m_given_out;
};

} // namespace MayaFlux::Yantra
