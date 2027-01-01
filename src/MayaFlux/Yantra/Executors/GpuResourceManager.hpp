#pragma once

#include "MayaFlux/Portal/Graphics/ComputePress.hpp"
#include "MayaFlux/Transitive/Memory/Intake.hpp"
#include "MayaFlux/Yantra/OperationSpec/ExecutionContext.hpp"

namespace MayaFlux::Kakshya {
class DeviceWork;
}

namespace MayaFlux::Yantra {

using GpuComputeConfig = Portal::Graphics::GpuComputeConfig;
using GpuBufferBinding = Portal::Graphics::GpuBufferBinding;

struct GpuResourceManagerImpl;
struct SharedAllocation;
struct SharedOwnerToken;
struct SharedCell;

/**
 * @struct SharedBufferInfo
 * @brief What a shared buffer slot declares about itself.
 *
 * The element type is the one the owner last declared with ensure_shared_buffer.
 * The generation increases each time the owner replaces the underlying buffer,
 * so a consumer that holds a device address or a handle can tell it went stale.
 */
struct SharedBufferInfo {
    GpuBufferBinding::ElementType element_type {};
    size_t element_count { 0 };
    size_t byte_size { 0 };
    uint64_t generation { 0 };
};

/**
 * @class SharedSlot
 * @brief A shared buffer of a context, held so that another can read it.
 *
 * Taken with shared_slot and handed to import_shared. It follows the owner when
 * the owner replaces the buffer, and keeps the memory alive when the owner is
 * destroyed. Nothing about the owner has to stay valid for it.
 */
class MAYAFLUX_API SharedSlot {
public:
    SharedSlot() = default;

    /** @brief True when there is a buffer to read. */
    [[nodiscard]] explicit operator bool() const noexcept;

    /** @brief What the buffer declares now, or nothing when there is none. */
    [[nodiscard]] std::optional<SharedBufferInfo> info() const;

    /** @brief Device address of the buffer now, or zero. It changes when the owner replaces the buffer. */
    [[nodiscard]] uint64_t address() const;

    /** @brief A hold on the current memory, for a reader of the address. See GpuResourceManager::shared_hold. */
    [[nodiscard]] std::shared_ptr<const void> hold() const;

    /**
     * @brief Reads the current memory into host memory, as download_shared does.
     *
     * Each call waits for what was recorded into the buffer. The reader holds the memory, and
     * keeps reading it when the owner later replaces the buffer.
     *
     * @param byte_offset Where in the buffer the read starts.
     * @return Empty when there is no buffer. The reader answers false for more bytes than the buffer
     *         holds past the offset.
     */
    [[nodiscard]] std::function<bool(std::span<std::byte>)> reader(size_t byte_offset = 0) const;

    /**
     * @brief As above, waiting for one piece of work alone and not for everything recorded.
     *
     * Such a reader may be called from any thread.
     * @param byte_offset Where in the buffer the read starts.
     * @param after What wrote the values. The reader answers false when it failed.
     */
    [[nodiscard]] std::function<bool(std::span<std::byte>)> reader(size_t byte_offset, std::shared_ptr<Kakshya::DeviceWork> after) const;

private:
    friend class GpuResourceManager;

    explicit SharedSlot(std::shared_ptr<SharedCell> cell);

    std::shared_ptr<SharedCell> m_cell;
};

/**
 * @class GpuDispatchRecorder
 * @brief Shared command buffer for GPU dispatch work.
 *
 * Several GpuResourceManagers can append to one recorder when their compute
 * isolation setting agrees. Submission happens at a readback, an owner-defined
 * handoff, or an explicit submit(). Pending releases remain alive through it.
 *
 * Work is appended in two ways. command() is one command buffer that several
 * contexts take turns with, on one thread at a time. A Piece is recorded by one
 * owner alone and pushed when it is whole, from any thread, and any thread may
 * wait for it. Both run in the order they were recorded and pushed, and go to
 * the device together.
 */
class MAYAFLUX_API GpuDispatchRecorder {
public:
    /**
     * @class Piece
     * @brief Work recorded apart from everything else, and what follows it once it is pushed.
     *
     * One thread records into it and pushes it once. It is not recorded into after
     * that. One that is never pushed never runs.
     *
     * @code{.cpp}
     * auto piece = recorder->begin_piece();
     * record_into(piece->command());
     * recorder->push(piece);
     *
     * if (recorder->wait(*piece)) {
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
        [[nodiscard]] Portal::Graphics::CommandBufferID command();

        /** @brief Run release once the piece has completed, or once it is dropped without being pushed. */
        void release_after(std::function<void()> release);

        /** @brief True once the piece is on the queue. */
        [[nodiscard]] bool is_submitted() const noexcept;

        /** @brief True when its submission failed, so what it would have written was not. */
        [[nodiscard]] bool has_failed() const noexcept;

    private:
        friend class GpuDispatchRecorder;

        void settle(uint64_t state) noexcept;
        [[nodiscard]] uint64_t settled() const noexcept;

        bool m_compute_isolated;
        Portal::Graphics::CommandBufferID m_cmd { Portal::Graphics::INVALID_COMMAND_BUFFER };
        std::vector<std::function<void()>> m_releases;
        const GpuDispatchRecorder* m_recorder { nullptr };
        std::atomic<uint64_t> m_state { 0 };
    };

    /**
     * @param compute_isolated True for work confined to this compute workflow;
     *        false for resources shared with graphics. Isolated work uses the
     *        graphics queue when no distinct compute queue is available.
     */
    explicit GpuDispatchRecorder(bool compute_isolated = true);
    ~GpuDispatchRecorder();

    GpuDispatchRecorder(const GpuDispatchRecorder&) = delete;
    GpuDispatchRecorder& operator=(const GpuDispatchRecorder&) = delete;
    GpuDispatchRecorder(GpuDispatchRecorder&&) = delete;
    GpuDispatchRecorder& operator=(GpuDispatchRecorder&&) = delete;

    /**
     * @brief The command buffer to record into, begun on first use.
     *
     * It closes when a piece is pushed and at submit(), and the next call begins
     * another. While it is open, push and submit from the thread that records into it.
     */
    [[nodiscard]] Portal::Graphics::CommandBufferID command();

    /** @brief A piece for this recorder, with its compute isolation setting. From any thread. */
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
     * ShaderFoundry::set_host_consumed.
     */
    void set_host_consumed() { m_host_consumed = true; }

    /**
     * @brief Run release once everything recorded so far has completed.
     *
     * Held until the next submit while the recorder is open; otherwise handed
     * to ShaderFoundry::release_after_submit at once. From any thread.
     */
    void release_after(std::function<void()> release);

    /**
     * @brief Submit what has been recorded, without waiting.
     *
     * Ends the recording with a barrier that orders later commands and host
     * reads behind its writes. Does nothing when nothing is recorded.
     *
     * @return The fence of the most recent submission, owned by the
     *         recorder: poll it with is_complete(), never release it.
     *         INVALID_FENCE when nothing is outstanding.
     */
    Portal::Graphics::FenceID submit();

    /**
     * @brief True once the submission behind fence has completed.
     *
     * Every submission goes to the selected queue in order and ends with the
     * closing barrier, so the latest one completes after all earlier ones.
     * Only the latest fence is kept; an earlier fence counts as complete once
     * the latest has signaled.
     */
    [[nodiscard]] bool is_complete(Portal::Graphics::FenceID fence);

    /**
     * @brief Submit what has been recorded and wait until every submission of
     *        this recorder has completed.
     */
    void wait();

    /**
     * @brief Record the barrier every submission of Yantra dispatch work ends with.
     *
     * Orders every later command, and host reads after completion, behind the
     * compute and transfer writes recorded so far.
     */
    static void record_closing_barrier(Portal::Graphics::CommandBufferID cmd_id);

private:
    [[nodiscard]] bool has_open_command() const { return m_cmd.load(std::memory_order_acquire) != Portal::Graphics::INVALID_COMMAND_BUFFER; }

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
    std::atomic<Portal::Graphics::CommandBufferID> m_cmd { Portal::Graphics::INVALID_COMMAND_BUFFER };
    std::atomic<Portal::Graphics::FenceID> m_last { Portal::Graphics::INVALID_FENCE };
    /** Point of the latest submission. It only rises, and is set before the fence. */
    std::atomic<uint64_t> m_point { 0 };
    Memory::Intake<std::function<void()>> m_releases;
    Memory::Intake<std::shared_ptr<Piece>> m_pieces;
};

/**
 * @class GpuResourceManager
 * @brief Encapsulates all Vulkan resource lifecycle behind Portal facades.
 *
 * Manages a keyed set of pipelines, each with its own storage buffers,
 * pipeline, shader, and descriptor sets. There is no distinct single-
 * pipeline mode: a caller using exactly one shader simply uses one key
 * throughout. PIMPL hides vk:: types from the header entirely.
 */
class MAYAFLUX_API GpuResourceManager {
public:
    /**
     * @param compute_isolated True when GPU resources stay within this compute
     *        workflow. False when work shares GPU resources with graphics.
     */
    explicit GpuResourceManager(bool compute_isolated = true);
    ~GpuResourceManager();

    GpuResourceManager(const GpuResourceManager&) = delete;
    GpuResourceManager& operator=(const GpuResourceManager&) = delete;
    GpuResourceManager(GpuResourceManager&&) = delete;
    GpuResourceManager& operator=(GpuResourceManager&&) = delete;

    /**
     * @brief Create (or confirm existing) pipeline for the given key.
     *
     * Create-if-absent: if a unit already exists and is ready for this
     * key, returns true immediately without recreating anything. Call
     * release(key) first to force recreation with a different config.
     */
    bool initialise(const std::string& key,
        const GpuComputeConfig& config,
        const std::vector<GpuBufferBinding>& bindings);

    void ensure_buffer(const std::string& key, size_t index, size_t required_bytes,
        Portal::Graphics::BufferUsageHint usage_hint = Portal::Graphics::BufferUsageHint::COMPUTE_STORAGE);
    void upload(const std::string& key, size_t index, const float* data, size_t byte_size);
    void upload_raw(const std::string& key, size_t index, const uint8_t* data, size_t byte_size);
    void download(const std::string& key, size_t index, float* dest, size_t byte_size);

    /**
     * @brief Bind every non-image buffer binding of a unit.
     *
     * An entry resolves to the shared buffer at its (set, binding) when one
     * exists, otherwise to the unit's own buffer at that binding. Set 0
     * bindings become push descriptor writes, recorded into each command
     * buffer that dispatches the unit. Bindings in other sets are written into
     * the unit's allocated sets in one vkUpdateDescriptorSets call, and only
     * when the bound buffer or its size changed since the last write. Image
     * entries are skipped; they go through bind_images_batch.
     */
    void bind_descriptors_batch(const std::string& key, const std::vector<GpuBufferBinding>& bindings);

    /**
     * @brief The unit's current set 0 push descriptor writes.
     *
     * Copied into each stage of a dependency sequence at staging time, so
     * stages of the same unit that bind different resources keep their own.
     * Empty when the unit has no set 0.
     */
    [[nodiscard]] const std::vector<Portal::Graphics::PushDescriptorWrite>& push_writes(const std::string& key);

    void ensure_shared_buffer(uint32_t set, size_t binding_index, size_t element_count,
        GpuBufferBinding::ElementType element_type,
        Portal::Graphics::BufferUsageHint usage_hint = Portal::Graphics::BufferUsageHint::COMPUTE_STORAGE);

    /**
     * @brief ensure_shared_buffer for a buffer whose present contents somebody still holds.
     *
     * The holders keep the memory as it is. The slot takes memory that an earlier
     * call set aside and nobody holds any more, or new memory, so a buffer that is
     * renewed again and again settles on a few allocations. The generation rises.
     */
    void renew_shared_buffer(uint32_t set, size_t binding_index, size_t element_count,
        GpuBufferBinding::ElementType element_type,
        Portal::Graphics::BufferUsageHint usage_hint = Portal::Graphics::BufferUsageHint::COMPUTE_STORAGE);

    /**
     * @brief Non-owning view of the shared buffer at (set, binding_index).
     *
     * The manager keeps ownership. A null handle is returned when no such
     * buffer exists, and the view is invalidated if ensure_shared_buffer later
     * grows the slot.
     */
    [[nodiscard]] Portal::Graphics::GpuBufferHandle shared_buffer_handle(uint32_t set, size_t binding_index) const;

    /**
     * @brief Device address of the shared buffer at (set, binding_index), or
     *        zero when no such buffer exists.
     *
     * Valid until ensure_shared_buffer grows the slot, so read it when the
     * dispatch is staged.
     */
    [[nodiscard]] uint64_t shared_buffer_address(uint32_t set, size_t binding_index) const;

    /**
     * @brief What the shared buffer at (set, binding_index) declares, or nothing when absent.
     */
    [[nodiscard]] std::optional<SharedBufferInfo> shared_buffer_info(uint32_t set, size_t binding_index) const;

    /**
     * @brief A hold on the shared buffer at (set, binding_index), or null when absent.
     *
     * While the hold lives the memory is not freed, whether the owner replaces
     * the buffer or is destroyed. After the last hold goes, it is freed once
     * the work recorded with it has completed. A reader that uses the device
     * address outside this manager, such as a draw, keeps the hold for as long
     * as it reads.
     */
    [[nodiscard]] std::shared_ptr<const void> shared_hold(uint32_t set, size_t binding_index) const;

    /**
     * @brief Make the shared buffer of another manager readable at a binding of this one.
     *
     * The binding then resolves to the source buffer for every unit of this
     * manager, exactly as it resolves to an own shared buffer. The import is
     * live: when the owner replaces the buffer, the next bind here follows to
     * the new one, and the old one stays alive until work recorded with it has
     * completed. Both managers must append to the same recording, which orders
     * their dispatches and gives the barrier between them.
     *
     * Reading only is by discipline, not enforcement. Growing an imported
     * buffer is refused: only the owner allocates it.
     *
     * @param set Set of the binding to resolve here.
     * @param binding_index Binding to resolve here.
     * @param source Manager that owns the buffer.
     * @param source_set Set of the source buffer.
     * @param source_binding_index Binding of the source buffer.
     * @param element_type Element type this side expects. Its width must equal the width the owner declared.
     * @throws std::invalid_argument when there is no source buffer, the recordings differ, the widths differ,
     *         or the binding already holds a different buffer.
     */
    void import_shared(uint32_t set, size_t binding_index, const GpuResourceManager& source,
        uint32_t source_set, size_t source_binding_index, GpuBufferBinding::ElementType element_type);

    /**
     * @brief As above, from a slot. The manager the buffer came from need not exist any more.
     * @throws std::invalid_argument when the slot is empty, the recordings differ, the widths differ,
     *         or the binding already holds a different buffer.
     */
    void import_shared(uint32_t set, size_t binding_index, const SharedSlot& source,
        GpuBufferBinding::ElementType element_type);

    /** @brief The shared buffer at (set, binding_index) as a slot, empty when absent. */
    [[nodiscard]] SharedSlot shared_slot(uint32_t set, size_t binding_index) const;

    void download_shared(uint32_t set, size_t binding_index, void* dest, size_t byte_size);
    void upload_shared_raw(uint32_t set, size_t binding_index, const uint8_t* data, size_t byte_size);

    /**
     * @brief Fill the whole shared buffer at (set, binding_index) with one
     *        32-bit value.
     *
     * Recorded as vkCmdFillBuffer when a recording is attached, so a reset
     * runs in order with the dispatches around it; written from the host
     * otherwise.
     */
    void fill_shared(uint32_t set, size_t binding_index, uint32_t value);

    /**
     * @brief Append this manager's work to a recording with the same compute
     *        isolation setting, or pass null to submit again.
     *
     * Given once, by whoever owns the recording, before the first dispatch.
     * While attached:
     * - dispatch_async, record_stage and the batched dispatches append to the
     *   recording and return INVALID_FENCE where a fence is returned;
     * - dispatch appends, then submits and waits;
     * - uploads and fills are recorded in order with the dispatches;
     * - downloads submit and wait for the recording before reading;
     * - image transitions are recorded into it;
     * - retired buffers and pipelines are freed only after the recording's
     *   next submission completes.
     */
    void set_recording(std::shared_ptr<GpuDispatchRecorder> recording);

    /**
     * @brief Record into a piece, until it is called with null, and no longer into the recording itself.
     *
     * Uploads, fills, dispatches and transitions go to the piece, and what they
     * replace is freed after it. Nothing is submitted or waited for meanwhile. The
     * caller pushes the piece. For contexts whose kernels reach their buffers by
     * device address or through set 0.
     */
    void record_into(std::shared_ptr<GpuDispatchRecorder::Piece> piece) { m_piece = std::move(piece); }

    /**
     * @brief Submit the recording and give the shared buffer at (set, binding_index) to another one.
     *
     * Where import_shared joins contexts of one recording, this crosses from one
     * recording to another, on whichever queues the two use. The other
     * recording's next submission waits for this one on the GPU, owns the buffer
     * from then on and reads it by its device address. The host waits for
     * nothing. This context may write the buffer again once the other has
     * finished with it, and then finds its old contents undefined.
     *
     * Only compute shader writes and compute shader reads are synchronized. A
     * buffer last written by a host upload or a fill, or read by another stage
     * such as a vertex shader, is not covered.
     *
     * @param set Descriptor set of the buffer.
     * @param binding_index Binding of the buffer.
     * @param next The recording that reads it.
     * @throws std::logic_error When this manager has no recording.
     * @throws std::out_of_range When there is no such buffer.
     */
    void hand_over_shared(uint32_t set, size_t binding_index, GpuDispatchRecorder& next);

    [[nodiscard]] bool has_recording() const { return m_recording != nullptr; }

    /**
     * @brief True when the unit's shader statically uses (set, binding).
     *
     * Reflection-based: a binding declared on the unit but never read by its
     * shader returns false.
     */
    [[nodiscard]] bool uses_binding(const std::string& key, uint32_t set, uint32_t binding) const;

    /**
     * @brief The descriptor type the unit's shader declares at (set, binding).
     *
     * Reflection-based, like uses_binding. Empty when the unit does not exist
     * or its shader does not use the binding. A context's declared image
     * access can differ from this; the shader's declaration is what the
     * driver reads the descriptor as.
     */
    [[nodiscard]] std::optional<vk::DescriptorType> reflected_descriptor_type(
        const std::string& key, uint32_t set, uint32_t binding) const;

    /**
     * @brief True when the unit's layout holds (set, binding).
     *
     * Set 0 is the push set and holds every binding declared on the unit. A
     * later set holds only the bindings the shader uses, so a shader that
     * reads its buffers through device addresses, or uses none outside set 0,
     * has a layout of the push set alone. True as well for a key with no unit
     * yet, since nothing has been dropped.
     */
    [[nodiscard]] bool holds_binding(const std::string& key, uint32_t set, uint32_t binding) const;

    /**
     * @brief Record one dispatch of a unit with its current bindings, push
     *        constants and optional indirect counts.
     *
     * Appended to the attached recording; without one, submitted and awaited
     * on its own.
     */
    void record_stage(const std::string& key,
        const std::array<uint32_t, 3>& groups,
        const std::vector<uint8_t>& push_constants,
        const Portal::Graphics::IndirectDispatch& indirect = {});

    /**
     * @brief One image slot for bind_images_batch: a storage image entry
     *        leaves sampler null.
     */
    struct ImageBind {
        size_t index;
        std::shared_ptr<Core::VKImage> image;
        vk::Sampler sampler;
        GpuBufferBinding spec;
    };

    /**
     * @brief Bind every image of a unit, routed by spec.element_type.
     *
     * Storage images bind in General layout, sampled images in
     * ShaderReadOnlyOptimal with entry.sampler. Set 0 images become push
     * descriptor writes; images in other sets are written in one
     * vkUpdateDescriptorSets call. Each image is also kept in the unit's
     * image_slots.
     */
    void bind_images_batch(const std::string& key, const std::vector<ImageBind>& images);

    /**
     * @brief Transition a VKImage to a new layout, ordered before the next dispatch.
     *
     * Recorded into the attached recording, covering every mip level and
     * layer, so it runs after the recorded work that wrote the image; queued
     * as deferred work through TextureLoom otherwise.
     *
     * Not tied to any pipeline unit; operates on the image directly.
     * @param image      Image to transition.
     * @param new_layout Target layout.
     */
    void transition_image(const std::shared_ptr<Core::VKImage>& image,
        vk::ImageLayout new_layout);

    /**
     * @brief Record one dispatch, submit it and wait.
     *
     * Every submission from this class ends with a barrier that orders later
     * commands and host reads after completion behind its compute writes.
     */
    void dispatch(const std::string& key,
        const std::array<uint32_t, 3>& groups,
        const uint8_t* push_constant_data,
        size_t push_constant_size);

    /**
     * @brief Record ChainedParams::pass_count dispatches in batches, with a
     *        barrier after every pass, waiting for each batch.
     */
    void dispatch_batched(const std::string& key,
        const std::array<uint32_t, 3>& groups,
        size_t push_constant_size,
        const ExecutionContext& ctx);

    /**
     * @brief dispatch_batched with counts read from the shared buffer at
     *        (indirect_set, indirect_binding), seeded with groups.
     */
    void dispatch_batched_indirect(const std::string& key,
        uint32_t indirect_set, size_t indirect_binding,
        const std::array<uint32_t, 3>& groups,
        size_t push_constant_size,
        const ExecutionContext& ctx);

    /**
     * @brief Submit a compute dispatch without blocking.
     *
     * Records the same command sequence as dispatch() but submits via
     * ShaderFoundry::submit_async instead of submit_and_wait. Returns a
     * FenceID immediately. Readback must be deferred until
     * ShaderFoundry::is_fence_signaled returns true for the returned ID.
     *
     * @param key                Pipeline unit to dispatch.
     * @param groups             Workgroup counts {x, y, z}.
     * @param push_constant_data Pointer to push constant bytes, or nullptr.
     * @param push_constant_size Byte count of push constant data.
     * @return FenceID to poll with ShaderFoundry::is_fence_signaled.
     *         Returns INVALID_FENCE if not ready or submission fails.
     */
    [[nodiscard]] Portal::Graphics::FenceID dispatch_async(const std::string& key,
        const std::array<uint32_t, 3>& groups,
        const uint8_t* push_constant_data,
        size_t push_constant_size);


    /**
     * @brief Destroy the pipeline, shader, descriptor sets, and buffers
     *        for a single key, without affecting any other key.
     *
     * The pipeline and buffers are released once work submitted so far has
     * completed.
     */
    void release(const std::string& key);

    /**
     * @brief Wait for submitted work, then destroy every key and shared buffer.
     *        Called from the destructor.
     */
    void cleanup();

    [[nodiscard]] bool is_ready(const std::string& key) const;

    /**
     * @brief Begin Yantra dispatch work on the selected queue.
     *
     * Isolated work uses a distinct compute queue when available. Shared work
     * and devices without a distinct compute queue use the graphics queue.
     */
    [[nodiscard]] static Portal::Graphics::CommandBufferID begin_dispatch_commands(bool compute_isolated);
    [[nodiscard]] size_t buffer_allocated_bytes(const std::string& key, size_t index) const;

private:
    struct PipelineUnit {
        Portal::Graphics::ShaderID shader_id { Portal::Graphics::INVALID_SHADER };
        Portal::Graphics::ComputePipelineID pipeline_id { Portal::Graphics::INVALID_COMPUTE_PIPELINE };
        std::vector<Portal::Graphics::DescriptorSetID> descriptor_set_ids;

        std::unique_ptr<GpuResourceManagerImpl> impl;

        struct BufferSlot {
            size_t allocated_bytes {};
        };
        std::vector<BufferSlot> buffer_slots;
        std::vector<std::shared_ptr<Core::VKImage>> image_slots;
        std::vector<std::pair<uint32_t, uint32_t>> active_bindings;
        std::vector<std::pair<std::pair<uint32_t, uint32_t>, vk::DescriptorType>> reflected_types;

        bool ready {};
    };

    /**
     * @brief The attached recording's command buffer, or a new one when none
     *        is attached.
     */
    [[nodiscard]] Portal::Graphics::CommandBufferID open_commands();

    /**
     * @brief Record one dispatch of unit with its push descriptor writes and
     *        the barrier that follows every dispatch.
     */
    static void record_unit(Portal::Graphics::CommandBufferID cmd_id, const PipelineUnit& unit,
        const std::array<uint32_t, 3>& groups,
        const uint8_t* push_constant_data,
        size_t push_constant_size,
        const Portal::Graphics::IndirectDispatch& indirect = {});

    /**
     * @brief Submit cmd_id and wait: the attached recording, or the command
     *        buffer itself ended with the closing barrier.
     */
    void finish_commands(Portal::Graphics::CommandBufferID cmd_id);

    bool m_compute_isolated;
    std::shared_ptr<GpuDispatchRecorder> m_recording;
    std::shared_ptr<GpuDispatchRecorder::Piece> m_piece;

    struct SharedBuffers;
    std::unique_ptr<SharedBuffers> m_shared;
    std::shared_ptr<SharedOwnerToken> m_owner;

    [[nodiscard]] std::shared_ptr<SharedAllocation> shared_allocation(uint32_t set, size_t binding_index) const;
    [[nodiscard]] std::shared_ptr<SharedAllocation> require_shared_allocation(uint32_t set, size_t binding_index) const;

    [[nodiscard]] PipelineUnit& unit_for(const std::string& key);
    [[nodiscard]] const PipelineUnit* find_unit(const std::string& key) const;

    std::unordered_map<std::string, std::unique_ptr<PipelineUnit>> m_units;
}; // class GpuResourceManager

} // namespace MayaFlux::Yantra
