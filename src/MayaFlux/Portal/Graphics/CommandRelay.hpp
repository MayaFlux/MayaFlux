#pragma once

#include "ShaderUtils.hpp"
#include "SlotMachine.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKTimeline.hpp"
#include "MayaFlux/Transitive/Memory/FlatMap.hpp"
#include "MayaFlux/Transitive/Memory/Intake.hpp"
#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"
#include "MayaFlux/Transitive/Memory/SweepList.hpp"

namespace MayaFlux::Core {
class VulkanBackend;
class VKImage;
}

namespace MayaFlux::Portal::Graphics {

/**
 * @class CommandRelay
 * @brief Takes recorded work from any thread to a queue, and says when it has arrived.
 *
 * Command buffers, barriers, submission, waiting, and what has to stay alive until the
 * device has finished. Shaders are ShaderFoundry's, and ComputePress and RenderFlow
 * record their dispatches and draws into the command buffers begun here.
 *
 * @code{.cpp}
 * auto& relay = Portal::Graphics::get_command_relay();
 * const auto commands = relay.begin_commands(CommandRelay::CommandBufferType::COMPUTE);
 * press.bind_all(commands, pipeline, sets, &push, sizeof(push));
 * press.dispatch(commands, groups, 1, 1);
 * relay.submit_and_wait(commands);
 * @endcode
 *
 * Work of several users that belongs together goes through a Recording, which submits
 * nothing before it is asked to.
 *
 * Recording, submitting and releasing command buffers may happen on any number of
 * threads at once, without locks. Each command buffer is recorded by one thread at a
 * time. initialize(), stop() and shutdown() need every other call to have finished.
 */
class MAYAFLUX_API CommandRelay {
public:
    enum class CommandBufferType : uint8_t {
        GRAPHICS,
        COMPUTE,
        TRANSFER
    };

    enum class CommandBufferLevel : uint8_t {
        PRIMARY,
        SECONDARY
    };

    class Recording;

    /**
     * @class Piece
     * @brief Work recorded apart from everything else, and what follows it once it is pushed.
     *
     * One thread records into it and pushes it once. It is not recorded into after
     * that. One that is never pushed never runs.
     *
     * @code{.cpp}
     * auto piece = recording->begin_piece();
     * record_into(piece->command());
     * recording->push(piece);
     *
     * if (recording->wait(*piece)) {
     *     read();
     * }
     * @endcode
     */
    class MAYAFLUX_API Piece {
    public:
        explicit Piece(bool compute_isolated);
        ~Piece();

        Piece(const Piece&) = delete;
        Piece& operator=(const Piece&) = delete;
        Piece(Piece&&) = delete;
        Piece& operator=(Piece&&) = delete;

        /** @brief The command buffer to record into, begun on first use. */
        [[nodiscard]] CommandBufferID command();

        /** @brief Run release once the piece has completed, or once it is dropped without being pushed. */
        void release_after(std::function<void()> release);

        /** @brief True once the piece is on the queue. */
        [[nodiscard]] bool is_submitted() const noexcept;

        /** @brief True when its submission failed, so what it would have written was not. */
        [[nodiscard]] bool has_failed() const noexcept;

    private:
        friend Recording;

        void settle(uint64_t state) noexcept;
        [[nodiscard]] uint64_t settled() const noexcept;

        bool m_compute_isolated;
        CommandBufferID m_cmd { INVALID_COMMAND_BUFFER };
        std::vector<std::function<void()>> m_releases;
        const Recording* m_recording { nullptr };
        std::atomic<uint64_t> m_state { 0 };
    };

    /**
     * @class Recording
     * @brief Work of any number of users that goes to one queue together and in order.
     *
     * Users whose compute isolation setting agrees can append to one recording.
     * Nothing is submitted before submit(), wait() or start(). What is to be released
     * after the work stays alive until it has completed.
     *
     * Work is appended in two ways. command() is one command buffer that several
     * contexts take turns with, on one thread at a time. A Piece is recorded by one
     * owner alone and pushed when it is whole, from any thread, and any thread may
     * wait for it. Both run in the order they were recorded and pushed, and go to
     * the device together.
     */
    class MAYAFLUX_API Recording {
    public:
        using Piece = CommandRelay::Piece;

        /**
         * @param compute_isolated True for work confined to this compute workflow;
         *        false for resources shared with graphics. Isolated work uses the
         *        graphics queue when no distinct compute queue is available.
         */
        explicit Recording(bool compute_isolated = true);
        ~Recording();

        Recording(const Recording&) = delete;
        Recording& operator=(const Recording&) = delete;
        Recording(Recording&&) = delete;
        Recording& operator=(Recording&&) = delete;

        /**
         * @brief The command buffer to record into, begun on first use.
         *
         * It closes when a piece is pushed and at submit(), and the next call begins
         * another. While it is open, push and submit from the thread that records into it.
         */
        [[nodiscard]] CommandBufferID command();

        /** @brief A piece for this recording, with its compute isolation setting. From any thread. */
        [[nodiscard]] std::shared_ptr<Piece> begin_piece() const;

        /**
         * @brief Append a piece behind everything recorded so far. From any thread, and nothing is submitted.
         * @throws std::invalid_argument When the piece has another compute isolation setting.
         */
        void push(const std::shared_ptr<Piece>& piece);

        /**
         * @brief Submit the pieces pushed so far, and return once this one is on the queue. From any thread.
         *
         * Work submitted to the same queue afterwards runs behind it. Leaves command() open, as wait does.
         *
         * @return False when its submission failed, or the piece was not pushed here.
         */
        [[nodiscard]] bool start(const Piece& piece);

        /**
         * @brief Submit the pieces pushed so far and wait until this one has completed. From any thread.
         *
         * Leaves what is open in command() open: it was begun after the piece.
         *
         * @return False when its submission failed, or the piece was not pushed here.
         */
        [[nodiscard]] bool wait(const Piece& piece);

        /** @brief True once the piece has completed or failed. Never waits and submits nothing. */
        [[nodiscard]] bool is_complete(const Piece& piece) const;

        /**
         * @brief True while something is recorded and not yet submitted.
         */
        [[nodiscard]] bool is_open() const { return has_open_command() || !m_pieces.empty(); }
        [[nodiscard]] bool compute_isolated() const { return m_compute_isolated; }

        /**
         * @brief Declare that only the host reads what this recording writes.
         *
         * Rendering and image uploads then do not wait for its submissions. See
         * CommandRelay::set_host_consumed.
         */
        void set_host_consumed() { m_host_consumed = true; }

        /**
         * @brief Run release once everything recorded so far has completed.
         *
         * Held until the next submit while the recording is open; otherwise handed
         * to CommandRelay::release_after_submit at once. From any thread.
         */
        void release_after(std::function<void()> release);

        /**
         * @brief Submit what has been recorded, without waiting.
         *
         * Ends the recording with a barrier that orders later commands and host
         * reads behind its writes. Does nothing when nothing is recorded.
         *
         * @return The fence of the most recent submission, owned by the
         *         recording: poll it with is_complete(), never release it.
         *         INVALID_FENCE when nothing is outstanding.
         */
        FenceID submit();

        /**
         * @brief True once the submission behind fence has completed.
         *
         * Every submission goes to the selected queue in order and ends with the
         * closing barrier, so the latest one completes after all earlier ones.
         * Only the latest fence is kept; an earlier fence counts as complete once
         * the latest has signaled.
         */
        [[nodiscard]] bool is_complete(FenceID fence);

        /**
         * @brief Submit what has been recorded and wait until every submission of
         *        this recording has completed.
         */
        void wait();

        /**
         * @brief Record the barrier every submission of a recording ends with.
         *
         * Orders every later command, and host reads after completion, behind the
         * compute and transfer writes recorded so far.
         */
        static void record_closing_barrier(CommandBufferID cmd_id);

    private:
        [[nodiscard]] bool has_open_command() const { return m_cmd.load(std::memory_order_acquire) != INVALID_COMMAND_BUFFER; }

        /** @brief End the recording of a piece and put it behind the others. */
        void append(const std::shared_ptr<Piece>& piece);

        /** @brief Append what is open in command(), with the releases that wait for it. */
        void close_command();

        /** @brief Move the releases that wait for command() into a piece. */
        void take_releases(Piece& piece);

        /**
         * @brief Submit every piece as one submission.
         * @return False when another thread is at it, which then submits these too.
         */
        bool submit_pieces();

        /** @brief One submission of a batch. Runs for one batch at a time. */
        void submit_batch(const std::vector<std::shared_ptr<Piece>>& batch, std::vector<std::function<void()>>& releases);

        bool m_host_consumed {};
        bool m_compute_isolated;
        std::atomic<CommandBufferID> m_cmd { INVALID_COMMAND_BUFFER };
        std::atomic<FenceID> m_last { INVALID_FENCE };
        /** Point of the latest submission. It only rises, and is set before the fence. */
        std::atomic<uint64_t> m_point { 0 };
        Memory::Intake<std::function<void()>> m_releases;
        Memory::Intake<std::shared_ptr<Piece>> m_pieces;
    };

    static CommandRelay& instance();

    CommandRelay(const CommandRelay&) = delete;
    CommandRelay& operator=(const CommandRelay&) = delete;
    CommandRelay(CommandRelay&&) noexcept = delete;
    CommandRelay& operator=(CommandRelay&&) noexcept = delete;

    /**
     * @brief Start with a backend, before anything records.
     * @return False for a null backend.
     */
    bool initialize(const std::shared_ptr<Core::VulkanBackend>& backend);

    /**
     * @brief Wait for the device and free every command buffer. Recording may go on afterwards.
     *
     * Call it before destroying pipelines or resources that command buffers refer to.
     */
    void stop();

    /**
     * @brief Free every command buffer and sync object, after ComputePress and RenderFlow have shut down.
     */
    void shutdown();

    [[nodiscard]] bool is_initialized() const { return m_backend != nullptr; }

    //==========================================================================
    // Command Recording
    //==========================================================================

    /**
     * @brief Begin recording command buffer
     * @param type Command buffer type (GRAPHICS, COMPUTE, TRANSFER)
     * @return Command buffer ID
     */
    CommandBufferID begin_commands(CommandBufferType type);

    /**
     * @brief Begin a command buffer for dispatches on the queue they belong to.
     * @param isolated True for work that shares nothing with graphics. It goes to a compute
     *        queue of its own where the device has one. All other work goes to the graphics queue.
     */
    CommandBufferID begin_compute_commands(bool isolated);

    /**
     * @brief Begin recording a secondary command buffer for dynamic rendering
     * @param color_format Format of the color attachment (from swapchain)
     * @return Command buffer ID
     *
     * With dynamic rendering, secondary buffers don't need render pass objects.
     * They only need to know the attachment formats they'll render to.
     */
    CommandBufferID begin_secondary_commands(
        vk::Format color_format,
        vk::Format depth_format = vk::Format::eUndefined);

    /**
     * @brief Begin a secondary command buffer for a pass with several color attachments
     * @param color_formats The format of each color attachment, in output order
     * @param depth_format Depth format of the pass, or undefined for none
     */
    CommandBufferID begin_secondary_commands(
        std::span<const vk::Format> color_formats,
        vk::Format depth_format = vk::Format::eUndefined);

    /**
     * @brief Get Vulkan command buffer handle from CommandBufferID
     * @param cmd_id Command buffer ID
     */
    vk::CommandBuffer get_command_buffer(CommandBufferID cmd_id);

    /**
     * @brief End recording command buffer
     * @param cmd_id Command buffer ID to end
     * @return True if successful, false if invalid ID or not active
     */
    bool end_commands(CommandBufferID cmd_id);

    /**
     * @brief Free all allocated command buffers
     */
    void free_all_command_buffers();

    /**
     * @brief Release command buffers once the GPU has finished with the latest submission
     * @param cmd_ids Command buffers recorded for work already handed to the queue
     *
     * The buffers are freed and their IDs invalidated after every submission made
     * so far has completed. Safe for IDs that were never submitted.
     */
    void retire_after_submit(std::span<const CommandBufferID> cmd_ids);

    /**
     * @brief Run a release action once every submission made so far has completed
     * @param release Action that frees resources the submitted work may still read
     *
     * Runs immediately when nothing has been submitted. The action runs from the next
     * command buffer allocation after completion, on the thread that allocates it.
     */
    void release_after_submit(std::function<void()> release);

    /**
     * @brief Block until every submission made so far has completed
     */
    void wait_submitted();

    /**
     * @brief Keep a slot claimed until the work recorded in a command buffer completes
     * @param cmd_id Command buffer that reads the slot
     * @param hold Lease on the slot; ignored if empty or the command buffer is unknown
     *
     * The lease is dropped once the command buffer's submission has completed,
     * or when it is released without having been submitted.
     */
    void hold_until_complete(CommandBufferID cmd_id, SlotLease hold);

    /** Keep a managed image allocation alive while this command can use it. */
    void hold_image(CommandBufferID cmd_id, const std::shared_ptr<Core::VKImage>& image);

    //==========================================================================
    // Memory Barriers and Synchronization
    //==========================================================================

    /**
     * @brief Submit command buffer and wait for completion
     * @param cmd_id Command buffer ID to submit
     */
    void submit_and_wait(CommandBufferID cmd_id);

    /**
     * @brief Submit command buffer asynchronously, returning a fence
     * @param cmd_id Command buffer ID to submit
     * @return Fence ID to wait on later
     */
    FenceID submit_async(CommandBufferID cmd_id);

    /**
     * @brief Submit several command buffers as one submission, without waiting.
     *
     * They run in the order given, under one fence. The submission waits for
     * everything any of them was given to wait for. Rendering leaves it out only
     * when every one of them is host consumed.
     *
     * @param cmd_ids Command buffers of one type, each given once.
     * @return Fence of the submission. INVALID_FENCE when the list is empty or the
     *         submit failed, and when one is unknown, already ended or of another
     *         type, in which case none of them is touched.
     */
    FenceID submit_async(std::span<const CommandBufferID> cmd_ids);

    /**
     * @brief Submit command buffer asynchronously, returning a semaphore
     * @param cmd_id Command buffer ID to submit
     * @return Semaphore ID to wait on later
     */
    SemaphoreID submit_with_signal(CommandBufferID cmd_id);

    /**
     * @brief Submit the commands recorded for deferred submission
     * @return Point on the graphics queue timeline, or an empty point when nothing was pending
     *
     * Any later submission flushes them as well. Externally synchronized like every submit.
     */
    Core::TimelinePoint flush_deferred();

    /**
     * @brief Wait for fence to be signaled
     * @param fence_id Fence ID to wait on
     */
    void wait_for_fence(FenceID fence_id);

    /**
     * @brief Wait for multiple fences to be signaled
     * @param fence_ids Vector of fence IDs to wait on
     */
    void wait_for_fences(const std::vector<FenceID>& fence_ids);

    /**
     * @brief Invalidate the fence and free its associated command buffer.
     *
     * Must be called once per FenceID returned by submit_async. The command
     * buffer is freed once its submission completes. Failure to call this
     * leaks a command buffer slot every dispatch cycle.
     *
     * Safe to call with INVALID_FENCE.
     *
     * @param fence_id FenceID returned by submit_async.
     */
    void release_fence(FenceID fence_id);

    /**
     * @brief Check if fence is signaled
     * @param fence_id Fence ID to check
     * @return True if fence is signaled, false otherwise
     */
    bool is_fence_signaled(FenceID fence_id);

    /**
     * @brief Completion point of the submission behind a fence
     * @param fence_id FenceID returned by submit_async.
     * @return The point, or an empty point when the fence is unknown.
     */
    Core::TimelinePoint fence_point(FenceID fence_id) const;

    /**
     * @brief Block until the submission behind a point has completed. Returns at once for an empty point.
     */
    void wait_for(Core::TimelinePoint point) const;

    /**
     * @brief Whether the submission behind a point has completed. True for an empty point.
     */
    [[nodiscard]] bool is_complete(Core::TimelinePoint point) const;

    /**
     * @brief Begin command buffer that waits on a semaphore
     * @param type Command buffer type (GRAPHICS, COMPUTE, TRANSFER)
     * @param wait_semaphore Semaphore ID returned by submit_with_signal
     * @param wait_stage Pipeline stage to wait at
     * @return Command buffer ID, or INVALID_COMMAND_BUFFER for an unknown semaphore
     *
     * The wait is carried into the submission. A binary semaphore is consumed by
     * the wait, so it can be waited on once per signal.
     */
    CommandBufferID begin_commands_with_wait(
        CommandBufferType type,
        SemaphoreID wait_semaphore,
        vk::PipelineStageFlags2 wait_stage);

    /**
     * @brief Make a command buffer's submission wait, on the GPU, for an earlier one on any queue.
     *
     * A command buffer holds one wait. This replaces one set before, by an
     * earlier call or by begin_commands_with_wait.
     *
     * @param cmd_id Command buffer not yet submitted.
     * @param after Point of the earlier submission, as fence_point gives it. An empty point waits for nothing.
     * @param stage Pipeline stages of cmd_id that wait.
     */
    void wait_on(CommandBufferID cmd_id, Core::TimelinePoint after, vk::PipelineStageFlags2 stage);

    /**
     * @brief Declare that only the host reads what a command buffer writes, through its own fence.
     *
     * Rendering and image uploads wait for every submission whose output they
     * might read, on every queue. One marked here is left out, so a long compute
     * submission does not hold them back. Nothing it writes may be read by a
     * later submission that is not ordered after it explicitly.
     */
    void set_host_consumed(CommandBufferID cmd_id);

    /**
     * @brief Queue family a command buffer is submitted to.
     */
    [[nodiscard]] uint32_t queue_family(CommandBufferID cmd_id) const;

    /**
     * @brief Get Vulkan fence handle from FenceID
     * @param fence_id Fence ID
     */
    vk::Semaphore get_semaphore_handle(SemaphoreID semaphore_id);

    /**
     * @brief Insert buffer memory barrier
     */
    void buffer_barrier(
        CommandBufferID cmd_id,
        vk::Buffer buffer,
        vk::AccessFlags2 src_access,
        vk::AccessFlags2 dst_access,
        vk::PipelineStageFlags2 src_stage,
        vk::PipelineStageFlags2 dst_stage);

    /**
     * @brief One half of handing a buffer from one queue family to another.
     *
     * The release goes in a command buffer of src_family and the acquire in one
     * of dst_family that waits for it, both naming the same two families. Equal
     * families make it an ordinary buffer barrier.
     */
    void buffer_barrier(
        CommandBufferID cmd_id,
        vk::Buffer buffer,
        vk::AccessFlags2 src_access,
        vk::AccessFlags2 dst_access,
        vk::PipelineStageFlags2 src_stage,
        vk::PipelineStageFlags2 dst_stage,
        uint32_t src_family,
        uint32_t dst_family);

    /**
     * @brief Insert a global memory barrier covering every buffer and image
     */
    void memory_barrier(
        CommandBufferID cmd_id,
        vk::AccessFlags2 src_access,
        vk::AccessFlags2 dst_access,
        vk::PipelineStageFlags2 src_stage,
        vk::PipelineStageFlags2 dst_stage);

    /**
     * @brief Insert image memory barrier
     */
    void image_barrier(
        CommandBufferID cmd_id,
        vk::Image image,
        vk::ImageLayout old_layout,
        vk::ImageLayout new_layout,
        vk::AccessFlags2 src_access,
        vk::AccessFlags2 dst_access,
        vk::PipelineStageFlags2 src_stage,
        vk::PipelineStageFlags2 dst_stage);

    //==========================================================================
    // Queue Management
    //==========================================================================

    /**
     * @brief Get Vulkan graphics queue
     */
    [[nodiscard]] vk::Queue get_graphics_queue() const;

    /**
     * @brief Get Vulkan compute queue
     */
    [[nodiscard]] vk::Queue get_compute_queue() const;

    /**
     * @brief Get Vulkan transfer queue
     */
    [[nodiscard]] vk::Queue get_transfer_queue() const;

    //==========================================================================
    // Profiling
    //==========================================================================

    void begin_timestamp(CommandBufferID cmd_id, const std::string& label = "");
    void end_timestamp(CommandBufferID cmd_id, const std::string& label = "");

    struct TimestampResult {
        std::string label;
        uint64_t duration_ns;
        bool valid;
    };

    TimestampResult get_timestamp_result(CommandBufferID cmd_id, const std::string& label);

    //==========================================================================
    // Device Access
    //==========================================================================

    /**
     * @brief Get logical device handle
     */
    [[nodiscard]] vk::Device get_device() const;

    /**
     * @brief Get physical device handle
     *
     * Required by consumers that allocate raw Vulkan buffers directly
     * (e.g. GpuComputeOperation) and need memory type selection via
     * vk::PhysicalDevice::getMemoryProperties().
     */
    [[nodiscard]] vk::PhysicalDevice get_physical_device() const;

private:
    struct CommandBufferState {
        vk::CommandBuffer cmd;
        CommandBufferType type;
        CommandBufferLevel level { CommandBufferLevel::PRIMARY };
        bool is_active;
        vk::Semaphore wait_semaphore {};
        vk::PipelineStageFlags2 wait_stage;
        uint64_t wait_value {};
        bool host_consumed {};
        vk::QueryPool timestamp_pool;
        std::unordered_map<std::string, uint32_t> timestamp_queries;
        std::vector<SlotLease> holds;
        std::vector<std::shared_ptr<void>> image_holds;
    };

    struct FenceState {
        Core::TimelinePoint point {};
        CommandBufferID cmd_id { INVALID_COMMAND_BUFFER };
    };

    struct SemaphoreState {
        vk::Semaphore semaphore;
    };

    CommandRelay() = default;
    ~CommandRelay();

    std::shared_ptr<Core::VulkanBackend> m_backend;

    /**
     * Every map below is read without blocking and replaced whole on change, so
     * any thread may record and submit its own command buffers alongside the
     * others. A command buffer's state is shared, and only the thread recording
     * it changes it.
     */
    Memory::SnapshotCell<Memory::FlatMap<CommandBufferID, std::shared_ptr<CommandBufferState>>> m_command_buffers;

    struct RetiredCommand {
        CommandBufferID cmd_id { INVALID_COMMAND_BUFFER };
        Core::TimelineSnapshot completion;
    };

    Memory::SweepList<RetiredCommand> m_retired_commands;

    /** @brief The state of a recorded command buffer, or null when it is unknown. */
    std::shared_ptr<CommandBufferState> find_command(CommandBufferID cmd_id) const;

    /** @brief Adds a command buffer under a new ID. */
    CommandBufferID add_command(std::shared_ptr<CommandBufferState> state);

    void collect_retired_commands();
    void release_command(CommandBufferID cmd_id);
    Core::TimelinePoint submit_state(const CommandBufferState& state, std::span<const vk::SemaphoreSubmitInfo> signals = {});

    /** @brief Submit ended command buffers of one type together, in order, with the waits of all of them. */
    Core::TimelinePoint submit_states(std::span<const CommandBufferState* const> states, std::span<const vk::SemaphoreSubmitInfo> signals);

    struct FinishedTimestamp {
        CommandBufferID cmd_id { INVALID_COMMAND_BUFFER };
        TimestampResult result {};
    };

    static constexpr size_t k_finished_timestamp_capacity = 1024;

    /**
     * Results of command buffers that held timestamps, oldest first, kept up to
     * k_finished_timestamp_capacity. Only buffers that wrote timestamps add to
     * it, so the copy each addition makes stays off unprofiled work.
     */
    Memory::SnapshotCell<std::vector<FinishedTimestamp>> m_finished_timestamps;

    Memory::SnapshotCell<Memory::FlatMap<FenceID, FenceState>> m_fences;
    Memory::SnapshotCell<Memory::FlatMap<SemaphoreID, SemaphoreState>> m_semaphores;

    vk::Queue m_graphics_queue;
    vk::Queue m_compute_queue;
    vk::Queue m_transfer_queue;

    std::atomic<uint64_t> m_next_command_id { 1 };
    std::atomic<uint64_t> m_next_fence_id { 1 };
    std::atomic<uint64_t> m_next_semaphore_id { 1 };

    TimestampResult resolve_timestamp(const CommandBufferState& state, const std::string& label, bool wait);

    void cleanup_sync_objects();
};

/** @brief The command relay of the process. Starts with Portal::Graphics::initialize. */
inline MAYAFLUX_API CommandRelay& get_command_relay()
{
    return CommandRelay::instance();
}

} // namespace MayaFlux::Portal::Graphics
