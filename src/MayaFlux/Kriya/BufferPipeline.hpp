#pragma once

#include "BufferOperation.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

#include <map>

namespace MayaFlux::Buffers {
class DataReadProcessor;
}

namespace MayaFlux::Kriya {

/**
 * @class BufferPipeline
 * @brief A chain of operations over audio and graphics buffers, run by the scheduler.
 *
 * An operation captures from a buffer, transforms, routes, loads, fuses, modifies or
 * dispatches. An AudioBuffer and a VKBuffer are equal members: either can be captured
 * from, routed to, fused or modified, and a sound or a video stream can take the result.
 * The pipeline runs at the audio buffer rate, at the frame rate, or captures at the first
 * and does the rest at the second.
 *
 * **Core Concepts:**
 * - **Operations**: Composable units (capture, transform, route, modify, fuse) chained via >>
 * - **Execution Strategies**: PHASED (capture-then-process), STREAMING (immediate flow-through)
 * - **Capture Modes**: TRANSIENT (single), ACCUMULATE (concatenate), CIRCULAR (rolling buffer),
 *   WINDOWED (overlapping windows), TRIGGERED (conditional)
 * - **Timing Control**: Buffer-rate synchronization, sample-accurate delays, or immediate execution
 *
 * **Simple Capture & Route:**
 * ```cpp
 * auto pipeline = BufferPipeline::create(scheduler, buffer_manager);
 * *pipeline
 *     >> BufferOperation::capture_from(input_buffer)
 *         .for_cycles(1)
 *     >> BufferOperation::route_to_buffer(output_buffer);
 *
 * pipeline->execute_buffer_rate(100);  // Run for 100 audio buffer cycles
 * ```
 *
 * **Accumulation & Batch Processing (PHASED strategy):**
 * ```cpp
 * auto pipeline = BufferPipeline::create(scheduler, buffer_manager);
 * pipeline->with_strategy(ExecutionStrategy::PHASED)
 *     .capture_timing(Vruta::DelayContext::BUFFER_BASED);
 *
 * *pipeline
 *     >> BufferOperation::capture_from(audio_buffer)
 *         .for_cycles(20)  // Captures 20 times, concatenates into single buffer
 *     >> BufferOperation::transform([](const auto& data, uint32_t cycle) {
 *         const auto& accumulated = std::get<std::vector<double>>(data);
 *         // Process 20 * buffer_size samples as one batch
 *         return apply_batch_fft(accumulated);
 *     })
 *     >> BufferOperation::route_to_container(output_stream);
 *
 * pipeline->execute_buffer_rate();
 * ```
 *
 * **Real-Time Streaming Modification (STREAMING strategy):**
 * ```cpp
 * auto pipeline = BufferPipeline::create(scheduler, buffer_manager);
 * pipeline->with_strategy(ExecutionStrategy::STREAMING);
 *
 * *pipeline
 *     >> BufferOperation::capture_from(audio_buffer).for_cycles(1)
 *     >> BufferOperation::modify_buffer(audio_buffer, [noise](auto buf) {
 *         auto& data = buf->get_data();
 *         for (auto& sample : data) {
 *             sample *= noise->process_sample();  // Apply effect in-place
 *         }
 *     }).as_streaming();  // Processor stays attached across cycles
 *
 * pipeline->execute_buffer_rate();  // Runs continuously
 * ```
 *
 * **Circular Buffer for Rolling Analysis:**
 * ```cpp
 * *pipeline
 *     >> BufferOperation::capture_from(input_buffer)
 *         .for_cycles(100)
 *         .as_circular(2048)  // Maintains last 2048 samples
 *     >> BufferOperation::transform([](const auto& data, uint32_t cycle) {
 *         const auto& history = std::get<std::vector<double>>(data);
 *         return analyze_recent_trends(history);  // Always sees last 2048 samples
 *     });
 * ```
 *
 * **Windowed Capture with Overlap:**
 * ```cpp
 * *pipeline
 *     >> BufferOperation::capture_from(input_buffer)
 *         .for_cycles(50)
 *         .with_window(1024, 0.5f)  // 1024 samples, 50% overlap
 *     >> BufferOperation::transform([](const auto& data, uint32_t cycle) {
 *         const auto& window = std::get<std::vector<double>>(data);
 *         return apply_hann_window_and_fft(window);
 *     });
 * ```
 *
 * **Multi-Source Fusion:**
 * ```cpp
 * *pipeline
 *     >> BufferOperation::fuse_data(
 *         {mic_buffer, synth_buffer, file_buffer},
 *         [](std::vector<Kakshya::DataVariant>& sources, uint32_t cycle) {
 *             // Combine three audio sources with custom mixing
 *             return mix_sources(sources, {0.5, 0.3, 0.2});
 *         },
 *         output_buffer);
 * ```
 *
 * **Conditional Branching:**
 * ```cpp
 * pipeline->branch_if(
 *     [](uint32_t cycle) { return cycle % 16 == 0; },  // Every 16 cycles
 *     [](BufferPipeline& branch) {
 *         branch >> BufferOperation::dispatch_to([](const auto& data, uint32_t cycle) {
 *             save_analysis_snapshot(data, cycle);
 *         });
 *     },
 *     true  // Synchronous - wait for branch to complete
 * );
 * ```
 *
 * **Per-Iteration Routing (Immediate Routing):**
 * ```cpp
 * // ROUTE directly after CAPTURE → routes each iteration immediately
 * *pipeline
 *     >> BufferOperation::capture_from(input_buffer).for_cycles(20)
 *     >> BufferOperation::route_to_container(stream);  // Writes 20 times (streaming output)
 *
 * // ROUTE after TRANSFORM → routes accumulated result once
 * *pipeline
 *     >> BufferOperation::capture_from(input_buffer).for_cycles(20)
 *     >> BufferOperation::transform(process_fn)
 *     >> BufferOperation::route_to_container(stream);  // Writes 1 time (batch output)
 * ```
 *
 * **Graphics Buffers, at the Frame Rate:**
 * ```cpp
 * auto pipeline = BufferPipeline::create(scheduler, buffer_manager, io_manager);
 * *pipeline
 *     >> BufferOperation::capture_camera(io_manager, camera_config)
 *     >> BufferOperation::route_to_container(video_stream);
 *
 * pipeline->execute_frame_rate();
 * ```
 * A graphics capture is read back from the device: what one frame asks for arrives in a
 * later one, and operations after it are skipped until it does. Raw buffers and texture
 * array layers can be written; a buffer that regenerates its own storage (texture, mesh,
 * geometry, network geometry, volume) is refused, so write what feeds it instead.
 *
 * **Lifecycle Callbacks:**
 * ```cpp
 * pipeline->with_lifecycle(
 *     [](uint32_t cycle) { std::cout << "Cycle " << cycle << " start\n"; },
 *     [](uint32_t cycle) { std::cout << "Cycle " << cycle << " end\n"; }
 * );
 * ```
 *
 * **Execution Modes:**
 * - `execute_buffer_rate(N)`: Synchronized to audio buffer boundaries for N cycles
 * - `execute_continuous()`: Runs indefinitely until stopped
 * - `execute_for_cycles(N)`: Runs exactly N cycles then stops
 * - `execute_once()`: Single cycle execution
 * - `execute_scheduled(N, samples)`: With sample-accurate delays between operations
 * - `execute_frame_rate(N)`: One cycle or more frames each, on the graphics thread
 * - `execute_capture_to_frame(N)`: Captures every audio buffer, processes at a frame when
 *   a capture has what it asked for
 *
 * **Strategy Selection:**
 * - **PHASED** (default): Capture phase completes, then process phase runs
 *   - Best for: batch analysis, accumulation, FFT processing
 * - **STREAMING**: Operations flow through immediately, minimal latency
 *   - Best for: real-time effects, low-latency processing, modify_buffer
 *
 * Captures of one pipeline take their buffers one after another. To hear several sources
 * at the same moment, fuse them, run execute_capture_to_frame, or give each a pipeline.
 * What an operation stored lasts to the end of its cycle.
 *
 * @see BufferOperation For operation types and configuration
 * @see BufferCapture For capture modes and data accumulation strategies
 * @see Vruta::TaskScheduler For coroutine scheduling and timing
 * @see ExecutionStrategy For execution coordination patterns
 */
class MAYAFLUX_API BufferPipeline : public std::enable_shared_from_this<BufferPipeline> {
public:
    static std::shared_ptr<BufferPipeline> create(
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        std::shared_ptr<Buffers::BufferManager> buffer_manager = nullptr,
        std::shared_ptr<IO::IOManager> io_manager = nullptr)
    {
        return std::make_shared<BufferPipeline>(scheduler, std::move(buffer_manager), std::move(io_manager));
    }

    BufferPipeline() = default;
    explicit BufferPipeline(
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        std::shared_ptr<Buffers::BufferManager> buffer_manager = nullptr,
        std::shared_ptr<IO::IOManager> io_manager = nullptr);

    ~BufferPipeline();

    /**
     * @brief Name the object this pipeline works for, which its tasks then hold while they run.
     *
     * Applies to runs started afterwards, and must keep this pipeline alive.
     *
     * @param subject See Vruta::TaskConfig::subject.
     */
    void runs_for(const std::shared_ptr<void>& subject) { m_subject = subject; }

    /**
     * @brief Chain an operation to the pipeline.
     * @param operation BufferOperation to add to the processing chain
     * @return Reference to this pipeline for continued chaining
     */
    BufferPipeline& operator>>(BufferOperation&& operation)
    {
        m_operations.emplace_back(std::move(operation));
        return *this;
    }

    /**
     * @brief Add conditional branch to the pipeline.
     * @param condition Function that determines if branch should execute
     * @param branch_builder Function that configures the branch pipeline
     * @param synchronous If true, branch executes within main cycle (default: false)
     * @param samples_per_operation Number of samples per operation in branch (default: 1)
     * @return Reference to this pipeline for continued chaining
     */
    BufferPipeline& branch_if(std::function<bool(uint32_t)> condition,
        const std::function<void(BufferPipeline&)>& branch_builder,
        bool synchronous = false, uint64_t samples_per_operation = 1);

    /**
     * @brief Set lifecycle callbacks for cycle management.
     * @param on_cycle_start Function called at the beginning of each cycle
     * @param on_cycle_end Function called at the end of each cycle
     * @return Reference to this pipeline for continued chaining
     */
    BufferPipeline& with_lifecycle(
        std::function<void(uint32_t)> on_cycle_start,
        std::function<void(uint32_t)> on_cycle_end);

    /**
     * @brief Set the execution strategy for this pipeline
     * @param strategy Execution coordination strategy
     * @return Reference to this pipeline for chaining
     */
    BufferPipeline& with_strategy(ExecutionStrategy strategy)
    {
        m_execution_strategy = strategy;
        return *this;
    }

    /**
     * @brief Set timing mode for capture phase
     * @param mode Timing synchronization mode
     * @return Reference to this pipeline for chaining
     */
    BufferPipeline& capture_timing(Vruta::DelayContext mode)
    {
        m_capture_timing = mode;
        return *this;
    }

    /**
     * @brief Set timing mode for process phase
     * @param mode Timing synchronization mode
     * @return Reference to this pipeline for chaining
     */
    BufferPipeline& process_timing(Vruta::DelayContext mode)
    {
        m_process_timing = mode;
        return *this;
    }

    /**
     * @brief Get current execution strategy
     */
    inline ExecutionStrategy get_strategy() const { return m_execution_strategy; }

    // Update execute_buffer_rate to use new infrastructure:
    /**
     * @brief Execute pipeline synchronized to audio hardware cycle boundaries
     *
     * This now respects the configured execution strategy and timing modes.
     * Default strategy is PHASED with BUFFER_RATE timing.
     *
     * @param max_cycles Maximum number of audio cycles to process (0 = infinite)
     */
    void execute_buffer_rate(uint64_t max_cycles = 0);

    /**
     * @brief Execute the pipeline for a single cycle.
     *
     * Schedules the pipeline to run once through all operations. The execution
     * happens asynchronously via the scheduler's coroutine system. The pipeline
     * must have a scheduler and will be kept alive via shared_ptr until execution
     * completes.
     *
     * @throws std::runtime_error if pipeline has no scheduler
     *
     * @note This is asynchronous - the function returns immediately and execution
     *       happens when the scheduler processes the coroutine.
     */
    void execute_once();

    /**
     * @brief Execute the pipeline for a specified number of cycles.
     * @param cycles Number of processing cycles to execute
     *
     * Schedules the pipeline to run for the given number of cycles. Each cycle
     * processes all operations once. Execution is asynchronous via the scheduler.
     * The pipeline remains alive until all cycles complete.
     *
     * @throws std::runtime_error if pipeline has no scheduler
     *
     * @note Execution happens asynchronously - this function returns immediately.
     */
    void execute_for_cycles(uint64_t cycles = 0);

    /**
     * @brief Start continuous execution of the pipeline.
     *
     * Schedules the pipeline to run indefinitely until stop_continuous() is called.
     * The pipeline processes all operations in each cycle and automatically
     * advances to the next cycle. The pipeline keeps itself alive via shared_ptr
     * during continuous execution.
     *
     * @throws std::runtime_error if pipeline has no scheduler
     *
     * @note Execution is asynchronous. Call stop_continuous() to halt execution.
     * @see stop_continuous()
     */
    void execute_continuous();

    /**
     * @brief Stop continuous execution of the pipeline.
     *
     * Signals the pipeline to stop after completing the current cycle. The
     * pipeline will gracefully terminate its execution loop. Has no effect
     * if the pipeline is not currently executing continuously.
     *
     * @note This only sets a flag - actual termination happens at the end of
     *       the current cycle.
     */
    inline void stop_continuous() { m_continuous_execution = false; }

    /**
     * @brief End a running pipeline now.
     *
     * Cancels the pipeline's routine, releases the reference it holds to itself and
     * fires the on_complete callback once. Nothing runs after the cycle in progress.
     * Does nothing if the pipeline is not running.
     */
    void end();

    /** @brief True from an execute call until the pipeline ends or runs out of cycles. */
    [[nodiscard]] bool is_running() const;

    /**
     * @brief Execute pipeline with sample-accurate timing between operations.
     * @param max_cycles Maximum number of cycles to execute (0 = infinite)
     * @param samples_per_operation Number of samples to wait between operations (default: 1)
     *
     * Schedules pipeline execution with precise timing control. After each operation
     * within a cycle, the pipeline waits for the specified number of samples before
     * proceeding. Useful for rate-limiting operations or creating timed sequences.
     *
     * @throws std::runtime_error if pipeline has no scheduler
     *
     * @note Execution is asynchronous. The pipeline keeps itself alive until completion.
     */
    void execute_scheduled(uint64_t max_cycles = 0, uint64_t samples_per_operation = 1);

    /**
     * @brief Execute pipeline with real-time rate control.
     * @param max_cycles Maximum number of cycles to execute
     * @param seconds_per_operation Duration between operations in seconds
     *
     * Convenience wrapper around execute_scheduled() that converts time intervals
     * to sample counts based on the scheduler's sample rate. Enables natural
     * specification of timing in seconds rather than samples.
     *
     * @throws std::runtime_error if pipeline has no scheduler
     *
     * Example:
     * ```cpp
     * // Execute 10 cycles with 0.5 seconds between operations
     * pipeline->execute_scheduled_at_rate(10, 0.5);
     * ```
     */
    void execute_scheduled_at_rate(uint32_t max_cycles = 0, double seconds_per_operation = 1);

    /**
     * @brief Execute the pipeline at graphics frame rate.
     * @param max_cycles Maximum number of cycles to execute (0 = infinite)
     * @param frames_per_operation Frames to wait after each processing operation (0 = none)
     *
     * Runs the configured strategy on a GraphicsRoutine. Each capture iteration
     * takes one frame, so a graphics capture armed in one frame resolves in the
     * next. The capture and process timing modes apply only to buffer and sample
     * rate execution. A pipeline with no waiting operation still advances one
     * cycle per frame.
     *
     * @throws std::runtime_error if pipeline has no scheduler
     *
     * @note Execution is asynchronous. The pipeline keeps itself alive until completion.
     */
    void execute_frame_rate(uint64_t max_cycles = 0, uint64_t frames_per_operation = 0);

    /** @brief Samples one capture can hold for the frame side under execute_capture_to_frame, about 2.7 s at 48 kHz. */
    static constexpr size_t k_capture_queue_samples = size_t { 1 } << 17;

    /**
     * @brief Capture at audio buffer rate and do everything else at frame rate.
     *
     * Two cadences in one pipeline, for work that takes longer than a buffer over
     * audio that must not be missed: analysis, GPU compute, a model. Captures run
     * every buffer cycle. A pipeline cycle runs at a frame, once for each time a
     * capture's settings are satisfied, with what it gathered as one
     * std::vector<double>, and the remaining operations and branches run as under
     * execute_frame_rate.
     *
     * A capture takes an audio buffer, and its settings mean:
     * - plain: everything that arrived since the last frame
     * - for_cycles(n): every n blocks joined
     * - with_window(size, overlap): each complete window, counted in samples and
     *   carried across frames, so one frame may run several cycles
     * - as_circular(size): the newest size samples, when new ones arrived
     * - until_condition: as a plain capture, of the blocks for which it held; it is
     *   asked every buffer cycle
     *
     * An on_data_ready callback of a capture runs every buffer cycle. When frames
     * fall further behind than k_capture_queue_samples the newest samples are
     * lost, counted by dropped_samples(). The capture and process timing modes and
     * the strategy do not apply.
     *
     * @code
     * *pipeline
     *     >> BufferOperation::capture_from(listener)
     *     >> BufferOperation::dispatch_to([](Kakshya::DataVariant& heard, uint32_t) { });
     * pipeline->execute_capture_to_frame();
     * @endcode
     *
     * @param max_cycles Pipeline cycles to run, 0 to run until end() or stop_continuous().
     * @throws std::invalid_argument When there is no capture, or one does not take an audio buffer.
     * @throws std::logic_error When the pipeline is already running.
     * @throws std::runtime_error When the pipeline has no scheduler.
     */
    void execute_capture_to_frame(uint64_t max_cycles = 0);

    /** @brief Samples the last execute_capture_to_frame run could not hand on. */
    [[nodiscard]] uint64_t dropped_samples() const;

    /**
     * @brief Where the current delivery of a capture came from, under execute_capture_to_frame.
     *
     * [first, end) stretches in the order heard. For a capture of a buffer they
     * count samples from the start of the run, blocks its condition refused and
     * samples that were lost included, so a delivery that spans a gap has more
     * than one. Read it from an operation of the same cycle.
     *
     * @param operation Index of the capture among the pipeline's operations.
     * @return Empty when that capture delivered nothing this cycle, or is not one.
     */
    [[nodiscard]] std::vector<std::pair<uint64_t, uint64_t>> capture_stretches(size_t operation) const;

    /**
     * @brief Execute pipeline synchronized to audio hardware cycle boundaries
     *
     * Creates a coroutine and registers it with the scheduler using the processing hook
     * for timing synchronization. The pipeline will be added to the scheduler at the
     * start of each audio cycle, ensuring buffer operations complete before the buffer
     * manager reads data.
     *
     * @param max_cycles Maximum number of audio cycles to process (0 = infinite)
     */
    // void execute_buffer_rate(uint32_t max_cycles = 0);

    // State management

    /**
     * @brief Mark operation data as consumed for cleanup.
     * @param operation_index Index of the operation in the pipeline
     *
     * Manually marks an operation's data state as consumed, allowing it to be
     * cleaned up in the next cleanup cycle. Useful for manual data lifecycle
     * management in custom processing scenarios.
     *
     * @note Out-of-range indices are silently ignored.
     */
    void mark_data_consumed(uint32_t operation_index);

    /**
     * @brief Check if any operations have pending data ready for processing.
     * @return true if any operation has data in READY state, false otherwise
     *
     * Queries the data states of all operations to determine if there is
     * unprocessed data available. Useful for synchronization and debugging.
     */
    bool has_pending_data() const;

    /** @brief The routine of the last run, or null before one. */
    [[nodiscard]] const std::shared_ptr<Vruta::Routine>& routine() const { return m_routine; }

    /** @brief Its operations, in the order they were added. */
    [[nodiscard]] const std::vector<BufferOperation>& operations() const { return m_operations; }

    /** @brief The pipelines branch_if() made, in the order they were added. */
    [[nodiscard]] std::vector<std::shared_ptr<BufferPipeline>> branches() const;

    /**
     * @brief Whether an operation ran in the last cycle that finished.
     *
     * False before one has, for one that was not due, or that was given nothing to run on under execute_capture_to_frame.
     * A when() ran if it let the cycle go on.
     * @param operation Index among operations(). One out of range has not.
     */
    [[nodiscard]] bool ran(size_t operation) const
    {
        return operation < m_ran.size() && m_ran[operation];
    }

    /**
     * @brief Get the current cycle number.
     * @return Current cycle count since pipeline creation or last reset
     *
     * Returns the internal cycle counter that increments with each complete
     * cycle execution. Useful for cycle-dependent logic and debugging.
     */
    uint32_t get_current_cycle() const { return m_current_cycle; }

    /**
     * @brief The dynamic video stream of the first operation that writes one.
     *
     * An operation chained with >> is moved into the pipeline, so this is how to
     * reach the stream that capture_to_stream created, for example to set up
     * playback with lag_behind_head. Null if no operation has a stream.
     */
    [[nodiscard]] std::shared_ptr<Kakshya::DynamicVideoStream> get_graphics_stream() const
    {
        for (const auto& op : m_operations) {
            if (auto stream = op.get_graphics_stream()) {
                return stream;
            }
        }
        return nullptr;
    }

    /**
     * @brief Register a callback fired once when pipeline execution ends.
     *
     * Fires when the cycle limit exhausts, stop_continuous() terminates the loop, or
     * something the pipeline calls throws, which is logged and stops this pipeline
     * only. Not fired if the pipeline is destroyed mid-execution.
     *
     * A pipeline nobody else holds is released after this, once its last write has
     * reached the target buffer.
     *
     * @param cb Callback with no arguments.
     * @return Reference to this pipeline for chaining.
     */
    BufferPipeline& on_complete(std::function<void()> cb);

private:
    friend class Earshot;
    friend class SamplingPipeline;

    enum class DataState : uint8_t {
        EMPTY, ///< No data available
        READY, ///< Data ready for processing
        CONSUMED, ///< Data has been processed
        EXPIRED ///< Data has expired and should be cleaned up
    };

    struct BranchInfo {
        std::function<bool(uint32_t)> condition;
        std::shared_ptr<BufferPipeline> pipeline;
        bool synchronous;
        uint64_t samples_per_operation;
    };

    /** @brief One execution: the routine that runs it, and whether its end was reported. */
    struct Run {
        std::weak_ptr<Vruta::Routine> routine;
        bool is_branch { false };
        std::atomic<bool> finished { false };
    };

    std::shared_ptr<Run> m_run;
    std::weak_ptr<void> m_subject;
    std::shared_ptr<Buffers::AudioBuffer> m_output; ///< Left silent when a run ends
    std::shared_ptr<Vruta::Routine> m_routine;
    std::shared_ptr<Buffers::BufferManager> m_buffer_manager;
    std::shared_ptr<IO::IOManager> m_io_manager;
    std::weak_ptr<Vruta::TaskScheduler> m_scheduler; ///< Weak, since its tasks hold this

    std::vector<BufferOperation> m_operations;
    std::vector<DataState> m_data_states;
    bool m_shut {}; ///< A CONDITION was false in this cycle, under STREAMING
    std::vector<uint8_t> m_ran; ///< Whether each operation ran in the last cycle that finished
    std::unordered_map<BufferOperation*, Kakshya::DataVariant> m_operation_data;
    struct GraphicsReader {
        std::shared_ptr<Buffers::VKBuffer> buffer;
        std::shared_ptr<Buffers::DataReadProcessor> processor;
    };

    struct CaptureQueues;

    std::shared_ptr<CaptureQueues> m_capture_queues;
    std::shared_ptr<Vruta::Routine> m_capture_routine;
    std::map<std::pair<const BufferOperation*, const Buffers::VKBuffer*>, GraphicsReader> m_readers;
    std::vector<BranchInfo> m_branches;
    std::vector<std::shared_ptr<Vruta::Routine>> m_branch_tasks;
    std::function<void(uint32_t)> m_cycle_start_callback;
    std::function<void(uint32_t)> m_cycle_end_callback;
    std::function<void()> m_on_complete;

    uint64_t m_current_cycle { 0 };
    uint64_t m_max_cycles { 0 };
    bool m_continuous_execution { false };
    ExecutionStrategy m_execution_strategy { ExecutionStrategy::PHASED };
    Vruta::DelayContext m_capture_timing { Vruta::DelayContext::BUFFER_BASED };
    Vruta::DelayContext m_process_timing { Vruta::DelayContext::SAMPLE_BASED };

    void capture_operation(BufferOperation& op, uint64_t cycle);
    static Vruta::SoundRoutine capture_into_queues(std::shared_ptr<CaptureQueues> queues, std::weak_ptr<Vruta::TaskScheduler> clock);
    Vruta::GraphicsRoutine process_from_queues(uint64_t max_cycles, bool continuous);
    void stop_capture();
    bool route_image(BufferOperation& op);
    std::optional<Kakshya::DataVariant> read_graphics_buffer(BufferOperation& op, const std::shared_ptr<Buffers::VKBuffer>& buffer);
    void reset_accumulated_data();
    bool has_immediate_routing(const BufferOperation& op) const;

    void process_operation(BufferOperation& op, uint64_t cycle);
    void process_transform(BufferOperation& op, uint64_t cycle);
    void process_route(BufferOperation& op);
    void process_load(BufferOperation& op);
    void process_fuse(BufferOperation& op, uint64_t cycle);
    void process_dispatch(BufferOperation& op, uint64_t cycle);
    void process_modify(BufferOperation& op, uint64_t cycle);
    void prepare_displays();
    void queue_graphics_write(BufferOperation& op, const std::shared_ptr<Buffers::VKBuffer>& target, const Kakshya::DataVariant& data);
    std::shared_ptr<Vruta::SoundRoutine> dispatch_branch_async(BranchInfo& branch, uint64_t cycle);
    std::shared_ptr<Vruta::GraphicsRoutine> dispatch_frame_branch(BranchInfo& branch);
    std::vector<std::shared_ptr<Vruta::Routine>> dispatch_cycle_branches(bool frame_rate);
    static bool any_active(const std::vector<std::shared_ptr<Vruta::Routine>>& tasks);

    bool operation_due(const BufferOperation& op) const;

    /** @brief Ask the CONDITION at an index whether the operations after it run in this cycle. */
    [[nodiscard]] bool lets_on(size_t index);

    /** @brief Whether a CONDITION comes before an operation. */
    [[nodiscard]] bool after_condition(size_t index) const;

    uint32_t operation_iterations(const BufferOperation& op) const;
    void start_cycle();
    void reset_cycle_state();
    void flow_through(size_t index, uint64_t cycle);
    void finish_cycle();

    void begin_run(bool is_branch = false);
    void finish_run(Run& run);

    /** @brief Schedule the routine of the current run, whose task holds the subject or else this pipeline. */
    void launch(const std::shared_ptr<Vruta::Routine>& routine);

    /** @brief What the tasks of a run hold. */
    [[nodiscard]] std::shared_ptr<void> held_by_tasks();

    /** @brief Take the task of an ended run off the scheduler. */
    void leave(const Run& run);

    void silence_output();
    static void report_failure(std::string_view reason);
    [[nodiscard]] bool has_pending_writes() const;
    [[nodiscard]] bool awaits_last_write(const std::shared_ptr<Run>& run) const;

    void cleanup_expired_data();
    void cleanup_completed_branches();

    Vruta::SoundRoutine execute_internal(uint64_t max_cycles, uint64_t samples_per_operation);
    Vruta::SoundRoutine execute_phased(uint64_t max_cycles, uint64_t samples_per_operation);
    Vruta::SoundRoutine execute_streaming(uint64_t max_cycles, uint64_t samples_per_operation);

    Vruta::GraphicsRoutine execute_frame_internal(uint64_t max_cycles, uint64_t frames_per_operation);
    Vruta::GraphicsRoutine execute_frame_phased(uint64_t max_cycles, uint64_t frames_per_operation);
    Vruta::GraphicsRoutine execute_frame_streaming(uint64_t max_cycles, uint64_t frames_per_operation);
};

/**
 * @struct RunningPipeline
 * @brief Kept by the routine of a running pipeline, to get from a task to the pipeline. That of a branch keeps none.
 *
 * @code
 * if (const auto* running = task->get_state<Kriya::RunningPipeline>()) {
 *     if (const auto pipeline = running->pipeline.lock())
 *         show(pipeline->get_current_cycle(), pipeline->operations().size());
 * }
 * @endcode
 */
struct RunningPipeline {
    std::weak_ptr<BufferPipeline> pipeline;
};

inline std::shared_ptr<BufferPipeline> operator>>(
    std::shared_ptr<BufferPipeline> pipeline,
    BufferOperation&& operation)
{
    *pipeline >> std::move(operation);
    return pipeline;
}

inline std::shared_ptr<BufferPipeline> operator>>(
    std::shared_ptr<BufferPipeline> pipeline,
    BufferOperation& operation) // <-- Accepts lvalue
{
    *pipeline >> std::move(operation);
    return pipeline;
}

/**
 * @brief Record a live input channel into one channel of a stream for a number of audio cycles.
 *
 * Registers a listener on @p input_channel, captures it once per audio cycle
 * and appends each block to @p stream at the write head of @p stream_channel.
 * The pipeline starts at once and ends when @p cycles blocks have been written,
 * or when its end() is called. A linear stream grows and keeps the whole take;
 * a circular one keeps the newest frames. With a monitor channel the listener is
 * also mixed to that output channel, so the input is heard.
 *
 * The listener is released through the pipeline's on_complete, so setting
 * another on_complete on the pipeline replaces the release and leaves the
 * listener registered.
 *
 * @code
 * auto [pipeline, listener] = Kriya::record(scheduler, buffer_manager, stream, 0, 500);
 * @endcode
 *
 * To record again into the same listener once it has ended, use record_into,
 * which registers the listener again. The stream keeps appending, so a linear
 * stream then holds both takes.
 *
 * @code
 * auto again = Kriya::record_into(scheduler, buffer_manager, stream, listener, 0, 500);
 * @endcode
 *
 * @param scheduler Scheduler that runs the pipeline.
 * @param buffer_manager Manager that owns the input channels.
 * @param stream Destination.
 * @param input_channel Input channel to record.
 * @param cycles Audio cycles to record, 0 to record until the pipeline ends.
 * @param monitor Output channel to also hear the input on, or none.
 * @param stream_channel Channel of the stream that receives the signal.
 * @return The running pipeline and the listener buffer, or two null pointers when the scheduler, manager or stream is null.
 */
MAYAFLUX_API std::pair<std::shared_ptr<BufferPipeline>, std::shared_ptr<Buffers::AudioBuffer>> record(
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Kakshya::DynamicSoundStream>& stream,
    uint32_t input_channel,
    uint64_t cycles,
    std::optional<uint32_t> monitor = std::nullopt,
    uint32_t stream_channel = 0);

/**
 * @brief Record a live input channel into a stream through a listener buffer you supply.
 *
 * Like record, but for a listener that already exists, for example the one
 * record returned: it registers @p listener on @p input_channel again, mixes it
 * to @p monitor if given, and starts a new pipeline that ends after @p cycles
 * blocks and releases the listener the same way.
 *
 * @param listener The buffer that receives the input.
 * @return The running pipeline, or null when the listener, scheduler, manager or stream is null.
 */
MAYAFLUX_API std::shared_ptr<BufferPipeline> record_into(
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Kakshya::DynamicSoundStream>& stream,
    const std::shared_ptr<Buffers::AudioBuffer>& listener,
    uint32_t input_channel,
    uint64_t cycles,
    std::optional<uint32_t> monitor = std::nullopt,
    uint32_t stream_channel = 0);

}
