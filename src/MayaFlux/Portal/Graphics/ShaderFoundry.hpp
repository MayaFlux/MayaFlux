#pragma once

#include "ShaderUtils.hpp"

#include "ShaderSpec.hpp"
#include "FragmentRewrite.hpp"

#include "MayaFlux/Transitive/Memory/FlatMap.hpp"
#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"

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
 * @brief Loads, compiles and reflects shaders, and owns their descriptor sets.
 *
 * A shader comes from a file, from source, from SPIR-V or from a ShaderSpec, and is
 * loaded once for each key however many ask for it. What records and submits work
 * that uses them is CommandRelay, and pipelines belong to ComputePress and RenderFlow.
 *
 * @code{.cpp}
 * auto& foundry = Portal::Graphics::get_shader_foundry();
 * const auto shader = foundry.load_shader("my_kernel.comp");
 * const auto pipeline = Portal::Graphics::get_compute_press().create_pipeline(shader, sets, push_bytes);
 * @endcode
 *
 * Loading and destroying shaders, and allocating and writing descriptor sets, may
 * happen on any number of threads at once, without locks. initialize(), shutdown()
 * and the configuration setters need every other call to have finished.
 */
class MAYAFLUX_API ShaderFoundry {
public:
private:
    struct DescriptorSetState {
        vk::DescriptorSet descriptor_set;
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
     * @brief Shutdown and cleanup all ShaderFoundry resources
     *
     * Destroys descriptor resources and shader modules. Must be called after the
     * pipeline consumers (RenderFlow, ComputePress) and CommandRelay have shut down,
     * so that nothing submitted still reads a module.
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
     * @param entry_point Function to start at (default: "main")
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
     *   load_shader("kernels.spv", COMPUTE, "blur");     // One function of several
     *
     * One file may hold several functions to start at, of one stage or of several, and
     * each is a shader of its own with its own workgroup size, bindings and push constants.
     * SPIR-V holds them by name, as HLSL and Slang compilers write it. A GLSL source
     * that has no main starts at the function named, and declares one push constant
     * block and one workgroup size for all of its functions.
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
     *
     * Every other entry point of the file is read again too, the next time it is loaded.
     * @param filepath Path to shader file
     * @param stage Optional stage override, as load_shader()
     * @param entry_point Function to start at, as load_shader()
     */
    ShaderID reload_shader(const std::string& filepath, std::optional<ShaderStage> stage = std::nullopt, const std::string& entry_point = "main");

    /**
     * @brief Take another hold on a shader, for a user given its id rather
     *        than loading it. Each hold is released by destroy_shader().
     */
    void retain_shader(ShaderID shader_id);

    /** @brief Whether an id still names a loaded shader. None does once the foundry has shut down. */
    [[nodiscard]] bool is_loaded(ShaderID shader_id) const;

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
     * @param cache_key File path, for all of its entry points, or cache key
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
     * @param stage Optional stage override, as load_shader()
     * @param entry_point Function to start at, as load_shader()
     * @return Recompiled shader module, or nullptr on failure
     *
     * Convenience method: invalidate_cache() + compile_from_file().
     * Returns new shader module; consumers must update references.
     */
    std::shared_ptr<Core::VKShaderModule> hot_reload(
        const std::string& filepath, std::optional<ShaderStage> stage = std::nullopt, const std::string& entry_point = "main");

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
     * @param cache_key File path, for any of its entry points, or cache key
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

    [[nodiscard]] vk::Device get_device() const;
    [[nodiscard]] vk::PhysicalDevice get_physical_device() const;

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
     * any thread may load shaders and allocate descriptor sets alongside the
     * others.
     */
    Memory::SnapshotCell<ShaderRegistry> m_registry;

    std::shared_ptr<Core::VKDescriptorManager> m_global_descriptor_manager;
    Memory::SnapshotCell<Memory::FlatMap<DescriptorSetID, DescriptorSetState>> m_descriptor_sets;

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

    std::atomic<uint64_t> m_next_shader_id { 1 };
    std::atomic<uint64_t> m_next_descriptor_set_id { 1 };

    DetectedSourceType detect_source_type(const std::string& content) const;
    std::optional<std::filesystem::path> resolve_shader_path(const std::string& filepath) const;
    std::string generate_source_cache_key(const std::string& source, ShaderStage stage, const std::string& entry_point = "main") const;

    /**
     * @brief A new, empty module that cleans itself up when its last holder lets go.
     *
     * So a module a thread still holds, such as one being built into a
     * pipeline, survives another thread destroying the shader it belonged to.
     * shutdown() still cleans every registered module itself.
     */
    std::shared_ptr<Core::VKShaderModule> create_shader_module();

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
