#pragma once

#include "ShaderUtils.hpp"
#include "SlotMachine.hpp"

#include "ShaderSpec.hpp"
#include "FragmentRewrite.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKTimeline.hpp"
#include "MayaFlux/Transitive/Memory/FlatMap.hpp"
#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"
#include "MayaFlux/Transitive/Memory/SweepList.hpp"

namespace MayaFlux::Core {
class VulkanBackend;
class VKShaderModule;
class VKComputePipeline;
class VKDescriptorManager;
class VKImage;
}

namespace MayaFlux::Portal::Graphics {

class ComputePress;
class RenderFlow;

/**
 * @struct DescriptorBufferWrite
 * @brief One descriptor set slot to update, for ShaderFoundry::update_descriptor_buffers.
 *
 * Same fields as update_descriptor_buffer's parameter list, collected so
 * several slots, across one or more descriptor sets, can be written with a
 * single vkUpdateDescriptorSets call instead of one call per slot.
 */
struct DescriptorBufferWrite {
    DescriptorSetID descriptor_set_id;
    uint32_t binding;
    vk::DescriptorType type;
    vk::Buffer buffer;
    size_t offset;
    size_t size;
};

/**
 * @struct DescriptorImageWrite
 * @brief One descriptor set slot to update, for ShaderFoundry::update_descriptor_images.
 *
 * Covers both update_descriptor_image (combined image sampler) and
 * update_descriptor_storage_image (storage image) shapes; sampler is
 * ignored for a storage image write. Collected the same way as
 * DescriptorBufferWrite, so several image slots can be written with a
 * single vkUpdateDescriptorSets call instead of one call per slot.
 */
struct DescriptorImageWrite {
    DescriptorSetID descriptor_set_id;
    uint32_t binding;
    vk::DescriptorType type;
    vk::ImageView image_view;
    vk::Sampler sampler;
    vk::ImageLayout layout;
};

namespace detail {
    /**
     * @brief Emit complete SPIR-V assembly text for a generated compute kernel.
     * @param spec ShaderSpec produced by ShaderSpec::Assemble::build().
     * @return SPIR-V assembly string suitable for spvTextToBinary.
     */
    MAYAFLUX_API std::string emit_spirv_asm(const ShaderSpec& spec);

    /**
     * Emit a complete GLSL compute shader from spec metadata and a KernelSource body.
     *
     * Binding names are used directly as GLSL identifiers. The body text from
     * KernelSource::parse() is injected verbatim inside main() after uint i and
     * optional ivec2 coord are declared. Push constant fields are accessible as
     * pc.<name>. SSBO arrays are accessible as <name>[i].
     */
    MAYAFLUX_API std::string emit_glsl_kernel(const ShaderSpec& spec);

    /**
     * @brief Name the first binding or push constant field with a 64-bit float format.
     * @param spec ShaderSpec to check.
     * @return Empty when no field uses FLOAT64, VEC2_F64, VEC3_F64 or VEC4_F64,
     *         otherwise a message naming the field.
     *
     * The library's own generated kernels are word-pair only and refuse these
     * formats. A user kernel supplied through MF_KERNEL may use them when the
     * selected device reports shaderFloat64.
     */
    MAYAFLUX_API std::string double_field_reason(const ShaderSpec& spec);
}

/**
 * @class ShaderFoundry
 * @brief Portal-level shader compilation and caching
 *
 * ShaderFoundry is a thin glue layer that:
 * - Wraps Core::VKShaderModule for convenient shader creation
 * - Provides caching to avoid redundant compilation
 * - Supports hot-reload workflows (watch files, recompile)
 * - Returns VKShaderModule directly for use in pipelines
 *
 * Design Philosophy:
 * - Manages compilation, NOT execution (that's Pipeline/Compute)
 * - Returns VKShaderModule directly (no wrapping)
 * - Simple, focused API aligned with VKShaderModule capabilities
 * - Integrates with existing Core shader infrastructure
 *
 * Consumers:
 * - VKBufferProcessor subclasses (compute shaders)
 * - Future Yantra::ComputePipeline (compute shaders)
 * - Future Yantra::RenderPipeline (graphics shaders)
 * - Future DataProcessors (image processing shaders)
 *
 * Usage:
 *   auto& compiler = Portal::Graphics::ShaderFoundry::instance();
 *
 *   // Compile from file
 *   auto shader = compiler.compile_from_file("shaders/my_kernel.comp");
 *
 *   // Compile from string
 *   auto shader = compiler.compile_from_source(glsl_code, ShaderStage::COMPUTE);
 *
 *   // Use in pipeline
 *   my_buffer_processor->set_shader(shader);
 *   my_compute_pipeline->set_shader(shader);
 *
 * Threads:
 * Loading and destroying shaders, allocating and writing descriptor sets, and
 * recording, submitting and releasing command buffers may happen on any number
 * of threads at once, without locks. Each command buffer is recorded by one
 * thread at a time. initialize(), stop(), shutdown() and the configuration
 * setters need every other call to have finished.
 */
class MAYAFLUX_API ShaderFoundry {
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

private:
    struct DescriptorSetState {
        vk::DescriptorSet descriptor_set;
    };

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

    struct ShaderState {
        std::shared_ptr<Core::VKShaderModule> module;
        std::string filepath;
        ShaderStage stage;
        std::string entry_point;
        uint32_t holders { 1 };
    };

public:
    static ShaderFoundry& instance();

    ShaderFoundry(const ShaderFoundry&) = delete;
    ShaderFoundry& operator=(const ShaderFoundry&) = delete;
    ShaderFoundry(ShaderFoundry&&) noexcept = delete;
    ShaderFoundry& operator=(ShaderFoundry&&) noexcept = delete;

    /**
     * @brief Initialize shader compiler
     * @param backend Shared pointer to VulkanBackend
     * @param config Compiler configuration
     * @return True if initialization succeeded
     *
     * Must be called before compiling any shaders.
     */
    bool initialize(
        const std::shared_ptr<Core::VulkanBackend>& backend,
        const ShaderCompilerConfig& config = {});

    /**
     * @brief Stop active command recording and free command buffers
     *
     * Frees all command buffers back to pool and destroys query pools.
     * Call this BEFORE destroying pipelines/resources that command buffers reference.
     * Does NOT destroy the command pool itself - that happens in shutdown().
     */
    void stop();

    /**
     * @brief Shutdown and cleanup all ShaderFoundry resources
     *
     * Destroys sync objects, descriptor resources, and shader modules.
     * Must be called AFTER stop() and AFTER pipeline consumers (RenderFlow/ComputePress) shutdown.
     */
    void shutdown();

    /**
     * @brief Check if compiler is initialized
     */
    [[nodiscard]] bool is_initialized() const { return m_backend != nullptr; }

    //==========================================================================
    // Shader Compilation - Primary API
    //==========================================================================

    /**
     * @brief Universal shader loader - auto-detects source type
     * @param content File path, GLSL source string, or SPIR-V path
     * @param stage Optional stage override (auto-detected if omitted)
     * @param entry_point Entry point function name (default: "main")
     * @return ShaderID, or INVALID_SHADER on failure
     *
     * Supports:
     * - GLSL files: .comp, .vert, .frag, .geom, .tesc, .tese
     * - SPIR-V files: .spv
     *
     * Stage auto-detection:
     *   .comp → COMPUTE
     *   .vert → VERTEX
     *   .frag → FRAGMENT
     *   .geom → GEOMETRY
     *   .tesc → TESS_CONTROL
     *   .tese → TESS_EVALUATION
     *   .mesh → MESH
     *   .task → TASK
     *
     * Examples:
     *   load_shader("shaders/kernel.comp");              // File
     *   load_shader("shaders/kernel.spv", COMPUTE);      // SPIR-V
     *   load_shader("#version 460\nvoid main(){}", COMPUTE); // Source
     *
     * A single line ending in .spv or a stage extension is a file name, never
     * source. If no such file is found the directories searched are logged.
     */
    ShaderID load_shader(
        const std::string& content,
        std::optional<ShaderStage> stage = std::nullopt,
        const std::string& entry_point = "main");

    /**
     * @brief Load shader from explicit ShaderSource descriptor
     * @param source Complete shader source specification
     * @return ShaderID, or INVALID_SHADER on failure
     */
    ShaderID load_shader(const ShaderSource& source);

    /**
     * @brief Compile and cache a compute shader from a declarative ShaderSpec.
     *
     * Emits SPIR-V assembly text from the spec via detail::emit_spirv_asm(),
     * assembles it via VKShaderModule::create_from_spirv_asm() using
     * SPIRV-Tools, and caches the result by content hash. No shaderc or
     * GLSL toolchain is involved.
     *
     * Subsequent calls with a spec that produces identical assembly are cache
     * hits and return the existing ShaderID at no cost.
     *
     * The emitted shader is always a compute stage. Entry point is "main".
     * Binding 0 at set 0 is never emitted; it is engine-reserved.
     *
     * @param spec ShaderSpec produced by ShaderSpec::Assemble::build().
     * @return ShaderID on success, INVALID_SHADER on compilation failure.
     */
    ShaderID load_shader(const ShaderSpec& spec);

    /**
     * @brief Load the shader that runs a loaded fragment shader and then applies a pass.
     *
     * Cached per source, pass and binding, and held like any loaded shader.
     *
     * @param source        A loaded fragment shader.
     * @param pass          What to add, as rewrite_fragment() describes.
     * @param depth_binding Binding in set 0 that the depth passes read.
     * @return INVALID_SHADER when the source cannot take the pass.
     */
    ShaderID load_fragment_pass(ShaderID source, FragmentPass pass, uint32_t depth_binding);

    /**
     * @brief Hot-reload shader (returns new ID)
     */
    ShaderID reload_shader(const std::string& filepath);

    /**
     * @brief Take another hold on a shader, for a user given its id rather
     *        than loading it. Each hold is released by destroy_shader().
     */
    void retain_shader(ShaderID shader_id);

    /**
     * @brief Release one hold on a shader, destroying it with the last.
     *
     * Every load_shader() that returns an id, cached or new, is one hold.
     */
    void destroy_shader(ShaderID shader_id);

    /**
     * @brief Compile shader from ShaderSource descriptor
     * @param shader_source Shader descriptor (path or source + type + stage)
     * @return Compiled shader module, or nullptr on failure
     *
     * Unified interface that dispatches to appropriate compile method.
     * Useful for abstracted shader loading pipelines.
     */
    std::shared_ptr<Core::VKShaderModule> compile(const ShaderSource& shader_source);

    //==========================================================================
    // Shader Introspection
    //==========================================================================

    /**
     * @brief Get reflection info for compiled shader
     * @param shader_id ID of compiled shader
     * @return Reflection information
     *
     * Extracted during compilation if enabled in config.
     * Includes descriptor bindings, push constant ranges, workgroup size, etc.
     */
    ShaderReflectionInfo get_shader_reflection(ShaderID shader_id);

    /**
     * @brief Get the descriptor bindings a shader's entry point statically uses
     * @param shader_id ID of compiled shader
     * @return Used bindings only, excluding declared but unused resources
     */
    std::vector<DescriptorBindingInfo> get_active_descriptor_bindings(ShaderID shader_id);

    /**
     * @brief Get shader stage for compiled shader
     * @param shader_id ID of compiled shader
     * @return Shader stage (COMPUTE, VERTEX, FRAGMENT, etc.)
     */
    ShaderStage get_shader_stage(ShaderID shader_id);

    /**
     * @brief Get entry point name for compiled shader
     * @param shader_id ID of compiled shader
     * @return Entry point function name
     */
    std::string get_shader_entry_point(ShaderID shader_id);

    //==========================================================================
    // Hot-Reload Support
    //==========================================================================

    /**
     * @brief Invalidate cache for specific shader
     * @param cache_key File path or cache key
     *
     * Forces next compilation to recompile from source.
     * Useful for hot-reload workflows.
     */
    void invalidate_cache(const std::string& cache_key);

    /**
     * @brief Invalidate entire shader cache
     *
     * Forces all subsequent compilations to recompile.
     * Does NOT destroy existing shader modules (they remain valid).
     */
    void clear_cache();

    /**
     * @brief Hot-reload a shader from file
     * @param filepath Path to shader file
     * @return Recompiled shader module, or nullptr on failure
     *
     * Convenience method: invalidate_cache() + compile_from_file().
     * Returns new shader module; consumers must update references.
     */
    std::shared_ptr<Core::VKShaderModule> hot_reload(const std::string& filepath);

    //==========================================================================
    // Configuration
    //==========================================================================

    /**
     * @brief Update compiler configuration
     * @param config New configuration
     *
     * Affects future compilations.
     * Does NOT recompile existing shaders.
     */
    void set_config(const ShaderCompilerConfig& config);

    /**
     * @brief Get current compiler configuration
     */
    [[nodiscard]] const ShaderCompilerConfig& get_config() const { return m_config; }

    /**
     * @brief Add include directory for shader compilation
     * @param directory Path to directory containing shader includes
     *
     * Used for #include resolution in GLSL files.
     */
    void add_include_directory(const std::string& directory);

    /**
     * @brief Add preprocessor define for shader compilation
     * @param name Macro name
     * @param value Macro value (optional)
     *
     * Example: define("DEBUG", "1") → #define DEBUG 1
     */
    void add_define(const std::string& name, const std::string& value = "");

    //==========================================================================
    // Introspection
    //==========================================================================

    /**
     * @brief Check if shader is cached
     * @param cache_key File path or cache key
     */
    [[nodiscard]] bool is_cached(const std::string& cache_key) const;

    /**
     * @brief Get all cached shader keys
     */
    [[nodiscard]] std::vector<std::string> get_cached_keys() const;

    /**
     * @brief Get number of cached shaders
     */
    [[nodiscard]] size_t get_cache_size() const;

    //==========================================================================
    // Descriptor Set Management - ShaderFoundry allocates and tracks
    //==========================================================================

    /**
     * @brief Allocate descriptor set for a pipeline
     * @param pipeline_id Which pipeline this is for
     * @param set_index Which descriptor set (0, 1, 2...)
     * @return Descriptor set ID
     */
    DescriptorSetID allocate_descriptor_set(vk::DescriptorSetLayout layout);

    /**
     * @brief Update descriptor set with buffer binding
     * @param descriptor_set_id ID of descriptor set to update
     * @param binding Binding index within the descriptor set
     * @param type Descriptor type (e.g., eStorageBuffer, eUniformBuffer)
     * @param buffer Vulkan buffer to bind
     * @param offset Offset within the buffer
     * @param size Size of the buffer region
     */
    void update_descriptor_buffer(
        DescriptorSetID descriptor_set_id,
        uint32_t binding,
        vk::DescriptorType type,
        vk::Buffer buffer,
        size_t offset,
        size_t size);

    /**
     * @brief Update several buffer descriptor slots in one Vulkan call.
     *
     * Equivalent to calling update_descriptor_buffer once per entry, except
     * every entry is submitted through a single vkUpdateDescriptorSets call
     * instead of one call per entry. Entries may target different descriptor
     * sets; order among them does not matter since each names a distinct
     * (descriptor set, binding). An entry naming an unknown descriptor_set_id
     * is skipped, matching update_descriptor_buffer's behaviour for the same
     * case. A call with an empty span does nothing.
     *
     * @param writes Slots to update.
     */
    void update_descriptor_buffers(std::span<const DescriptorBufferWrite> writes);

    /**
     * @brief Update descriptor set with image binding
     * @param descriptor_set_id ID of descriptor set to update
     * @param binding Binding index within the descriptor set
     * @param image_view Vulkan image view to bind
     * @param sampler Vulkan sampler to bind
     * @param layout Image layout (default: eShaderReadOnlyOptimal)
     * @param array_element Array index for array bindings (default: 0)
     */
    void update_descriptor_image(
        DescriptorSetID descriptor_set_id,
        uint32_t binding,
        vk::ImageView image_view,
        vk::Sampler sampler,
        vk::ImageLayout layout = vk::ImageLayout::eShaderReadOnlyOptimal,
        uint32_t array_element = 0);

    /**
     * @brief Update descriptor set with storage image binding
     * @param descriptor_set_id ID of descriptor set to update
     * @param binding Binding index within the descriptor set
     * @param image_view Vulkan image view to bind
     * @param layout Image layout (default: eGeneral)
     */
    void update_descriptor_storage_image(
        DescriptorSetID descriptor_set_id,
        uint32_t binding,
        vk::ImageView image_view,
        vk::ImageLayout layout = vk::ImageLayout::eGeneral);

    /**
     * @brief Update several image descriptor slots in one Vulkan call.
     *
     * Equivalent to calling update_descriptor_image or
     * update_descriptor_storage_image once per entry, except every entry is
     * submitted through a single vkUpdateDescriptorSets call. An entry
     * naming an unknown descriptor_set_id is skipped. A call with an empty
     * span does nothing.
     *
     * @param writes Slots to update.
     */
    void update_descriptor_images(std::span<const DescriptorImageWrite> writes);

    /**
     * @brief Get Vulkan descriptor set handle from DescriptorSetID
     * @param descriptor_set_id Descriptor set ID
     * @return Vulkan descriptor set handle
     */
    vk::DescriptorSet get_descriptor_set(DescriptorSetID descriptor_set_id);

    //==========================================================================
    // Command Recording - ShaderFoundry manages command buffers
    //==========================================================================

    /**
     * @brief Begin recording command buffer
     * @param type Command buffer type (GRAPHICS, COMPUTE, TRANSFER)
     * @return Command buffer ID
     */
    CommandBufferID begin_commands(CommandBufferType type);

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
     * @brief Set Vulkan queues for command submission
     */
    void set_graphics_queue(vk::Queue queue);

    /**
     * @brief Set Vulkan queues for command submission
     */
    void set_compute_queue(vk::Queue queue);

    /**
     * @brief Set Vulkan queues for command submission
     */
    void set_transfer_queue(vk::Queue queue);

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
    // Utilities
    //==========================================================================

    /**
     * @brief Convert Portal ShaderStage to Vulkan ShaderStageFlagBits
     */
    static vk::ShaderStageFlagBits to_vulkan_stage(ShaderStage stage);

    /**
     * @brief Auto-detect shader stage from file extension
     * @param filepath Path to shader file
     * @return Detected stage, or nullopt if unknown
     *
     * Delegates to VKShaderModule::detect_stage_from_extension().
     */
    static std::optional<ShaderStage> detect_stage_from_extension(const std::string& filepath);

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

    /** @brief Cache shared by graphics and compute pipeline creation. */
    [[nodiscard]] vk::PipelineCache get_pipeline_cache() const { return m_pipeline_cache; }

private:
    /**
     * @enum DetectedSourceType
     * @brief Internal enum for source type detection
     */
    enum class DetectedSourceType : uint8_t {
        FILE_GLSL,
        FILE_SPIRV,
        SOURCE_STRING,
        UNKNOWN
    };

    ShaderFoundry() = default;
    ~ShaderFoundry() { shutdown(); }

    std::shared_ptr<Core::VulkanBackend> m_backend;
    ShaderCompilerConfig m_config;
    vk::PipelineCache m_pipeline_cache {};
    std::filesystem::path m_pipeline_cache_path;

    void initialize_pipeline_cache();
    void save_pipeline_cache();

    /**
     * @struct ShaderRegistry
     * @brief Compiled modules, loaded shaders and the keys they were loaded by.
     *
     * One snapshot, so a lookup by key and the holder count it changes are
     * updated together.
     */
    struct ShaderRegistry {
        /** @brief Compiled modules by file path or source cache key. */
        Memory::FlatMap<std::string, std::shared_ptr<Core::VKShaderModule>, std::less<>> modules;
        /** @brief Loaded shaders by ID. */
        Memory::FlatMap<ShaderID, ShaderState> shaders;
        /** @brief Shader IDs by the key they were loaded by. */
        Memory::FlatMap<std::string, ShaderID, std::less<>> ids;
    };

    /**
     * Every map below is read without blocking and replaced whole on change, so
     * any thread may load shaders, allocate descriptor sets and record and
     * submit its own command buffers alongside the others. A command buffer's
     * state is shared, and only the thread recording it changes it.
     */
    Memory::SnapshotCell<ShaderRegistry> m_registry;

    std::shared_ptr<Core::VKDescriptorManager> m_global_descriptor_manager;
    Memory::SnapshotCell<Memory::FlatMap<DescriptorSetID, DescriptorSetState>> m_descriptor_sets;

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

    /**
     * @brief The ID of the shader loaded by @p key, with one more holder.
     * @return The ID, or INVALID_SHADER when no shader was loaded by @p key.
     */
    ShaderID retain_loaded(const std::string& key);

    /**
     * @brief Adds a loaded shader under @p key, or joins the one loaded meanwhile.
     *
     * When another thread loaded a shader by the same key first, that shader
     * gains a holder and its ID is returned, and @p state's module is dropped.
     */
    ShaderID add_loaded(const std::string& key, ShaderState state);

    /** @brief A compiled module cached under @p key, or null. */
    std::shared_ptr<Core::VKShaderModule> cached_module(const std::string& key) const;

    /**
     * @brief Caches @p module under @p key unless another was cached meanwhile.
     * @return The module cached under @p key.
     */
    std::shared_ptr<Core::VKShaderModule> cache_module(const std::string& key, std::shared_ptr<Core::VKShaderModule> module);

    /** @brief The state of a loaded shader, copied, or nothing when it is unknown. */
    std::optional<ShaderState> find_shader(ShaderID shader_id) const;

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

    std::atomic<uint64_t> m_next_shader_id { 1 };
    std::atomic<uint64_t> m_next_descriptor_set_id { 1 };
    std::atomic<uint64_t> m_next_command_id { 1 };
    std::atomic<uint64_t> m_next_fence_id { 1 };
    std::atomic<uint64_t> m_next_semaphore_id { 1 };

    DetectedSourceType detect_source_type(const std::string& content) const;
    std::optional<std::filesystem::path> resolve_shader_path(const std::string& filepath) const;
    std::string generate_source_cache_key(const std::string& source, ShaderStage stage) const;

    /**
     * @brief A new, empty module that cleans itself up when its last holder lets go.
     *
     * So a module a thread still holds, such as one being built into a
     * pipeline, survives another thread destroying the shader it belonged to.
     * shutdown() still cleans every registered module itself.
     */
    std::shared_ptr<Core::VKShaderModule> create_shader_module();

    TimestampResult resolve_timestamp(const CommandBufferState& state, const std::string& label, bool wait);

    void cleanup_sync_objects();
    void cleanup_descriptor_resources();
    void cleanup_shader_modules();

    //==========================================================================
    // INTERNAL Shader Compilation Methods
    //==========================================================================

    std::shared_ptr<Core::VKShaderModule> compile_from_file(
        const std::string& filepath,
        std::optional<ShaderStage> stage = std::nullopt,
        const std::string& entry_point = "main");

    std::shared_ptr<Core::VKShaderModule> compile_from_source(
        const std::string& source,
        ShaderStage stage,
        const std::string& entry_point = "main");

    std::shared_ptr<Core::VKShaderModule> compile_from_source_cached(
        const std::string& source,
        ShaderStage stage,
        const std::string& cache_key,
        const std::string& entry_point = "main");

    std::shared_ptr<Core::VKShaderModule> compile_from_spirv(
        const std::string& spirv_path,
        ShaderStage stage,
        const std::string& entry_point = "main");

    std::shared_ptr<Core::VKShaderModule> compile_from_spirv_asm(
        const std::string& spirv_asm,
        ShaderStage stage,
        const std::string& entry_point = "main");

    std::shared_ptr<Core::VKShaderModule> get_vk_shader_module(ShaderID shader_id);

    friend class ComputePress;
    friend class RenderFlow;

    static bool s_initialized;
};

/**
 * @brief Get the global shader compiler instance
 * @return Reference to singleton shader compiler
 *
 * Must call initialize() before first use.
 * Thread-safe after initialization.
 */
inline MAYAFLUX_API ShaderFoundry& get_shader_foundry()
{
    return ShaderFoundry::instance();
}

} // namespace MayaFlux::Portal::Graphics
