#pragma once

#include "CommandRelay.hpp"
#include "ShaderFoundry.hpp"

namespace MayaFlux::Registry::Service {
struct DisplayService;
}

namespace MayaFlux::Core {
enum class ImageAccess : uint8_t;
class VKGraphicsPipeline;
class VKImage;
class Window;
}

namespace MayaFlux::Buffers {
class RootGraphicsBuffer;
class VKBuffer;
}

namespace MayaFlux::Portal::Graphics {

const std::array<float, 4> default_color { 0.0F, 0.0F, 0.0F, 1.0F };

/**
 * @class RenderFlow
 * @brief Graphics pipeline orchestration for dynamic rendering
 *
 * RenderFlow is the rendering counterpart to ComputePress.
 * It manages graphics pipelines and draw command recording using Vulkan 1.4 dynamic rendering.
 *
 * Responsibilities:
 * - Create graphics pipelines for dynamic rendering
 * - Record render commands to secondary command buffers
 * - Manage dynamic rendering state (begin/end rendering)
 * - Coordinate with ShaderFoundry for resources
 *
 * Design Philosophy (parallel to ComputePress):
 * - Uses ShaderFoundry for shaders and descriptors, and CommandRelay for commands
 * - Provides high-level rendering API
 * - Backend-agnostic interface
 * - Integrates with RootGraphicsBuffer
 * - No render pass objects - uses vkCmdBeginRendering/vkCmdEndRendering
 *
 * Usage Pattern:
 * ```cpp
 * auto& flow = Portal::Graphics::get_render_flow();
 * auto& relay = Portal::Graphics::get_command_relay();
 *
 * // Create pipeline for dynamic rendering
 * RenderPipelineConfig config;
 * config.vertex_shader = vertex_id;
 * config.fragment_shader = fragment_id;
 * config.semantic_vertex_layout = buffer->get_vertex_layout();
 * auto pipeline_id = flow.create_pipeline(config, { swapchain_format });
 *
 * // In RenderProcessor - record secondary command buffer:
 * auto cmd_id = relay.begin_secondary_commands(swapchain_format);
 * flow.bind_pipeline(cmd_id, pipeline_id);
 * flow.bind_vertex_buffers(cmd_id, {buffer});
 * flow.draw(cmd_id, vertex_count);
 * relay.end_commands(cmd_id);
 *
 * // In PresentProcessor - execute secondaries in primary:
 * auto primary_id = relay.begin_commands(CommandBufferType::GRAPHICS);
 * flow.begin_rendering(primary_id, window, swapchain_image);
 * primary_cmd.executeCommands(secondary_buffers);
 * flow.end_rendering(primary_id, window);
 * display_service->submit_and_present(window, primary_cmd);
 * ```
 */
class MAYAFLUX_API RenderFlow {
public:
    static RenderFlow& instance();

    RenderFlow(const RenderFlow&) = delete;
    RenderFlow& operator=(const RenderFlow&) = delete;
    RenderFlow(RenderFlow&&) noexcept = delete;
    RenderFlow& operator=(RenderFlow&&) noexcept = delete;

    bool initialize();
    void stop();
    void shutdown();

    [[nodiscard]] bool is_initialized() const { return m_shader_foundry != nullptr; }

    //==========================================================================
    // Pipeline Creation
    //==========================================================================

    /**
     * @brief Create graphics pipeline for dynamic rendering (no render pass object)
     * @param config Pipeline configuration
     * @param color_formats Color attachment formats for dynamic rendering
     * @param depth_format Depth attachment format
     * @param push_set Index of the descriptor set to create as a push descriptor set.
     *        It gets no allocated set and is written with push_descriptors().
     * @param specialization_constants Values supplied to each shader stage
     * @return Pipeline ID or INVALID_RENDER_PIPELINE on error
     */
    RenderPipelineID create_pipeline(
        const RenderPipelineConfig& config,
        const std::vector<vk::Format>& color_formats,
        vk::Format depth_format = vk::Format::eUndefined,
        std::optional<uint32_t> push_set = std::nullopt,
        const std::unordered_map<uint32_t, uint32_t>& specialization_constants = {});

    /**
     * @brief Destroy a graphics pipeline
     * @param pipeline_id Pipeline ID to destroy
     */
    void destroy_pipeline(RenderPipelineID pipeline_id);

    /**
     * @brief Return the reserved ViewTransform UBO layout for a pipeline
     * @param pipeline_id Pipeline to query
     * @return Layout handle, or null on failure
     */
    [[nodiscard]] vk::DescriptorSetLayout get_view_transform_layout(
        RenderPipelineID pipeline_id) const;

    //==========================================================================
    // Dynamic Rendering
    //==========================================================================

    /**
     * @brief Begin dynamic rendering to a window
     * @param cmd_id Command buffer ID
     * @param window Target window
     * @param swapchain_image Swapchain image to render to
     * @param clear_color Clear color (RGBA)
     * @param depth_image_view Optional depth attachment view (nullptr = no depth)
     * @param resume Continue a pass whose previous scope the caller has ended, keeping
     *        the color drawn so far.
     * @param load_depth Keep the depth an earlier scope of the pass stored, in place of clearing.
     * @param store_depth Keep this scope's depth for a later one.
     *
     * Uses vkCmdBeginRendering - no render pass objects needed.
     * When depth_image_view is provided, depth clear value is 1.0.
     */
    void begin_rendering(
        CommandBufferID cmd_id,
        const std::shared_ptr<Core::Window>& window,
        vk::Image swapchain_image,
        const std::array<float, 4>& clear_color = default_color,
        vk::ImageView depth_image_view = nullptr,
        bool resume = false,
        bool load_depth = false,
        bool store_depth = false);

    /**
     * @brief End dynamic rendering
     * @param cmd_id Command buffer ID
     * @param window Target window
     */
    void end_rendering(CommandBufferID cmd_id, const std::shared_ptr<Core::Window>& window);

    /**
     * @brief Begin dynamic rendering into an image target
     * @param cmd_id Primary command buffer ID
     * @param target Target to draw into
     * @param use_depth Attach the target's depth image. Pass false when no buffer drawn
     *        in this scope enables depth, so the scope matches the formats they recorded.
     *
     * @param layer The array layer or cube face to draw into. Every color image of the target
     *        is attached, each as that layer.
     * @param clear Whether the scope clears. Unset asks the target, which consumes a pending
     *        clear request, so a caller drawing several layers of one target decides once.
     * @param load_depth Keep the depth an earlier scope stored, in place of clearing.
     * @param store_depth Keep this scope's depth for a later one.
     *
     * Moves each color image from the use its tracked layout says, such as shader read or
     * a compute pass's storage use, to color attachment, and clears the first to the
     * target's clear color and the others to zero. A depth image, when the target has one,
     * is cleared to 1.0, and kept for sampling only when the target was made with
     * sample_depth. Secondary command buffers recorded for the target's formats execute inside.
     */
    void begin_rendering(
        CommandBufferID cmd_id,
        ImageTarget& target,
        bool use_depth = true,
        uint32_t layer = 0,
        std::optional<bool> clear = std::nullopt,
        bool load_depth = false,
        bool store_depth = false);

    /**
     * @brief End dynamic rendering into an image target
     * @param cmd_id Primary command buffer ID
     * @param target Target begun with begin_rendering
     * @param layer The layer begun with
     * @param depth_kept Whether the depth image was attached and the target keeps it for sampling
     *
     * Returns the color images, and a kept depth image, to shader read, so a later pass
     * can sample them.
     */
    void end_rendering(CommandBufferID cmd_id, ImageTarget& target, uint32_t layer = 0, bool depth_kept = false);

    /**
     * @brief Draw recorded secondary command buffers into an image target and submit
     * @param target Target to draw into
     * @param secondary_ids Secondary command buffers recorded for the target's formats
     * @param use_depth Attach the target's depth image, as begin_rendering takes it
     * @param layer The layer to draw into, as begin_rendering takes it
     * @param clear Whether the scope clears, as begin_rendering takes it
     * @return The point the submission completes at, or an empty point when nothing was submitted
     *
     * One scope: begin rendering, execute the secondaries, end rendering, submit on the
     * graphics queue and note the point as produced, so a later submission that samples
     * the image waits for it. A target with a mip chain gets its chain generated right
     * after. The caller notes its buffers' use of the point.
     */
    Core::TimelinePoint draw_image_target(
        ImageTarget& target,
        const std::vector<CommandBufferID>& secondary_ids,
        bool use_depth = true,
        uint32_t layer = 0,
        std::optional<bool> clear = std::nullopt);

    /** @brief Work recorded between two draws of a destination, after the first @c first of them. */
    using Break = std::pair<size_t, std::function<bool(CommandBufferID, bool)>>;

    /**
     * @brief Draw into an image target draws that differ in whether they declare depth
     * @param target Target to draw into
     * @param draws Secondary command buffers in draw order, each with whether it was
     *        recorded with the target's depth format
     * @param layer The layer to draw into, as begin_rendering takes it
     * @param clear Whether the first scope clears, as begin_rendering takes it
     * @return As draw_image_target
     *
     * One submission with a scope for each stretch of draws that agree. Color carries
     * from scope to scope, and depth from each scope that has it to the next that does.
     *
     * @p before is recorded into the same primary command buffer ahead of every
     * scope. Each of @p breaks is recorded after the number of draws it names,
     * outside any scope, and is told whether the target's depth has been drawn.
     * It returns whether that depth holds values afterwards.
     */
    Core::TimelinePoint draw_image_target_split(
        ImageTarget& target,
        const std::vector<std::pair<CommandBufferID, bool>>& draws,
        uint32_t layer = 0,
        std::optional<bool> clear = std::nullopt,
        const std::function<void(CommandBufferID)>& before = {},
        const std::vector<Break>& breaks = {});

    /**
     * @brief Copy a colour image into the first level of a target and make its
     *        mip chain, outside any rendering scope.
     * @param cmd_id Primary command buffer to record into.
     * @param source Image to copy, of the target's size.
     * @param resting The use the source is in, which it is returned to.
     * @param into Target whose colour image takes the copy; it is left readable by shaders.
     */
    void record_mipped_copy(CommandBufferID cmd_id, vk::Image source, Core::ImageAccess resting,
        ImageTarget& into);

    /**
     * @brief Execute draws into a target's colour images against a depth image that is not its own.
     *
     * The colour images are cleared to zero. A depth given is in attachment use, and
     * is cleared first when nothing has drawn it. Call between two rendering scopes.
     *
     * @param cmd_id      A recording primary command buffer.
     * @param target      Target whose colour images are drawn.
     * @param depth       View of the borrowed depth, or null when the draws test none.
     * @param depth_drawn Whether that depth holds values to test against.
     * @param draws       Secondary command buffers recorded for those formats.
     */
    void record_borrowed_scope(
        CommandBufferID cmd_id,
        ImageTarget& target,
        vk::ImageView depth,
        bool depth_drawn,
        std::span<const CommandBufferID> draws);

    /**
     * @brief Record one triangle that reads images and blends into the first colour attachment.
     *
     * @param vertex   Vertex shader making the triangle from its vertex index.
     * @param fragment Fragment shader reading the images.
     * @param reads    Images read, each with its set 0 binding, sampled unfiltered.
     * @param blend    Blending of the first attachment; the others are left as they are.
     * @param colors   Formats of the color attachments.
     * @return A secondary command buffer for a scope of those formats without depth,
     *         or INVALID_COMMAND_BUFFER.
     */
    [[nodiscard]] CommandBufferID record_resolve(
        const std::string& vertex,
        const std::string& fragment,
        std::span<const std::pair<uint32_t, std::shared_ptr<Core::VKImage>>> reads,
        const BlendAttachmentConfig& blend,
        std::span<const vk::Format> colors,
        uint32_t width,
        uint32_t height);

    //==========================================================================
    // Command Recording
    //==========================================================================

    /**
     * @brief Bind graphics pipeline
     * @param cmd_id Command buffer ID
     * @param pipeline Pipeline ID
     */
    void bind_pipeline(CommandBufferID cmd_id, RenderPipelineID pipeline);

    /**
     * @brief Bind vertex buffers
     * @param cmd_id Command buffer ID
     * @param buffers Vertex buffers to bind
     * @param first_binding First binding index
     */
    void bind_vertex_buffers(
        CommandBufferID cmd_id,
        const std::vector<std::shared_ptr<Buffers::VKBuffer>>& buffers,
        uint32_t first_binding = 0);

    /**
     * @brief Bind index buffer
     * @param cmd_id Command buffer ID
     * @param buffer Index buffer
     * @param index_type Index type (16-bit or 32-bit)
     */
    void bind_index_buffer(
        CommandBufferID cmd_id,
        const std::shared_ptr<Buffers::VKBuffer>& buffer,
        vk::IndexType index_type = vk::IndexType::eUint32);

    /**
     * @brief Bind descriptor sets
     * @param cmd_id Command buffer ID
     * @param pipeline Pipeline ID
     * @param descriptor_sets Descriptor set IDs
     * @param first_set First set index in pipeline layout (default: 0)
     */
    void bind_descriptor_sets(
        CommandBufferID cmd_id,
        RenderPipelineID pipeline,
        const std::vector<DescriptorSetID>& descriptor_sets,
        uint32_t first_set = 0);

    /**
     * @brief First binding of the push descriptor set that the pipeline's shaders use but @p writes does not cover
     * @param pipeline Pipeline ID, created with a push_set
     * @param writes The writes about to be passed to push_descriptors()
     * @return The binding, or nothing if every used binding is written or the pipeline has no push set
     */
    [[nodiscard]] std::optional<uint32_t> first_unwritten_push_binding(
        RenderPipelineID pipeline,
        const std::vector<vk::WriteDescriptorSet>& writes) const;

    /**
     * @brief Write the pipeline's push descriptor set straight into a command buffer
     * @param cmd_id Command buffer ID
     * @param pipeline Pipeline ID, created with a push_set
     * @param writes Descriptor writes; dstSet is ignored
     * @param leases Slots the writes point into; the command buffer keeps each
     *        claimed until its submission completes.
     */
    void push_descriptors(
        CommandBufferID cmd_id,
        RenderPipelineID pipeline,
        const std::vector<vk::WriteDescriptorSet>& writes,
        std::span<const SlotLease> leases = {});

    /**
     * @brief Push constants
     * @param cmd_id Command buffer ID
     * @param pipeline Pipeline ID
     * @param data Constant data
     * @param size Data size in bytes
     * @param offset Byte offset in push constant range (default: 0)
     */
    void push_constants(
        CommandBufferID cmd_id,
        RenderPipelineID pipeline,
        const void* data,
        size_t size,
        uint32_t offset = 0);

    /**
     * @brief Draw command
     * @param cmd_id Command buffer ID
     * @param vertex_count Number of vertices
     * @param instance_count Number of instances (default: 1)
     * @param first_vertex First vertex index
     * @param first_instance First instance index
     */
    void draw(
        CommandBufferID cmd_id,
        uint32_t vertex_count,
        uint32_t instance_count = 1,
        uint32_t first_vertex = 0,
        uint32_t first_instance = 0);

    /**
     * @brief Indexed draw command
     * @param cmd_id Command buffer ID
     * @param index_count Number of indices
     * @param instance_count Number of instances (default: 1)
     * @param first_index First index
     * @param vertex_offset Vertex offset
     * @param first_instance First instance index
     */
    void draw_indexed(
        CommandBufferID cmd_id,
        uint32_t index_count,
        uint32_t instance_count = 1,
        uint32_t first_index = 0,
        int32_t vertex_offset = 0,
        uint32_t first_instance = 0);

    /**
     * @brief Draw mesh tasks (mesh shading pipeline only)
     */
    void draw_mesh_tasks(
        CommandBufferID cmd_id,
        uint32_t group_count_x,
        uint32_t group_count_y = 1,
        uint32_t group_count_z = 1);

    /**
     * @brief Draw mesh tasks indirect
     */
    void draw_mesh_tasks_indirect(
        CommandBufferID cmd_id,
        const std::shared_ptr<Buffers::VKBuffer>& buffer,
        vk::DeviceSize offset = 0,
        uint32_t draw_count = 1,
        uint32_t stride = sizeof(VkDrawMeshTasksIndirectCommandEXT));

    //==========================================================================
    // Window Rendering Registration
    //==========================================================================

    /**
     * @brief Register a window for dynamic rendering
     * @param window Target window for rendering
     *
     * The window must be registered with GraphicsSubsystem first
     * (i.e., window->is_graphics_registered() must be true).
     *
     * This associates the window with RenderFlow for tracking.
     * No render pass attachment - dynamic rendering handles this per-frame.
     */
    void register_window_for_rendering(const std::shared_ptr<Core::Window>& window);

    /**
     * @brief Unregister a window from rendering
     * @param window Window to unregister
     */
    void unregister_window(const std::shared_ptr<Core::Window>& window);

    /**
     * @brief Check if a window is registered for rendering
     */
    [[nodiscard]] bool is_window_registered(const std::shared_ptr<Core::Window>& window) const;

    /**
     * @brief Get all registered windows
     */
    [[nodiscard]] std::vector<std::shared_ptr<Core::Window>> get_registered_windows() const;

    //==========================================================================
    // Convenience Methods
    //==========================================================================

    /**
     * @brief Allocate descriptor sets for pipeline
     * @param pipeline Pipeline ID
     * @param first_layout_index First layout index in pipeline layout to start from (default: 0)
     * @return Vector of allocated descriptor set IDs
     */
    std::vector<DescriptorSetID> allocate_pipeline_descriptors(
        RenderPipelineID pipeline,
        uint32_t first_layout_index = 0);

private:
    /**
     * @brief Order this pass's reads before any later compute or transfer write.
     * @param cmd_id Command buffer that recorded the draws.
     *
     * Lets later submissions overwrite buffers the draws read, such as vertex
     * data a compute dispatch rewrites each frame.
     */
    void release_draw_inputs(CommandBufferID cmd_id);

    using ResolveKey = std::tuple<std::string, std::string, std::vector<vk::Format>>;

    /** @brief Resolve pipelines, by shaders and colour formats. */
    Memory::SnapshotCell<std::vector<std::pair<ResolveKey, RenderPipelineID>>> m_resolve_pipelines;

    struct WindowRenderAssociation {
        std::weak_ptr<Core::Window> window;
        vk::Image swapchain_image {};
    };

    struct PipelineKey;
    struct PipelineKeyHash;
    struct SharedPipelines;

    struct PipelineState {
        PipelineState() = default;
        PipelineState(const PipelineState&) = delete;
        PipelineState& operator=(const PipelineState&) = delete;
        PipelineState(PipelineState&&) = delete;
        PipelineState& operator=(PipelineState&&) = delete;
        ~PipelineState();

        vk::Device device {};
        std::vector<ShaderID> shader_ids;
        std::shared_ptr<Core::VKGraphicsPipeline> pipeline;
        std::vector<vk::DescriptorSetLayout> layouts;
        vk::PipelineLayout layout;
        vk::ShaderStageFlags push_constant_stages = vk::ShaderStageFlagBits::eVertex
            | vk::ShaderStageFlagBits::eFragment;
        vk::DescriptorSetLayout view_transform_layout {};
        std::optional<uint32_t> push_set;
        std::vector<uint32_t> push_required;
    };

    /**
     * The maps below are read without blocking and replaced whole on change, so
     * any thread may create, use and destroy pipelines. A window's association
     * is shared, and only the thread rendering that window changes it.
     */
    Memory::SnapshotCell<Memory::FlatMap<RenderPipelineID, std::shared_ptr<PipelineState>>> m_pipelines;
    std::unique_ptr<SharedPipelines> m_shared_pipelines;
    Memory::SnapshotCell<Memory::FlatMap<std::shared_ptr<Core::Window>, std::shared_ptr<WindowRenderAssociation>>>
        m_window_associations;

    /** @brief A pipeline's state, or null when @p pipeline_id is unknown. */
    std::shared_ptr<PipelineState> find_pipeline(RenderPipelineID pipeline_id) const;

    /** @brief A window's association, or null when it is not registered. */
    std::shared_ptr<WindowRenderAssociation> find_window(const std::shared_ptr<Core::Window>& window) const;

    /** @brief Registers @p window unless it already is. @return true if it was added. */
    bool add_window(const std::shared_ptr<Core::Window>& window);

    std::atomic<uint64_t> m_next_pipeline_id { 1 };

    ShaderFoundry* m_shader_foundry = nullptr;
    CommandRelay* m_command_relay = nullptr;
    Registry::Service::DisplayService* m_display_service = nullptr;

    static bool s_initialized;

    RenderFlow();
    ~RenderFlow();
    void cleanup_pipelines();

    /**
     * @brief Get current image view for window
     * @param window Target window
     * @return vk::ImageView of current swapchain image
     */
    vk::ImageView get_current_image_view(const std::shared_ptr<Core::Window>& window);
};

/**
 * @brief Get the global render flow instance
 */
inline MAYAFLUX_API RenderFlow& get_render_flow()
{
    return RenderFlow::instance();
}

} // namespace MayaFlux::Portal::Graphics
