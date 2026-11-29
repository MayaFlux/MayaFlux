#pragma once

#include "Buffer.hpp"

#include "MayaFlux/Buffers/BufferProcessor.hpp"

#include "MayaFlux/Portal/Graphics/ShaderUtils.hpp"

namespace MayaFlux::Registry::Service {
struct BufferService;
struct ComputeService;
}

namespace MayaFlux::Core {
class Window;
}

namespace MayaFlux::Portal::Graphics {
class ImageTarget;
}

namespace MayaFlux::Buffers {

class RenderProcessor;
struct ShaderConfig;

/**
 * @struct VKBufferResources
 * @brief Raw Vulkan handles owned by a VKBuffer instance.
 *
 * The index_buffer / index_memory / index_size_bytes fields are populated
 * by GeometryBindingsProcessor after index data upload and consumed by
 * RenderProcessor to select the indexed draw path. They are null/zero for
 * all non-indexed geometry; no separate allocation object is required.
 * back_buffers are reserved for double-buffered or N-buffered ping-pong state or
 * other auxiliary buffers owned by a VKBuffer subclass. They are empty when unused.
 */
struct VKBufferResources {
    vk::Buffer buffer;
    vk::DeviceMemory memory;
    void* mapped_ptr { nullptr };

    vk::Buffer index_buffer;
    vk::DeviceMemory index_memory;
    size_t index_size_bytes { 0 };

    struct GenerationSlot {
        vk::Buffer buffer { VK_NULL_HANDLE };
        vk::DeviceMemory memory { VK_NULL_HANDLE };
        void* mapped_ptr { nullptr };
    };
    std::vector<GenerationSlot> back_buffers;
};

using RenderPipelineID = uint64_t;
using CommandBufferID = uint64_t;

/**
 * @class VKBuffer
 * @brief Vulkan-backed buffer wrapper used in processing chains
 *
 * VKBuffer is a lightweight, high-level representation of a GPU buffer used by
 * the MayaFlux processing pipeline. It carries semantic metadata (Kakshya
 * modalities and dimensions), integrates with the Buffer processing chain and
 * BufferManager, and exposes Vulkan handles once the backend registers the
 * buffer. Prior to registration the object contains no GPU resources and can
 * be manipulated cheaply (like AudioBuffer).
 *
 * Responsibilities:
 * - Store buffer size, usage intent and semantic modality
 * - Provide inferred data dimensions for processors and pipeline inspection
 * - Hold Vulkan handles (VkBuffer, VkDeviceMemory) assigned by graphics backend
 * - Provide convenience helpers for common Vulkan creation flags and memory props
 * - Integrate with BufferProcessor / BufferProcessingChain for default processing
 *
 * Note: Actual allocation, mapping and command-based transfers are performed by
 * the graphics backend / BufferManager. VKBuffer only stores handles and
 * metadata and provides helpers for processors to operate on it.
 */
class MAYAFLUX_API VKBuffer : public Buffer {
public:
    using RenderConfig = Portal::Graphics::RenderConfig;

    using Usage = Portal::Graphics::BufferUsageHint;

    /**
     * @brief Context shared with BufferProcessors during pipeline execution
     *
     * Processors can use this struct to share data (e.g., push constant staging)
     * and metadata during processing of this buffer in a chain.
     */
    struct PipelineContext {
        std::vector<Portal::Graphics::PushConstantBindingInfo> push_constant_bindings;

        std::vector<Portal::Graphics::DescriptorBindingInfo> descriptor_buffer_bindings;

        std::unordered_map<std::string, std::any> metadata;
    };

    /**
     * @brief Engine-internal per-frame binding state
     *
     * Carries descriptor bindings written by engine processors (e.g.
     * MeshNetworkProcessor SSBOs) that must reach RenderProcessor::execute_shader
     * without passing through the user-facing PipelineContext. Access is
     * unrestricted by convention only: engine processors write here, user code
     * should not.
     */
    struct EngineContext {
        std::vector<Portal::Graphics::DescriptorBindingInfo> ssbo_bindings;
    };

    /**
     * @brief Construct an unregistered VKBuffer
     *
     * Creates a VKBuffer object with the requested capacity, usage intent and
     * semantic modality. No Vulkan resources are created by this constructor —
     * registration with the BufferManager / backend is required to allocate
     * VkBuffer and VkDeviceMemory.
     *
     * @param size_bytes Buffer capacity in bytes.
     * @param usage Intended usage pattern (affects Vulkan flags and memory).
     * @param modality Semantic interpretation of the buffer contents.
     */
    VKBuffer(
        size_t size_bytes,
        Usage usage,
        Kakshya::DataModality modality = Kakshya::DataModality::VERTICES_3D);

    VKBuffer() = default;

    /**
     * @brief Virtual destructor
     *
     * VKBuffer does not own Vulkan resources directly; cleanup is handled by
     * the backend during unregistration. The destructor ensures derived class
     * cleanup and safe destruction semantics.
     */
    ~VKBuffer() override;

    /**
     * @brief Get the Vulkan device address for this buffer (if applicable)
     * @return 64-bit device address, or 0 if not BDA-capable or not initialized
     *
     * Only buffers created with Usage::UNIFORM_BDA or Usage::STORAGE_BDA and
     * registered with the backend will return a valid device address. This is
     * used by processors that need to bind buffers via device address (e.g.,
     * for ray tracing or bindless access).
     */
    [[nodiscard]] uint64_t get_device_address() const;

    /**
     * @brief Clear buffer contents
     *
     * Zeroes the contents in place. Mapped buffers are cleared on the host;
     * unmapped (device-local) buffers are cleared on the GPU and the call
     * blocks until the fill completes. Handles and addresses are unchanged.
     * Requires the buffer to be registered and, when unmapped, to have been
     * created with transfer destination usage.
     */
    void clear() override;

    /**
     * @brief Read buffer contents as Kakshya DataVariant
     *
     * For host-visible buffers this returns a single DataVariant containing the
     * raw bytes. For device-local buffers this warns and returns empty; use
     * Buffers::download_from_gpu to read GPU-only memory.
     *
     * @return Vector of DataVariant objects representing buffer contents.
     */
    std::vector<Kakshya::DataVariant> get_data();

    /**
     * @brief Write data into the buffer
     *
     * If the buffer is host-visible and mapped the provided data is copied into
     * the mapped memory. For device-local buffers this warns and does nothing;
     * use Buffers::upload_to_gpu.
     *
     * @param data Vector of Kakshya::DataVariant containing the payload to copy.
     */
    void set_data(const std::vector<Kakshya::DataVariant>& data);

    /**
     * @brief Resize buffer and recreate GPU resources if needed
     * @param new_size New size in bytes
     * @param preserve_data If true, copy existing data to new buffer
     *
     * If buffer is already initialized (has GPU resources), this will:
     * 1. Create new GPU buffer with new size
     * 2. Optionally copy old data
     * 3. Destroy old GPU buffer
     * 4. Update buffer resources
     *
     * If buffer is not initialized, just updates logical size.
     */
    void resize(size_t new_size, bool preserve_data = false);

    /**
     * @brief Get current logical size in bytes
     * @return Buffer size in bytes.
     */
    size_t get_size() const { return m_size_bytes; }

    /**
     * @brief Run the buffer's default processor (if set and enabled)
     *
     * Invokes the attached default BufferProcessor. Processors should be
     * prepared to handle mapped/unmapped memory according to buffer usage.
     */
    void process_default() override;

    /**
     * @brief Set the buffer's default processor
     *
     * Attaches a processor that will be invoked by process_default(). The
     * previous default processor (if any) is detached first.
     *
     * @param processor Shared pointer to a BufferProcessor or nullptr to clear.
     */
    void set_default_processor(const std::shared_ptr<BufferProcessor>& processor) override;

    /**
     * @brief Get the currently attached default processor
     * @return Shared pointer to the default BufferProcessor or nullptr.
     */
    std::shared_ptr<Buffers::BufferProcessor> get_default_processor() const override;

    /**
     * @brief Access the buffer's processing chain
     * @return Shared pointer to the BufferProcessingChain used for this buffer.
     */
    std::shared_ptr<Buffers::BufferProcessingChain> get_processing_chain() override;

    /**
     * @brief Replace the buffer's processing chain
     * @param chain New processing chain to assign.
     * @param force If true, replaces existing chain even if one is set.
     */
    void set_processing_chain(const std::shared_ptr<BufferProcessingChain>& chain, bool force = false) override;

    bool has_data_for_cycle() const override { return m_has_data; }
    bool needs_removal() const override { return m_needs_removal; }
    void mark_for_processing(bool has_data) override { m_has_data = has_data; }
    void mark_for_removal() override { m_needs_removal = true; }
    void enforce_default_processing(bool should_process) override { m_process_default = should_process; }
    bool needs_default_processing() override { return m_process_default; }

    /**
     * @brief Try to acquire processing lock for this buffer
     * @return True if lock acquired, false if already processing.
     *
     * Uses an atomic flag to guard concurrent processing attempts.
     */
    inline bool try_acquire_processing() override
    {
        bool expected = false;
        return m_is_processing.compare_exchange_strong(expected, true,
            std::memory_order_acquire, std::memory_order_relaxed);
    }

    /**
     * @brief Release previously acquired processing lock
     */
    inline void release_processing() override
    {
        m_is_processing.store(false, std::memory_order_release);
    }

    /**
     * @brief Query whether the buffer is currently being processed
     * @return True if a processing operation holds the lock.
     */
    inline bool is_processing() const override
    {
        return m_is_processing.load(std::memory_order_acquire);
    }

    /** Get VkBuffer handle (VK_NULL_HANDLE if not registered) */
    vk::Buffer& get_buffer() { return m_resources.buffer; }

    /* Get logical buffer size as VkDeviceSize */
    vk::DeviceSize get_size_bytes() const { return m_size_bytes; }

    /** Check whether Vulkan handles are present (buffer registered) */
    bool is_initialized() const { return m_resources.buffer != VK_NULL_HANDLE; }

    /**
     * @brief Setup processors with a processing token
     * @param token ProcessingToken to assign.
     *
     * For VKBuffer this is a no-op as processors get the token.
     * This is meant for derived classes that need to setup default processors
     */
    virtual void setup_processors(ProcessingToken token) { }

    /** Get the buffer's semantic modality */
    Kakshya::DataModality get_modality() const { return m_modality; }

    /** Get the inferred data dimensions for the buffer contents */
    const std::vector<Kakshya::DataDimension>& get_dimensions() const { return m_dimensions; }

    /**
     * @brief Update the semantic modality and re-infer dimensions
     * @param modality New Kakshya::DataModality to apply.
     */
    void set_modality(Kakshya::DataModality modality);

    /** Retrieve the declared usage intent */
    Usage get_usage() const { return m_usage; }

    /** Set VkBuffer handle after backend allocation */
    void set_buffer(vk::Buffer buffer) { m_resources.buffer = buffer; }

    /** Set device memory handle after backend allocation */
    void set_memory(vk::DeviceMemory memory) { m_resources.memory = memory; }

    /** Set mapped host pointer (for host-visible allocations) */
    void set_mapped_ptr(void* ptr) { m_resources.mapped_ptr = ptr; }

    /** Set all buffer resources at once */
    inline void set_buffer_resources(const VKBufferResources& resources)
    {
        m_resources = resources;
    }

    /**
     * @brief Store raw index buffer handles produced by the geometry upload path.
     *
     * Called by GeometryBindingsProcessor after allocating and uploading index
     * data. Overwrites any previously stored handles. Pass null handles and
     * zero size to clear (non-indexed geometry).
     *
     * @param buf   Allocated vk::Buffer with INDEX usage flags.
     * @param mem   Backing vk::DeviceMemory.
     * @param size  Byte size of the index buffer.
     */
    void set_index_resources(vk::Buffer buf, vk::DeviceMemory mem, size_t size)
    {
        m_resources.index_buffer = buf;
        m_resources.index_memory = mem;
        m_resources.index_size_bytes = size;
    }

    /** Get all buffer resources at once (read-only) */
    inline const VKBufferResources& get_buffer_resources() const { return m_resources; }

    /** Get all buffer resources at once (mutable). */
    inline VKBufferResources& get_buffer_resources() { return m_resources; }

    /**
     * @brief Return the raw index buffer handle.
     * @return vk::Buffer; operator bool() returns false when non-indexed.
     */
    [[nodiscard]] vk::Buffer get_index_buffer() const { return m_resources.index_buffer; }

    /**
     * @brief Number of bytes in the index buffer.
     * @return Byte count; divide by sizeof(uint32_t) for index count.
     *         Zero when non-indexed.
     */
    [[nodiscard]] size_t get_index_buffer_size() const { return m_resources.index_size_bytes; }

    /**
     * @brief True when an index buffer has been associated with this buffer.
     */
    [[nodiscard]] bool has_index_buffer() const
    {
        return static_cast<bool>(m_resources.index_buffer);
    }

    /**
     * @brief Whether this VKBuffer should be host-visible
     * @return True for staging or uniform buffers, false for device-local types.
     */
    bool is_host_visible() const
    {
        return m_usage == Usage::STAGING
            || m_usage == Usage::UNIFORM
            || m_usage == Usage::UNIFORM_BDA
            || m_usage == Usage::STORAGE_BDA
            || m_usage == Usage::HOST_STORAGE;
    }

    /**
     * @brief Get appropriate VkBufferUsageFlags for creation based on Usage
     * @return VkBufferUsageFlags to be used when creating VkBuffer.
     */
    vk::BufferUsageFlags get_usage_flags() const;

    /**
     * @brief Get appropriate VkMemoryPropertyFlags for allocation based on Usage
     * @return VkMemoryPropertyFlags to request during memory allocation.
     */
    vk::MemoryPropertyFlags get_memory_properties() const;

    /** Get mapped host pointer (nullptr if not host-visible or unmapped) */
    void* get_mapped_ptr() const { return m_resources.mapped_ptr; }

    /** Get device memory handle */
    void mark_dirty_range(size_t offset, size_t size);

    /** Mark a range as invalid (needs download) */
    void mark_invalid_range(size_t offset, size_t size);

    /**
     * @brief Whether content was written since the last call, clearing the flag.
     *
     * Set whenever a range is marked dirty, whether or not the buffer is host visible.
     * The root uses it to redraw an on demand image target.
     */
    [[nodiscard]] bool take_content_dirty() noexcept { return m_content_dirty.exchange(false, std::memory_order_acq_rel); }

    /**
     * @brief Report that what a draw of this buffer reads changed outside its own memory.
     *
     * Redraws the on demand image targets it draws into. Safe from any thread.
     */
    void mark_content_dirty() noexcept { m_content_dirty.store(true, std::memory_order_release); }

    /** Retrieve and clear all dirty ranges */
    std::vector<std::pair<size_t, size_t>> get_and_clear_dirty_ranges();

    /** Retrieve and clear all invalid ranges */
    std::vector<std::pair<size_t, size_t>> get_and_clear_invalid_ranges();

    /** Record the completion point of the latest submission that used this buffer */
    void note_use(uint32_t timeline, uint64_t value);

    /** Block until the latest recorded submission has completed; returns at once if none */
    void await_use() const;

    /**
     * @brief Associate this buffer with a window for rendering
     * @param window Target window for rendering this buffer's content
     *
     * When this buffer is processed, its content will be rendered to the associated window.
     * Currently supports one window per buffer (will be extended to multiple windows).
     */
    void set_pipeline_window(RenderPipelineID id, const std::shared_ptr<Core::Window>& window)
    {
        m_window_pipelines[id] = window;
    }

    /** @brief Withdraw one pipeline and request presentation of its former window or image. */
    void remove_pipeline_window(RenderPipelineID id)
    {
        if (auto window = get_pipeline_window(id))
            request_presentation_refresh(window);
        m_window_pipelines.erase(id);
        remove_pipeline_image(id);
        m_pipeline_commands.erase(id);
    }

    /** @brief Associate a pipeline of this buffer with an image target it draws into, and the layer of it. */
    void set_pipeline_image(RenderPipelineID id, const std::shared_ptr<Portal::Graphics::ImageTarget>& image, uint32_t layer = 0)
    {
        m_image_pipelines[id] = image;
        m_image_pipeline_layers[id] = layer;
    }

    /** @brief The layer of its image target a pipeline of this buffer draws into. Zero when it has none. */
    [[nodiscard]] uint32_t get_pipeline_layer(RenderPipelineID id) const
    {
        const auto it = m_image_pipeline_layers.find(id);
        return it != m_image_pipeline_layers.end() ? it->second : 0U;
    }

    /** @brief Withdraw one pipeline's image association and ask its target to redraw. */
    void remove_pipeline_image(RenderPipelineID id);

    /** @brief The image target a pipeline of this buffer draws into, or null. */
    [[nodiscard]] std::shared_ptr<Portal::Graphics::ImageTarget> get_pipeline_image(RenderPipelineID id) const
    {
        const auto it = m_image_pipelines.find(id);
        return it != m_image_pipelines.end() ? it->second : nullptr;
    }

    /** @brief Every pipeline of this buffer that draws into an image target. */
    [[nodiscard]] std::unordered_map<RenderPipelineID, std::shared_ptr<Portal::Graphics::ImageTarget>> get_image_pipelines() const
    {
        return m_image_pipelines;
    }

    /** @brief Queue a composition change independently of buffer processing. */
    void request_presentation_refresh(const std::shared_ptr<Core::Window>& window)
    {
        if (window)
            m_pending_presentation_refreshes.insert(window);
    }

    /** @brief Transfer pending composition changes to the owning graphics root. */
    std::unordered_set<std::shared_ptr<Core::Window>> take_presentation_refreshes()
    {
        return std::exchange(m_pending_presentation_refreshes, {});
    }

    /**
     * @brief Get the window associated with this buffer
     * @return Target window, or nullptr if not set
     */
    std::shared_ptr<Core::Window> get_pipeline_window(RenderPipelineID id) const
    {
        auto it = m_window_pipelines.find(id);
        if (it != m_window_pipelines.end()) {
            return it->second;
        }
        return nullptr;
    }

    /**
     * @brief Check if this buffer has a rendering pipeline configured
     */
    bool has_render_pipeline() const
    {
        return !m_window_pipelines.empty() || !m_image_pipelines.empty();
    }

    /**
     * @brief Get all render pipelines associated with this buffer
     * @return Map of RenderPipelineID to associated windows
     */
    std::unordered_map<RenderPipelineID, std::shared_ptr<Core::Window>> get_render_pipelines() const
    {
        return m_window_pipelines;
    }

    /**
     * @brief Store recorded command buffer for a pipeline
     */
    void set_pipeline_command(RenderPipelineID pipeline_id,
        CommandBufferID cmd_id)
    {
        m_pipeline_commands[pipeline_id] = cmd_id;
    }

    /**
     * @brief Get recorded command buffer for a pipeline
     */
    CommandBufferID get_pipeline_command(RenderPipelineID pipeline_id) const
    {
        auto it = m_pipeline_commands.find(pipeline_id);
        return it != m_pipeline_commands.end() ? it->second : 0;
    }

    /**
     * @brief Clear all recorded commands (called after presentation)
     */
    void clear_pipeline_commands()
    {
        m_pipeline_commands.clear();
    }

    /**
     * @brief Set vertex layout for this buffer
     *
     * Required before using buffer with graphics rendering.
     * Describes how to interpret buffer data as vertices.
     *
     * @param layout VertexLayout describing vertex structure
     */
    void set_vertex_layout(const Kakshya::VertexLayout& layout);

    /**
     * @brief Get vertex layout if set
     * @return Optional containing layout, or empty if not set
     */
    std::optional<Kakshya::VertexLayout> get_vertex_layout() const { return m_vertex_layout; }

    /**
     * @brief Check if this buffer has vertex layout configured
     */
    bool has_vertex_layout() const { return m_vertex_layout.has_value(); }

    /** @brief Prefer the semantic vertex layout supplied by attached processors. */
    void set_prefer_semantic_layout(bool preferred) noexcept
    {
        m_prefer_semantic_layout = preferred;
    }

    /** @brief Whether attached processors' semantic layouts are preferred. */
    [[nodiscard]] bool prefers_semantic_layout() const noexcept
    {
        return m_prefer_semantic_layout;
    }

    /**
     * @brief Clear vertex layout
     */
    void clear_vertex_layout()
    {
        m_vertex_layout.reset();
    }

    std::shared_ptr<Buffer> clone_to(uint8_t dest_desc) override;

    /**
     * @brief Create a clone of this buffer with the same data and properties
     * @param usage Usage enum for the cloned buffer
     * @return Shared pointer to the cloned VKBuffer
     *
     * The cloned buffer will have the same size, modality, dimensions,
     * processing chain and default processor as the original. Changes to
     * one buffer after cloning do not affect the other.
     */
    std::shared_ptr<VKBuffer> clone_to(Usage usage);

    /** Set whether this buffer is for internal engine usage */
    void force_internal_usage(bool internal) override { m_internal_usage = internal; }

    /** Check whether this buffer is for internal engine usage */
    bool is_internal_only() const override { return m_internal_usage; }

    /** Access the pipeline context for custom metadata (non-const) */
    PipelineContext& get_pipeline_context() { return m_pipeline_context; }

    /** Access the pipeline context for custom metadata (const) */
    const PipelineContext& get_pipeline_context() const { return m_pipeline_context; }

    [[nodiscard]] EngineContext& get_engine_context() { return m_engine_context; }
    [[nodiscard]] const EngineContext& get_engine_context() const { return m_engine_context; }

    /**
     * @brief Mark config as changed (processors will detect and react)
     * @param is_dirty Whether the config is now dirty (default: true)
     * NOTE: Child classes override this to call their internal setup_rendering() with the new config, which may have additional side effects.
     */
    virtual void mark_render_config_dirty(bool is_dirty = true) { m_render_config_dirty = is_dirty; }

    /**
     * @brief Check if config has changed since last frame
     */
    [[nodiscard]] bool is_render_config_dirty() const { return m_render_config_dirty; }

    /**
     * @brief Get the current render configuration
     * @return RenderConfig struct with current settings
     */
    RenderConfig get_render_config() const { return m_render_config; }

    /**
     * @brief Update the render configuration and mark it dirty.
     *
     * What changed among view_pinned, depth_test, depth_write, cull_mode and
     * scissor is passed to every render processor of the buffer. Members that
     * did not change are left alone, so a view's own settings stand. Shaders,
     * topology and destinations take effect only through setup_rendering().
     *
     * @param config New RenderConfig to apply
     */
    virtual void set_render_config(const RenderConfig& config);

    /**
     * @brief Order computed at run time, between the draw band and
     *        RenderConfig::draw_priority. Lower draws first, 0 by default.
     *
     * For an order that follows something moving, such as a distance. It is
     * not part of the render configuration.
     */
    void set_draw_rank(int64_t rank) noexcept
    {
        m_draw_rank = rank;
        m_draw_rank_source = nullptr;
    }

    /**
     * @brief Compute the draw rank each time draws are ordered, so it is
     *        current for the draws it orders. Replaces set_draw_rank().
     */
    void set_draw_rank_source(std::function<int64_t()> source) { m_draw_rank_source = std::move(source); }

    [[nodiscard]] int64_t draw_rank() const { return m_draw_rank_source ? m_draw_rank_source() : m_draw_rank; }

    /**
     * @brief Mark this buffer as requiring depth testing when rendered
     */
    void set_needs_depth_attachment(bool needs) { m_needs_depth = needs; }

    /**
     * @brief Check if this buffer requires depth attachment for rendering
     */
    [[nodiscard]] bool needs_depth_attachment() const { return m_needs_depth; }

    /**
     * @brief Get a RenderProcessor suitable for rendering this buffer
     * @return Shared pointer to a RenderProcessor, or nullptr if not renderable
     *
     * By default returns nullptr. Derived classes that support rendering should
     * override this to return an appropriate RenderProcessor instance.
     */
    virtual std::shared_ptr<RenderProcessor> get_render_processor() const { return m_render_processor; }

    /** @brief Find the attached render processor responsible for a pipeline. */
    std::shared_ptr<RenderProcessor> get_render_processor(RenderPipelineID id);

    /**
     * @brief Get additional live render processors attached through the chain.
     *
     * The processor returned by get_render_processor() is excluded.
     */
    std::vector<std::shared_ptr<RenderProcessor>> get_additional_render_processors();

    inline void set_render_processor(std::shared_ptr<RenderProcessor> rp) { m_render_processor = std::move(rp); }

protected:
    /**
     * @brief Called by derived classes to set their context-specific defaults
     * @param config RenderConfig with default values for this buffer type
     *
     * Example (GeometryBuffer calls this in constructor):
     *   RenderConfig defaults;
     *   defaults.vertex_shader = "point.vert.spv";
     *   defaults.fragment_shader = "point.frag.spv";
     *   defaults.topology = PrimitiveTopology::POINT_LIST;
     *   set_default_render_config(defaults);
     */
    void set_default_render_config(const RenderConfig& config)
    {
        m_render_config = config;
        m_render_config_dirty = false;
    }

    /**
     * @brief Configure the internal m_render_processor from a RenderConfig.
     */
    void apply_render_config(const RenderConfig& config, const ShaderConfig& shader_config);

    /**
     * @brief Configure a RenderProcessor, creating one if null.
     * @param render_processor Existing processor to configure, or nullptr to create one.
     * @param config RenderConfig with settings to apply
     */
    void apply_render_config(
        std::shared_ptr<RenderProcessor>& render_processor,
        const RenderConfig& config,
        const ShaderConfig& shader_config);

    bool m_render_config_dirty {};
    RenderConfig m_render_config;
    std::shared_ptr<RenderProcessor> m_render_processor;

private:
    VKBufferResources m_resources;
    std::atomic<uint64_t> m_last_use { 0 };

    // Buffer parameters
    size_t m_size_bytes {};
    Usage m_usage {};
    bool m_needs_depth {};
    int64_t m_draw_rank {};
    std::function<int64_t()> m_draw_rank_source;

    // Semantic metadata
    Kakshya::DataModality m_modality;
    std::vector<Kakshya::DataDimension> m_dimensions;

    std::optional<Kakshya::VertexLayout> m_vertex_layout;
    bool m_prefer_semantic_layout {};

    // Buffer interface state
    bool m_has_data { true };
    bool m_needs_removal {};
    bool m_process_default { true };
    bool m_internal_usage {};
    std::atomic<bool> m_is_processing;
    std::shared_ptr<Buffers::BufferProcessor> m_default_processor;
    std::shared_ptr<Buffers::BufferProcessingChain> m_processing_chain;
    ProcessingToken m_processing_token;
    PipelineContext m_pipeline_context;
    EngineContext m_engine_context;

    std::unordered_map<RenderPipelineID, std::shared_ptr<Core::Window>> m_window_pipelines;
    std::unordered_map<RenderPipelineID, std::shared_ptr<Portal::Graphics::ImageTarget>> m_image_pipelines;
    std::unordered_map<RenderPipelineID, uint32_t> m_image_pipeline_layers;
    std::atomic<bool> m_content_dirty { true };
    std::unordered_map<RenderPipelineID, CommandBufferID> m_pipeline_commands;
    std::unordered_set<std::shared_ptr<Core::Window>> m_pending_presentation_refreshes;

    std::vector<std::pair<size_t, size_t>> m_dirty_ranges;
    std::vector<std::pair<size_t, size_t>> m_invalid_ranges;

    /**
     * @brief Infer Kakshya::DataDimension entries from a given byte count
     *
     * Uses the current modality and provided byte count to populate
     * m_dimensions so processors and UI code can reason about the buffer's layout.
     *
     * @param byte_count Number of bytes of data to infer dimensions from.
     */
    void infer_dimensions_from_data(size_t byte_count);
};

class MAYAFLUX_API VKBufferProcessor : public BufferProcessor {
protected:
    Registry::Service::BufferService* m_buffer_service = nullptr;
    Registry::Service::ComputeService* m_compute_service = nullptr;

    void initialize_buffer_service();
    void initialize_compute_service();
    void ensure_initialized(const std::shared_ptr<VKBuffer>& buffer);
};

/**
 * @concept GpuImageSource
 * @brief Satisfied by any VKBuffer subclass that exposes a GPU-resident image.
 *
 * Covers all pixel-bearing buffer types via whichever accessor they provide:
 *   - get_texture()     TextureBuffer and all its children
 *   - get_gpu_texture() NodeTextureBuffer
 *
 * New pixel-bearing buffer types satisfy this concept automatically by
 * implementing either method with the correct return type. No registration
 * or base class change required.
 *
 * Processors constrained by GpuImageSource use if constexpr to select
 * the correct accessor at compile time.
 */
template <typename T>
concept GpuImageSource = std::derived_from<T, VKBuffer> && (requires(const T& b) {
            { b.get_texture() } -> std::convertible_to<std::shared_ptr<Core::VKImage>>; } || requires(const T& b) {
            { b.get_gpu_texture() } -> std::convertible_to<std::shared_ptr<Core::VKImage>>; });

} // namespace MayaFlux::Buffers
