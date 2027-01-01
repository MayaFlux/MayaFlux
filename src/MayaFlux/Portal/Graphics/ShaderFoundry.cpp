#include "ShaderFoundry.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/BackendResoureManager.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKCommandManager.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKContext.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKDescriptorManager.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKShaderModule.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VulkanBackend.hpp"
#include "MayaFlux/Journal/Archivist.hpp"

#include <fstream>

namespace MayaFlux::Portal::Graphics {

ShaderFoundry& ShaderFoundry::instance()
{
    static ShaderFoundry compiler;
    return compiler;
}

bool ShaderFoundry::s_initialized = false;

namespace {

    void append_default_include_directories(ShaderCompilerConfig& config)
    {
        const std::string defaults[] = {
            Config::SHADER_SOURCE_DIR,
            std::string(Config::SHADER_SOURCE_DIR) + "/include",
            Config::SHADER_BUILD_OUTPUT_DIR
        };

        for (const auto& directory : defaults) {
            if (std::ranges::find(config.include_directories, directory) == config.include_directories.end()) {
                config.include_directories.push_back(directory);
            }
        }
    }

    std::vector<std::string> user_shader_directories()
    {
        std::vector<std::string> directories;

#ifdef MAYAFLUX_PROJECT_SHADER_DIR
        directories.emplace_back(MAYAFLUX_PROJECT_SHADER_DIR);
#endif

        directories.insert(directories.end(),
            { "./shaders", "./data/shaders", "../shaders", "../data/shaders", "data/shaders" });

        if (std::string_view(Config::SHADER_EXAMPLE_DIR).length() > 0) {
            directories.emplace_back(Config::SHADER_EXAMPLE_DIR);
        }

        return directories;
    }

    std::vector<std::string> library_shader_directories()
    {
        return {
            Config::SHADER_BUILD_OUTPUT_DIR,
            Config::SHADER_INSTALL_DIR,
            Config::SHADER_SOURCE_DIR
        };
    }

    bool names_shader_file(const std::string& content)
    {
        if (content.find('\n') != std::string::npos) {
            return false;
        }

        std::string extension = std::filesystem::path(content).extension().string();
        std::ranges::transform(extension, extension.begin(), ::tolower);

        return extension == ".spv"
            || Core::VKShaderModule::detect_stage_from_extension(content).has_value();
    }

}

bool ShaderFoundry::initialize(
    const std::shared_ptr<Core::VulkanBackend>& backend,
    const ShaderCompilerConfig& config)
{
    if (s_initialized) {
        MF_WARN(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "ShaderFoundry already initialized (static flag)");
        return true;
    }

    if (!backend) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Cannot initialize ShaderFoundry with null backend");
        return false;
    }

    if (m_backend) {
        MF_WARN(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "ShaderFoundry already initialized");
        return true;
    }

    m_backend = backend;
    m_config = config;

    append_default_include_directories(m_config);

    m_global_descriptor_manager = std::make_shared<Core::VKDescriptorManager>();
    m_global_descriptor_manager->initialize(get_device(), 1024);

    m_graphics_queue = m_backend->get_context().get_graphics_queue();
    m_compute_queue = m_backend->get_context().get_compute_queue();
    m_transfer_queue = m_backend->get_context().get_transfer_queue();

    initialize_pipeline_cache();

    s_initialized = true;

    MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "ShaderFoundry initialized");
    return true;
}

void ShaderFoundry::stop()
{
    if (!s_initialized || !m_backend) {
        return;
    }

    MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Stopping ShaderFoundry - freeing command buffers...");

    auto device = get_device();

    device.waitIdle();

    free_all_command_buffers();

    MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "ShaderFoundry stopped - command buffers freed");
}

void ShaderFoundry::shutdown()
{
    if (!s_initialized) {
        return;
    }

    if (!m_backend) {
        return;
    }

    MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Shutting down ShaderFoundry...");

    bool any_commands = false;
    {
        std::vector<CommandBufferID> retired;
        m_retired_commands.sweep(
            [&retired](RetiredCommand& command) {
                retired.push_back(command.cmd_id);
                return false;
            },
            [](RetiredCommand&) { });

        const auto commands = m_command_buffers.read();
        any_commands = commands && !commands->empty();
        const auto unreleased = any_commands
            ? std::ranges::count_if(*commands, [&retired](const auto& entry) {
                  return std::ranges::find(retired, entry.first) == retired.end();
              })
            : 0;
        if (unreleased > 0) {
            MF_WARN(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "{} command buffers still exist during shutdown - freeing now",
                unreleased);
        }
    }
    if (any_commands) {
        free_all_command_buffers();
    }

    cleanup_sync_objects();

    cleanup_descriptor_resources();

    cleanup_shader_modules();

    save_pipeline_cache();
    if (m_pipeline_cache) {
        get_device().destroyPipelineCache(m_pipeline_cache);
        m_pipeline_cache = nullptr;
    }
    m_pipeline_cache_path.clear();

    m_finished_timestamps.reset();

    m_backend = nullptr;
    s_initialized = false;

    MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "ShaderFoundry shutdown complete");
}

void ShaderFoundry::initialize_pipeline_cache()
{
    const auto& directory = m_backend->get_context().get_shader_cache_dir();
    if (!directory.empty()) {
        const auto resolved_directory = directory.is_absolute()
            ? directory
            : std::filesystem::path(Config::project_root()) / directory;
        m_pipeline_cache_path = resolved_directory / "vulkan_pipeline_cache.bin";
    }

    std::vector<uint8_t> initial_data;
    if (!m_pipeline_cache_path.empty()) {
        std::ifstream input(m_pipeline_cache_path, std::ios::binary | std::ios::ate);
        if (input) {
            const auto size = static_cast<std::streamoff>(input.tellg());
            if (size >= static_cast<std::streamoff>(sizeof(vk::PipelineCacheHeaderVersionOne))
                && size <= std::numeric_limits<std::streamsize>::max()) {
                initial_data.resize(static_cast<size_t>(size));
                input.seekg(0);
                if (!input.read(reinterpret_cast<char*>(initial_data.data()), static_cast<std::streamsize>(size))) {
                    initial_data.clear();
                }
            }
        }
    }

    if (!initial_data.empty()) {
        vk::PipelineCacheHeaderVersionOne header;
        std::memcpy(&header, initial_data.data(), sizeof(header));
        const auto properties = get_physical_device().getProperties();
        if (header.headerSize < sizeof(header)
            || header.headerSize > initial_data.size()
            || header.headerVersion != vk::PipelineCacheHeaderVersion::eOne
            || header.vendorID != properties.vendorID
            || header.deviceID != properties.deviceID
            || std::memcmp(header.pipelineCacheUUID.data(), properties.pipelineCacheUUID.data(), VK_UUID_SIZE) != 0) {
            initial_data.clear();
        }
    }

    try {
        vk::PipelineCacheCreateInfo create_info({}, initial_data.size(), initial_data.data());
        m_pipeline_cache = get_device().createPipelineCache(create_info);
    } catch (const std::exception& e) {
        std::string failure = e.what();
        if (!initial_data.empty()) {
            try {
                m_pipeline_cache = get_device().createPipelineCache({});
                return;
            } catch (const std::exception& retry_error) {
                failure = retry_error.what();
            }
        }
        MF_WARN(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Vulkan pipeline cache unavailable: {}", failure);
    }
}

void ShaderFoundry::save_pipeline_cache()
{
    if (!m_pipeline_cache || m_pipeline_cache_path.empty()) {
        return;
    }

    try {
        const auto data = get_device().getPipelineCacheData(m_pipeline_cache);
        if (data.empty()) {
            return;
        }

        std::error_code ec;
        std::filesystem::create_directories(m_pipeline_cache_path.parent_path(), ec);
        if (ec) {
            MF_WARN(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "Cannot create pipeline cache directory: {}", ec.message());
            return;
        }

        auto temporary_path = m_pipeline_cache_path;
        temporary_path += ".tmp";
        std::ofstream output(temporary_path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        output.close();
        if (!output) {
            std::filesystem::remove(temporary_path, ec);
            MF_WARN(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "Cannot write Vulkan pipeline cache");
            return;
        }

        std::filesystem::rename(temporary_path, m_pipeline_cache_path, ec);
        if (ec) {
            std::error_code remove_error;
            std::filesystem::remove(m_pipeline_cache_path, remove_error);
            if (!remove_error) {
                std::filesystem::rename(temporary_path, m_pipeline_cache_path, ec);
            }
        }
        if (ec) {
            const auto message = ec.message();
            std::error_code remove_error;
            std::filesystem::remove(temporary_path, remove_error);
            MF_WARN(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "Cannot replace Vulkan pipeline cache: {}", message);
        }
    } catch (const std::exception& e) {
        MF_WARN(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Cannot save Vulkan pipeline cache: {}", e.what());
    }
}

//==============================================================================
// Shader Compilation - Primary API
//==============================================================================

std::shared_ptr<Core::VKShaderModule> ShaderFoundry::compile_from_file(
    const std::string& filepath,
    std::optional<ShaderStage> stage,
    const std::string& entry_point)
{
    if (!is_initialized()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "ShaderFoundry not initialized");
        return nullptr;
    }

    if (auto cached = cached_module(filepath)) {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Using cached shader: {}", filepath);
        return cached;
    }

    std::optional<vk::ShaderStageFlagBits> vk_stage;
    if (stage.has_value()) {
        vk_stage = to_vulkan_stage(*stage);
    }

    auto shader = create_shader_module();

    if (filepath.ends_with(".spv")) {
        if (!shader->create_from_spirv_file(
                get_device(), filepath,
                vk_stage.value_or(vk::ShaderStageFlagBits::eCompute),
                entry_point, m_config.enable_reflection)) {
            MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "Failed to compile SPIR-V shader: {}", filepath);
            return nullptr;
        }
    } else {
        if (!shader->create_from_glsl_file(
                get_device(), filepath, vk_stage, entry_point,
                m_config.enable_reflection, m_config.include_directories,
                m_config.defines)) {
            MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "Failed to compile GLSL shader: {}", filepath);
            return nullptr;
        }
    }

    shader = cache_module(filepath, shader);
    MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Compiled shader: {} ({})", filepath, vk::to_string(shader->get_stage()));
    return shader;
}

std::shared_ptr<Core::VKShaderModule> ShaderFoundry::compile_from_source(
    const std::string& source,
    ShaderStage stage,
    const std::string& entry_point)
{
    if (!is_initialized()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "ShaderFoundry not initialized");
        return nullptr;
    }

    auto shader = create_shader_module();
    auto vk_stage = to_vulkan_stage(stage);

    if (!shader->create_from_glsl(
            get_device(), source, vk_stage, entry_point,
            m_config.enable_reflection, m_config.include_directories,
            m_config.defines)) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Failed to compile GLSL source");
        return nullptr;
    }

    MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Compiled shader from source ({})", vk::to_string(vk_stage));
    return shader;
}

std::shared_ptr<Core::VKShaderModule> ShaderFoundry::compile_from_source_cached(
    const std::string& source,
    ShaderStage stage,
    const std::string& cache_key,
    const std::string& entry_point)
{
    if (auto cached = cached_module(cache_key)) {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Using cached shader: {}", cache_key);
        return cached;
    }

    auto shader = compile_from_source(source, stage, entry_point);
    if (!shader) {
        return nullptr;
    }

    return cache_module(cache_key, shader);
}

std::shared_ptr<Core::VKShaderModule> ShaderFoundry::compile_from_spirv(
    const std::string& spirv_path,
    ShaderStage stage,
    const std::string& entry_point)
{
    if (!is_initialized()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "ShaderFoundry not initialized");
        return nullptr;
    }

    if (auto cached = cached_module(spirv_path)) {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Using cached SPIR-V shader: {}", spirv_path);
        return cached;
    }

    auto shader = create_shader_module();
    auto vk_stage = to_vulkan_stage(stage);

    if (!shader->create_from_spirv_file(
            get_device(), spirv_path, vk_stage, entry_point,
            m_config.enable_reflection)) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Failed to load SPIR-V shader: {}", spirv_path);
        return nullptr;
    }

    shader = cache_module(spirv_path, shader);
    MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Loaded SPIR-V shader: {}", spirv_path);
    return shader;
}

std::shared_ptr<Core::VKShaderModule> ShaderFoundry::compile_from_spirv_asm(
    const std::string& spirv_asm,
    ShaderStage stage,
    const std::string& entry_point)
{
    auto shader = create_shader_module();
    if (!shader->create_from_spirv_asm(
            get_device(), spirv_asm, to_vulkan_stage(stage),
            entry_point, m_config.enable_reflection)) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Failed to assemble generated SPIR-V");
        return nullptr;
    }
    return shader;
}

std::shared_ptr<Core::VKShaderModule> ShaderFoundry::compile(const ShaderSource& shader_source)
{
    switch (shader_source.type) {
    case ShaderSource::SourceType::GLSL_FILE:
        return compile_from_file(shader_source.content, shader_source.stage, shader_source.entry_point);

    case ShaderSource::SourceType::GLSL_STRING:
        return compile_from_source(shader_source.content, shader_source.stage, shader_source.entry_point);

    case ShaderSource::SourceType::SPIRV_FILE:
        return compile_from_spirv(shader_source.content, shader_source.stage, shader_source.entry_point);

    case ShaderSource::SourceType::SPIRV_ASM:
        return compile_from_spirv_asm(shader_source.content, shader_source.stage, shader_source.entry_point);

    default:
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Unknown shader source type");
        return nullptr;
    }
}

ShaderID ShaderFoundry::load_shader(
    const std::string& content,
    std::optional<ShaderStage> stage,
    const std::string& entry_point)
{
    if (!is_initialized()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "ShaderFoundry not initialized");
        return INVALID_SHADER;
    }

    DetectedSourceType source_type = detect_source_type(content);

    if (source_type == DetectedSourceType::SOURCE_STRING && names_shader_file(content)) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Shader file not found: '{}'", content);
        for (const auto& directories : { user_shader_directories(), library_shader_directories() }) {
            for (const auto& directory : directories) {
                MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                    "  searched: {}", directory);
            }
        }
        return INVALID_SHADER;
    }

    std::string cache_key;
    if (source_type == DetectedSourceType::FILE_GLSL || source_type == DetectedSourceType::FILE_SPIRV) {
        cache_key = content;
    } else {
        cache_key = generate_source_cache_key(content, stage.value_or(ShaderStage::COMPUTE));
    }

    if (const ShaderID cached = retain_loaded(cache_key); cached != INVALID_SHADER) {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Using cached shader ID for: {}", cache_key);
        return cached;
    }

    if (!stage.has_value()) {
        if (source_type == DetectedSourceType::FILE_GLSL || source_type == DetectedSourceType::FILE_SPIRV) {
            if (source_type == DetectedSourceType::FILE_SPIRV) {
                std::filesystem::path p(content);
                std::string stem = p.stem().string();
                stage = detect_stage_from_extension(stem);
            } else {
                stage = detect_stage_from_extension(content);
            }
        }

        if (!stage.has_value()) {
            MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "Cannot auto-detect shader stage from '{}' - must specify explicitly",
                content);
            return INVALID_SHADER;
        }
    }

    std::shared_ptr<Core::VKShaderModule> shader_module;

    switch (source_type) {
    case DetectedSourceType::FILE_GLSL:
        shader_module = compile_from_file(content, stage, entry_point);
        break;
    case DetectedSourceType::FILE_SPIRV:
        shader_module = compile_from_spirv(content, *stage, entry_point);
        break;
    case DetectedSourceType::SOURCE_STRING:
        shader_module = compile_from_source(content, *stage, entry_point);
        break;
    default:
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Cannot determine shader source type");
        return INVALID_SHADER;
    }

    if (!shader_module) {
        return INVALID_SHADER;
    }

    const ShaderID id = add_loaded(cache_key,
        ShaderState { .module = shader_module, .filepath = cache_key, .stage = *stage, .entry_point = entry_point });

    MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Shader loaded: {} (ID: {}, stage: {})",
        cache_key, id, static_cast<int>(*stage));

    return id;
}

ShaderID ShaderFoundry::load_shader(const ShaderSource& source)
{
    return load_shader(source.content, source.stage, source.entry_point);
}

ShaderID ShaderFoundry::load_shader(const ShaderSpec& spec)
{
    if (!is_initialized()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "ShaderFoundry not initialized");
        return INVALID_SHADER;
    }

    if (spec.kernel.has_value()) {
        if (const std::string reason = detail::double_field_reason(spec);
            !reason.empty() && !get_physical_device().getFeatures().shaderFloat64) {
            MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "Rejected shader spec: {}; the selected device does not report shaderFloat64", reason);
            return INVALID_SHADER;
        }

        const std::string glsl = detail::emit_glsl_kernel(spec);
        const std::string key = generate_source_cache_key(glsl, ShaderStage::COMPUTE);

        if (const ShaderID cached = retain_loaded(key); cached != INVALID_SHADER) {
            MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "Using cached kernel shader: {}", key);
            return cached;
        }

        auto module = compile_from_source_cached(glsl, ShaderStage::COMPUTE, key);
        if (!module) {
            MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "Failed to compile kernel shader");
            return INVALID_SHADER;
        }
        const ShaderID id = add_loaded(key,
            ShaderState { .module = module, .filepath = key, .stage = ShaderStage::COMPUTE, .entry_point = "main" });
        MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Compiled kernel shader (ID: {}, key: {})", id, key);
        return id;
    }

    if (const std::string reason = detail::double_field_reason(spec); !reason.empty()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Rejected shader spec: {}; library kernels are word-pair only", reason);
        return INVALID_SHADER;
    }

    const std::string asm_text = detail::emit_spirv_asm(spec);
    const std::string key = generate_source_cache_key(asm_text, ShaderStage::COMPUTE);

    if (const ShaderID cached = retain_loaded(key); cached != INVALID_SHADER) {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Using cached generated shader: {}", key);
        return cached;
    }

    auto module = compile_from_spirv_asm(asm_text, ShaderStage::COMPUTE);
    if (!module) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Failed to compile generated shader (key: {})", key);
        return INVALID_SHADER;
    }

    const ShaderID id = add_loaded(key,
        ShaderState { .module = module, .filepath = key, .stage = ShaderStage::COMPUTE, .entry_point = "main" });

    MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Compiled generated shader (ID: {}, key: {})", id, key);

    return id;
}

ShaderID ShaderFoundry::load_fragment_pass(ShaderID source, FragmentPass pass, uint32_t depth_binding)
{
    const auto found = find_shader(source);
    if (!found || found->stage != ShaderStage::FRAGMENT) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Shader {} is not a loaded fragment shader", source);
        return INVALID_SHADER;
    }

    const std::string key = "pass_" + std::to_string(source) + "_"
        + std::to_string(static_cast<int>(pass)) + "_" + std::to_string(depth_binding);
    if (const ShaderID cached = retain_loaded(key); cached != INVALID_SHADER) {
        return cached;
    }

    const std::string entry_point = found->entry_point;
    const auto code = rewrite_fragment(found->module->get_spirv(), entry_point, pass, depth_binding);
    if (!code) {
        MF_WARN(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Fragment shader '{}' cannot take pass {}", found->filepath, static_cast<int>(pass));
        return INVALID_SHADER;
    }

    auto module = create_shader_module();
    if (!module->create_from_spirv(get_device(), *code, vk::ShaderStageFlagBits::eFragment,
            entry_point, m_config.enable_reflection)) {
        return INVALID_SHADER;
    }

    return add_loaded(key,
        ShaderState { .module = module, .filepath = key, .stage = ShaderStage::FRAGMENT, .entry_point = entry_point });
}

std::optional<std::filesystem::path> ShaderFoundry::resolve_shader_path(const std::string& filepath) const
{
    namespace fs = std::filesystem;

    fs::path path(filepath);
    std::error_code ec;

    if (path.is_absolute() || fs::exists(path, ec)) {
        return path;
    }

    const auto user_paths = user_shader_directories();
    const auto library_paths = library_shader_directories();

    for (const auto& search_path : user_paths) {
        fs::path full_path = fs::path(search_path) / filepath;
        if (!fs::exists(full_path, ec)) {
            continue;
        }

        for (const auto& library_path : library_paths) {
            fs::path shadowed = fs::path(library_path) / filepath;
            if (fs::exists(shadowed, ec) && !fs::equivalent(full_path, shadowed, ec)) {
                MF_WARN(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                    "Shader '{}' at '{}' shadows library shader '{}'",
                    filepath, full_path.string(), shadowed.string());
                break;
            }
        }
        return full_path;
    }

    for (const auto& search_path : library_paths) {
        fs::path full_path = fs::path(search_path) / filepath;
        if (fs::exists(full_path, ec)) {
            return full_path;
        }
    }

    return std::nullopt;
}

ShaderFoundry::DetectedSourceType ShaderFoundry::detect_source_type(const std::string& content) const
{
    auto resolved_path = resolve_shader_path(content);

    if (resolved_path.has_value()) {
        std::string ext = resolved_path->extension().string();
        std::ranges::transform(ext, ext.begin(), ::tolower);

        if (ext == ".spv") {
            return DetectedSourceType::FILE_SPIRV;
        }

        return DetectedSourceType::FILE_GLSL;
    }

    if (content.size() > 1024 || content.find('\n') != std::string::npos) {
        return DetectedSourceType::SOURCE_STRING;
    }

    return DetectedSourceType::SOURCE_STRING;
}

std::string ShaderFoundry::generate_source_cache_key(const std::string& source, ShaderStage stage) const
{
    std::hash<std::string> hasher;
    size_t hash = hasher(source + std::to_string(static_cast<int>(stage)));
    return "source_" + std::to_string(hash);
}

ShaderID ShaderFoundry::reload_shader(const std::string& filepath)
{
    m_registry.update([&filepath](ShaderRegistry& registry) {
        registry.modules.erase(filepath);
        registry.ids.erase(filepath);
    });
    return load_shader(filepath);
}

void ShaderFoundry::retain_shader(ShaderID shader_id)
{
    m_registry.update([shader_id](ShaderRegistry& registry) {
        const auto it = registry.shaders.find(shader_id);
        if (it == registry.shaders.end()) {
            return false;
        }
        ShaderState state = it->second;
        ++state.holders;
        registry.shaders.insert_or_assign(shader_id, std::move(state));
        return true;
    });
}

void ShaderFoundry::destroy_shader(ShaderID shader_id)
{
    m_registry.update([shader_id](ShaderRegistry& registry) {
        const auto it = registry.shaders.find(shader_id);
        if (it == registry.shaders.end()) {
            return false;
        }

        ShaderState state = it->second;
        if (--state.holders > 0) {
            registry.shaders.insert_or_assign(shader_id, std::move(state));
            return true;
        }

        if (const auto cached = registry.ids.find(state.filepath);
            cached != registry.ids.end() && cached->second == shader_id) {
            registry.ids.erase(state.filepath);
            registry.modules.erase(state.filepath);
        }
        registry.shaders.erase(shader_id);
        return true;
    });
}

std::optional<ShaderFoundry::ShaderState> ShaderFoundry::find_shader(ShaderID shader_id) const
{
    if (const auto registry = m_registry.read()) {
        if (const auto it = registry->shaders.find(shader_id); it != registry->shaders.end()) {
            return it->second;
        }
    }
    return std::nullopt;
}

ShaderID ShaderFoundry::retain_loaded(const std::string& key)
{
    if (const auto registry = m_registry.read(); !registry || registry->ids.find(key) == registry->ids.end()) {
        return INVALID_SHADER;
    }

    ShaderID found = INVALID_SHADER;
    m_registry.update([&found, &key](ShaderRegistry& registry) {
        found = INVALID_SHADER;
        const auto id = registry.ids.find(key);
        if (id == registry.ids.end()) {
            return false;
        }
        const auto shader = registry.shaders.find(id->second);
        if (shader == registry.shaders.end()) {
            return false;
        }
        found = id->second;
        ShaderState state = shader->second;
        ++state.holders;
        registry.shaders.insert_or_assign(found, std::move(state));
        return true;
    });
    return found;
}

ShaderID ShaderFoundry::add_loaded(const std::string& key, ShaderState state)
{
    const ShaderID fresh = m_next_shader_id++;
    ShaderID kept = INVALID_SHADER;

    m_registry.update([&kept, &key, &state, fresh](ShaderRegistry& registry) {
        if (const auto id = registry.ids.find(key); id != registry.ids.end()) {
            if (const auto shader = registry.shaders.find(id->second); shader != registry.shaders.end()) {
                kept = id->second;
                ShaderState joined = shader->second;
                ++joined.holders;
                registry.shaders.insert_or_assign(kept, std::move(joined));
                return;
            }
        }

        kept = fresh;
        registry.shaders.insert_or_assign(fresh, state);
        registry.ids.insert_or_assign(key, fresh);
    });

    return kept;
}

std::shared_ptr<Core::VKShaderModule> ShaderFoundry::cached_module(const std::string& key) const
{
    if (const auto registry = m_registry.read()) {
        if (const auto it = registry->modules.find(key); it != registry->modules.end()) {
            return it->second;
        }
    }
    return nullptr;
}

std::shared_ptr<Core::VKShaderModule> ShaderFoundry::cache_module(
    const std::string& key, std::shared_ptr<Core::VKShaderModule> module)
{
    std::shared_ptr<Core::VKShaderModule> kept;
    m_registry.update([&kept, &key, &module](ShaderRegistry& registry) {
        if (const auto it = registry.modules.find(key); it != registry.modules.end()) {
            kept = it->second;
            return false;
        }
        kept = module;
        registry.modules.insert_or_assign(key, module);
        return true;
    });

    return kept;
}

//==============================================================================
// Shader Introspection
//==============================================================================

ShaderReflectionInfo ShaderFoundry::get_shader_reflection(ShaderID shader_id)
{
    const auto shader = find_shader(shader_id);
    if (!shader) {
        return {};
    }

    const auto& reflection = shader->module->get_reflection();

    ShaderReflectionInfo info;
    info.stage = shader->stage;
    info.entry_point = shader->entry_point;
    info.workgroup_size = reflection.workgroup_size;

    for (const auto& binding : reflection.bindings) {
        info.descriptor_bindings.push_back({ .set = binding.set,
            .binding = binding.binding,
            .type = binding.type,
            .name = binding.name });
    }

    for (const auto& pc : reflection.push_constants) {
        PushConstantRangeInfo pc_info {};
        pc_info.offset = pc.offset;
        pc_info.size = pc.size;
        info.push_constant_ranges.push_back(pc_info);
    }

    return info;
}

std::vector<DescriptorBindingInfo> ShaderFoundry::get_active_descriptor_bindings(ShaderID shader_id)
{
    std::vector<DescriptorBindingInfo> bindings;

    const auto shader = find_shader(shader_id);
    if (!shader) {
        return bindings;
    }

    for (const auto& binding : shader->module->get_active_bindings()) {
        bindings.push_back({ .set = binding.set,
            .binding = binding.binding,
            .type = binding.type,
            .name = binding.name,
            .count = binding.count });
    }

    return bindings;
}

ShaderStage ShaderFoundry::get_shader_stage(ShaderID shader_id)
{
    const auto shader = find_shader(shader_id);
    return shader ? shader->stage : ShaderStage::COMPUTE;
}

std::string ShaderFoundry::get_shader_entry_point(ShaderID shader_id)
{
    const auto shader = find_shader(shader_id);
    return shader ? shader->entry_point : "main";
}

bool ShaderFoundry::is_cached(const std::string& cache_key) const
{
    return cached_module(cache_key) != nullptr;
}

size_t ShaderFoundry::get_cache_size() const
{
    const auto registry = m_registry.read();
    return registry ? registry->modules.size() : 0;
}

std::vector<std::string> ShaderFoundry::get_cached_keys() const
{
    std::vector<std::string> keys;
    if (const auto registry = m_registry.read()) {
        keys.reserve(registry->modules.size());
        for (const auto& [key, _] : registry->modules) {
            keys.push_back(key);
        }
    }
    return keys;
}

void ShaderFoundry::cleanup_shader_modules()
{
    auto device = get_device();

    if (const auto registry = m_registry.read()) {
        for (const auto& [key, shader_module] : registry->modules) {
            if (shader_module) {
                shader_module->cleanup(device);
            }
        }

        for (const auto& [id, state] : registry->shaders) {
            if (state.module) {
                state.module->cleanup(device);
            }
        }
    }

    m_registry.reset();

    MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Cleaned up shader modules");
}

//==============================================================================
// Hot-Reload Support
//==============================================================================

void ShaderFoundry::invalidate_cache(const std::string& cache_key)
{
    if (m_registry.update([&cache_key](ShaderRegistry& registry) { return registry.modules.erase(cache_key); })) {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Invalidated shader cache: {}", cache_key);
    }
}

void ShaderFoundry::clear_cache()
{
    m_registry.update([](ShaderRegistry& registry) { registry.modules.clear(); });
    MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Cleared shader cache");
}

std::shared_ptr<Core::VKShaderModule> ShaderFoundry::hot_reload(const std::string& filepath)
{
    invalidate_cache(filepath);
    return compile_from_file(filepath);
}

//==============================================================================
// Configuration
//==============================================================================

void ShaderFoundry::set_config(const ShaderCompilerConfig& config)
{
    m_config = config;
    append_default_include_directories(m_config);
    MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Updated shader compiler configuration");
}

void ShaderFoundry::add_include_directory(const std::string& directory)
{
    m_config.include_directories.push_back(directory);
}

void ShaderFoundry::add_define(const std::string& name, const std::string& value)
{
    m_config.defines[name] = value;
}

//==============================================================================
// Descriptor Management
//==============================================================================

DescriptorSetID ShaderFoundry::allocate_descriptor_set(vk::DescriptorSetLayout layout)
{
    const DescriptorSetID id = m_next_descriptor_set_id++;
    Memory::put_in(m_descriptor_sets, id,
        DescriptorSetState { .descriptor_set = m_global_descriptor_manager->allocate_set(get_device(), layout) });
    return id;
}

void ShaderFoundry::update_descriptor_buffer(
    DescriptorSetID descriptor_set_id,
    uint32_t binding,
    vk::DescriptorType type,
    vk::Buffer buffer,
    size_t offset,
    size_t size)
{
    const auto state = Memory::find_in(m_descriptor_sets, descriptor_set_id);
    if (!state) {
        return;
    }

    vk::DescriptorBufferInfo buffer_info;
    buffer_info.buffer = buffer;
    buffer_info.offset = offset;
    buffer_info.range = size;

    vk::WriteDescriptorSet write;
    write.dstSet = state->descriptor_set;
    write.dstBinding = binding;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    write.descriptorType = type;
    write.pBufferInfo = &buffer_info;

    get_device().updateDescriptorSets(1, &write, 0, nullptr);
}

void ShaderFoundry::update_descriptor_buffers(std::span<const DescriptorBufferWrite> writes)
{
    if (writes.empty()) {
        return;
    }

    std::vector<vk::DescriptorBufferInfo> buffer_infos;
    buffer_infos.reserve(writes.size());
    std::vector<vk::WriteDescriptorSet> descriptor_writes;
    descriptor_writes.reserve(writes.size());

    for (const auto& w : writes) {
        const auto state = Memory::find_in(m_descriptor_sets, w.descriptor_set_id);
        if (!state) {
            continue;
        }

        buffer_infos.emplace_back(w.buffer, w.offset, w.size);

        vk::WriteDescriptorSet write;
        write.dstSet = state->descriptor_set;
        write.dstBinding = w.binding;
        write.dstArrayElement = 0;
        write.descriptorCount = 1;
        write.descriptorType = w.type;
        write.pBufferInfo = &buffer_infos.back();
        descriptor_writes.push_back(write);
    }

    if (!descriptor_writes.empty()) {
        get_device().updateDescriptorSets(
            static_cast<uint32_t>(descriptor_writes.size()), descriptor_writes.data(), 0, nullptr);
    }
}

void ShaderFoundry::update_descriptor_image(
    DescriptorSetID descriptor_set_id,
    uint32_t binding,
    vk::ImageView image_view,
    vk::Sampler sampler,
    vk::ImageLayout layout,
    uint32_t array_element)
{
    const auto state = Memory::find_in(m_descriptor_sets, descriptor_set_id);
    if (!state) {
        return;
    }

    vk::DescriptorImageInfo image_info;
    image_info.imageView = image_view;
    image_info.sampler = sampler;
    image_info.imageLayout = layout;

    vk::WriteDescriptorSet write;
    write.dstSet = state->descriptor_set;
    write.dstBinding = binding;
    write.dstArrayElement = array_element;
    write.descriptorCount = 1;
    write.descriptorType = vk::DescriptorType::eCombinedImageSampler;
    write.pImageInfo = &image_info;

    get_device().updateDescriptorSets(1, &write, 0, nullptr);
}

void ShaderFoundry::update_descriptor_storage_image(
    DescriptorSetID descriptor_set_id,
    uint32_t binding,
    vk::ImageView image_view,
    vk::ImageLayout layout)
{
    const auto state = Memory::find_in(m_descriptor_sets, descriptor_set_id);
    if (!state) {
        return;
    }

    vk::DescriptorImageInfo image_info;
    image_info.imageView = image_view;
    image_info.imageLayout = layout;

    vk::WriteDescriptorSet write;
    write.dstSet = state->descriptor_set;
    write.dstBinding = binding;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    write.descriptorType = vk::DescriptorType::eStorageImage;
    write.pImageInfo = &image_info;

    get_device().updateDescriptorSets(1, &write, 0, nullptr);
}

void ShaderFoundry::update_descriptor_images(std::span<const DescriptorImageWrite> writes)
{
    if (writes.empty()) {
        return;
    }

    std::vector<vk::DescriptorImageInfo> image_infos;
    image_infos.reserve(writes.size());
    std::vector<vk::WriteDescriptorSet> descriptor_writes;
    descriptor_writes.reserve(writes.size());

    for (const auto& w : writes) {
        const auto state = Memory::find_in(m_descriptor_sets, w.descriptor_set_id);
        if (!state) {
            continue;
        }

        vk::DescriptorImageInfo info;
        info.imageView = w.image_view;
        info.sampler = w.sampler;
        info.imageLayout = w.layout;
        image_infos.push_back(info);

        vk::WriteDescriptorSet write;
        write.dstSet = state->descriptor_set;
        write.dstBinding = w.binding;
        write.dstArrayElement = 0;
        write.descriptorCount = 1;
        write.descriptorType = w.type;
        write.pImageInfo = &image_infos.back();
        descriptor_writes.push_back(write);
    }

    if (!descriptor_writes.empty()) {
        get_device().updateDescriptorSets(
            static_cast<uint32_t>(descriptor_writes.size()), descriptor_writes.data(), 0, nullptr);
    }
}

vk::DescriptorSet ShaderFoundry::get_descriptor_set(DescriptorSetID descriptor_set_id)
{
    const auto state = Memory::find_in(m_descriptor_sets, descriptor_set_id);
    if (!state) {
        error<std::invalid_argument>(
            Journal::Component::Portal,
            Journal::Context::ShaderCompilation,
            std::source_location::current(),
            "Invalid DescriptorSetID: {}", descriptor_set_id);
    }
    return state->descriptor_set;
}

void ShaderFoundry::cleanup_descriptor_resources()
{
    auto device = get_device();

    m_descriptor_sets.reset();

    if (m_global_descriptor_manager) {
        m_global_descriptor_manager->cleanup(device);
        m_global_descriptor_manager.reset();
    }

    MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Cleaned up descriptor resources");
}

//==============================================================================
// Command Recording
//==============================================================================

CommandBufferID ShaderFoundry::begin_commands(CommandBufferType type)
{
    auto& cmd_manager = m_backend->get_command_manager();

    collect_retired_commands();

    auto state = std::make_shared<CommandBufferState>();
    state->cmd = (type == CommandBufferType::COMPUTE)
        ? cmd_manager.begin_single_time_commands_compute()
        : cmd_manager.begin_single_time_commands();
    state->type = type;
    state->is_active = true;

    return add_command(std::move(state));
}

CommandBufferID ShaderFoundry::begin_secondary_commands(
    vk::Format color_format,
    vk::Format depth_format)
{
    return begin_secondary_commands(std::span<const vk::Format> { &color_format, 1 }, depth_format);
}

CommandBufferID ShaderFoundry::begin_secondary_commands(
    std::span<const vk::Format> color_formats,
    vk::Format depth_format)
{
    auto& cmd_manager = m_backend->get_command_manager();

    collect_retired_commands();

    vk::CommandBuffer cmd = cmd_manager.allocate_command_buffer(vk::CommandBufferLevel::eSecondary);

    vk::CommandBufferInheritanceRenderingInfo inheritance_rendering;
    inheritance_rendering.colorAttachmentCount = static_cast<uint32_t>(color_formats.size());
    inheritance_rendering.pColorAttachmentFormats = color_formats.data();
    inheritance_rendering.depthAttachmentFormat = depth_format;
    inheritance_rendering.rasterizationSamples = vk::SampleCountFlagBits::e1;

    vk::CommandBufferInheritanceInfo inheritance_info;
    inheritance_info.pNext = &inheritance_rendering;

    vk::CommandBufferBeginInfo begin_info;
    begin_info.flags = vk::CommandBufferUsageFlagBits::eRenderPassContinue | vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
    begin_info.pInheritanceInfo = &inheritance_info;

    cmd.begin(begin_info);

    auto state = std::make_shared<CommandBufferState>();
    state->cmd = cmd;
    state->type = CommandBufferType::GRAPHICS;
    state->level = CommandBufferLevel::SECONDARY;
    state->is_active = true;

    return add_command(std::move(state));
}

vk::CommandBuffer ShaderFoundry::get_command_buffer(CommandBufferID cmd_id)
{
    const auto state = find_command(cmd_id);
    return state ? state->cmd : vk::CommandBuffer {};
}

std::shared_ptr<ShaderFoundry::CommandBufferState> ShaderFoundry::find_command(CommandBufferID cmd_id) const
{
    return Memory::find_in(m_command_buffers, cmd_id).value_or(nullptr);
}

CommandBufferID ShaderFoundry::add_command(std::shared_ptr<CommandBufferState> state)
{
    const CommandBufferID id = m_next_command_id++;
    Memory::put_in(m_command_buffers, id, state);
    return id;
}

bool ShaderFoundry::end_commands(CommandBufferID cmd_id)
{
    const auto state = find_command(cmd_id);
    if (!state || !state->is_active) {
        return false;
    }

    state->cmd.end();
    state->is_active = false;
    return true;
}

void ShaderFoundry::free_all_command_buffers()
{
    if (!m_backend || !s_initialized) {
        return;
    }

    auto& cmd_manager = m_backend->get_command_manager();
    auto device = get_device();
    device.waitIdle();

    if (const auto commands = m_command_buffers.read()) {
        for (const auto& [id, state] : *commands) {
            if (state->is_active) {
                cmd_manager.free_command_buffer(state->cmd);
            }
            if (state->timestamp_pool) {
                device.destroyQueryPool(state->timestamp_pool);
                state->timestamp_pool = nullptr;
            }
        }
    }
    m_command_buffers.reset();
    m_retired_commands.drain([](RetiredCommand&) { });

    MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Freed all command buffers");
}

//==============================================================================
// Synchronization
//==============================================================================

void ShaderFoundry::retire_after_submit(std::span<const CommandBufferID> cmd_ids)
{
    std::optional<Core::TimelineSnapshot> completion;
    for (const CommandBufferID cmd_id : cmd_ids) {
        if (!find_command(cmd_id)) {
            continue;
        }
        if (!completion) {
            completion = m_backend->get_command_manager().submitted();
        }
        m_retired_commands.push({ .cmd_id = cmd_id, .completion = *completion });
    }
}

Core::TimelinePoint ShaderFoundry::flush_deferred()
{
    return m_backend->get_command_manager().flush_deferred(m_graphics_queue);
}

void ShaderFoundry::release_after_submit(std::function<void()> release)
{
    if (!is_initialized()) {
        return;
    }

    auto& cmd_manager = m_backend->get_command_manager();
    cmd_manager.retire_resource(std::move(release), cmd_manager.submitted());
}

void ShaderFoundry::wait_submitted()
{
    auto& cmd_manager = m_backend->get_command_manager();
    cmd_manager.wait(cmd_manager.submitted());
}

void ShaderFoundry::hold_until_complete(CommandBufferID cmd_id, SlotLease hold)
{
    if (!hold) {
        return;
    }

    if (const auto state = find_command(cmd_id)) {
        state->holds.push_back(std::move(hold));
    }
}

void ShaderFoundry::hold_image(CommandBufferID cmd_id, const std::shared_ptr<Core::VKImage>& image)
{
    const auto state = find_command(cmd_id);
    if (!state || !state->is_active || !image) {
        return;
    }

    auto allocation = m_backend->get_resource_manager().retain_image_allocation(image);
    if (allocation && std::ranges::find(state->image_holds, allocation) == state->image_holds.end()) {
        state->image_holds.push_back(std::move(allocation));
    }
}

Core::TimelinePoint ShaderFoundry::submit_state(
    const CommandBufferState& state,
    std::span<const vk::SemaphoreSubmitInfo> signals)
{
    const CommandBufferState* const states[] = { &state };
    return submit_states(states, signals);
}

Core::TimelinePoint ShaderFoundry::submit_states(
    std::span<const CommandBufferState* const> states,
    std::span<const vk::SemaphoreSubmitInfo> signals)
{
    vk::Queue queue;
    switch (states.front()->type) {
    case CommandBufferType::GRAPHICS:
        queue = m_graphics_queue;
        break;
    case CommandBufferType::COMPUTE:
        queue = m_compute_queue;
        break;
    case CommandBufferType::TRANSFER:
        queue = m_transfer_queue;
        break;
    }

    std::vector<vk::CommandBuffer> commands;
    commands.reserve(states.size());
    std::vector<vk::SemaphoreSubmitInfo> waits;
    for (const auto* const state : states) {
        commands.push_back(state->cmd);
        if (!state->wait_semaphore) {
            continue;
        }
        const auto same = std::ranges::find(waits, state->wait_semaphore, &vk::SemaphoreSubmitInfo::semaphore);
        if (same == waits.end()) {
            waits.emplace_back(state->wait_semaphore, state->wait_value, state->wait_stage);
        } else {
            same->value = std::max<uint64_t>(same->value, state->wait_value);
            same->stageMask |= state->wait_stage;
        }
    }

    auto& cmd_manager = m_backend->get_command_manager();
    const Core::TimelinePoint point = cmd_manager.submit(queue, commands, waits, signals);
    if (!std::ranges::all_of(states, [](const auto* state) { return state->host_consumed; })) {
        cmd_manager.note_produced(point);
    }
    return point;
}

void ShaderFoundry::wait_on(CommandBufferID cmd_id, Core::TimelinePoint after, vk::PipelineStageFlags2 stage)
{
    const auto state = find_command(cmd_id);
    if (!state || !after) {
        return;
    }

    auto& cmd_manager = m_backend->get_command_manager();
    for (const vk::Queue queue : { m_graphics_queue, m_compute_queue, m_transfer_queue }) {
        if (queue && cmd_manager.timeline_index(queue) == after.timeline) {
            state->wait_semaphore = cmd_manager.get_timeline(queue);
            state->wait_value = after.value;
            state->wait_stage = stage;
            return;
        }
    }
}

void ShaderFoundry::set_host_consumed(CommandBufferID cmd_id)
{
    if (const auto state = find_command(cmd_id)) {
        state->host_consumed = true;
    }
}

uint32_t ShaderFoundry::queue_family(CommandBufferID cmd_id) const
{
    const auto& families = m_backend->get_context().get_queue_families();
    const auto state = find_command(cmd_id);
    if (state && state->type == CommandBufferType::COMPUTE) {
        return families.compute_family.value_or(families.graphics_family.value_or(0));
    }
    if (state && state->type == CommandBufferType::TRANSFER) {
        return families.transfer_family.value_or(families.graphics_family.value_or(0));
    }
    return families.graphics_family.value_or(0);
}

void ShaderFoundry::collect_retired_commands()
{
    if (m_retired_commands.empty()) {
        return;
    }

    const auto& cmd_manager = m_backend->get_command_manager();
    m_retired_commands.sweep(
        [&cmd_manager](RetiredCommand& retired) { return cmd_manager.is_complete(retired.completion); },
        [this](RetiredCommand& retired) { release_command(retired.cmd_id); });
}

void ShaderFoundry::release_command(CommandBufferID cmd_id)
{
    const auto taken = Memory::take_from(m_command_buffers, cmd_id);
    if (!taken) {
        return;
    }

    const auto& state = *taken;
    if (state->timestamp_pool) {
        get_device().destroyQueryPool(state->timestamp_pool);
        state->timestamp_pool = nullptr;
    }

    m_backend->get_command_manager().free_command_buffer(state->cmd);
    state->holds.clear();
    state->image_holds.clear();
}

void ShaderFoundry::submit_and_wait(CommandBufferID cmd_id)
{
    const auto state = find_command(cmd_id);
    if (!state || !state->is_active) {
        return;
    }

    auto& cmd_manager = m_backend->get_command_manager();

    state->cmd.end();

    const Core::TimelinePoint point = submit_state(*state);
    if (!point) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Failed to submit command buffer");
        return;
    }
    cmd_manager.wait(point);

    if (state->timestamp_pool) {
        std::vector<FinishedTimestamp> finished;
        finished.reserve(state->timestamp_queries.size());
        for (const auto& query : state->timestamp_queries) {
            finished.push_back({ cmd_id, resolve_timestamp(*state, query.first, false) });
        }
        m_finished_timestamps.update([&finished](std::vector<FinishedTimestamp>& kept) {
            kept.insert(kept.end(), finished.begin(), finished.end());
            if (kept.size() > k_finished_timestamp_capacity) {
                kept.erase(kept.begin(), kept.end() - static_cast<std::ptrdiff_t>(k_finished_timestamp_capacity));
            }
        });

        get_device().destroyQueryPool(state->timestamp_pool);
        state->timestamp_pool = nullptr;
    }

    cmd_manager.free_command_buffer(state->cmd);

    state->is_active = false;
    Memory::take_from(m_command_buffers, cmd_id);
    state->holds.clear();
    state->image_holds.clear();
}

FenceID ShaderFoundry::submit_async(CommandBufferID cmd_id)
{
    const auto state = find_command(cmd_id);
    if (!state || !state->is_active) {
        return INVALID_FENCE;
    }

    state->cmd.end();

    const FenceID fence_id = m_next_fence_id++;

    const Core::TimelinePoint point = submit_state(*state);
    if (!point) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Failed to submit command buffer");
        return INVALID_FENCE;
    }

    Memory::put_in(m_fences, fence_id, FenceState { .point = point, .cmd_id = cmd_id });
    state->is_active = false;

    return fence_id;
}

FenceID ShaderFoundry::submit_async(std::span<const CommandBufferID> cmd_ids)
{
    std::vector<std::shared_ptr<CommandBufferState>> held;
    std::vector<const CommandBufferState*> states;
    held.reserve(cmd_ids.size());
    states.reserve(cmd_ids.size());
    for (const CommandBufferID cmd_id : cmd_ids) {
        auto state = find_command(cmd_id);
        if (!state || !state->is_active || (!states.empty() && state->type != states.front()->type)) {
            return INVALID_FENCE;
        }
        states.push_back(state.get());
        held.push_back(std::move(state));
    }
    if (held.empty()) {
        return INVALID_FENCE;
    }

    for (const auto& state : held) {
        state->cmd.end();
        state->is_active = false;
    }

    const Core::TimelinePoint point = submit_states(states, {});
    if (!point) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Failed to submit {} command buffers", cmd_ids.size());
        retire_after_submit(cmd_ids);
        return INVALID_FENCE;
    }

    for (const CommandBufferID cmd_id : cmd_ids.first(cmd_ids.size() - 1)) {
        m_retired_commands.push({ .cmd_id = cmd_id, .completion = point });
    }

    const FenceID fence_id = m_next_fence_id++;
    Memory::put_in(m_fences, fence_id, FenceState { .point = point, .cmd_id = cmd_ids.back() });
    return fence_id;
}

SemaphoreID ShaderFoundry::submit_with_signal(CommandBufferID cmd_id)
{
    const auto state = find_command(cmd_id);
    if (!state || !state->is_active) {
        return INVALID_SEMAPHORE;
    }

    state->cmd.end();

    const SemaphoreID semaphore_id = m_next_semaphore_id++;

    vk::SemaphoreCreateInfo semaphore_info;
    const vk::Semaphore semaphore = get_device().createSemaphore(semaphore_info);
    Memory::put_in(m_semaphores, semaphore_id, SemaphoreState { .semaphore = semaphore });

    const vk::SemaphoreSubmitInfo signal_info {
        semaphore, 0, vk::PipelineStageFlagBits2::eAllCommands
    };

    if (!submit_state(*state, std::span { &signal_info, 1 })) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Failed to submit command buffer");
        return INVALID_SEMAPHORE;
    }

    state->is_active = false;

    return semaphore_id;
}

void ShaderFoundry::wait_for_fence(FenceID fence_id)
{
    if (const auto fence = Memory::find_in(m_fences, fence_id)) {
        m_backend->get_command_manager().wait(fence->point);
    }
}

Core::TimelinePoint ShaderFoundry::fence_point(FenceID fence_id) const
{
    const auto fence = Memory::find_in(m_fences, fence_id);
    return fence ? fence->point : Core::TimelinePoint {};
}

void ShaderFoundry::wait_for(Core::TimelinePoint point) const
{
    if (point && is_initialized()) {
        m_backend->get_command_manager().wait(point);
    }
}

bool ShaderFoundry::is_complete(Core::TimelinePoint point) const
{
    return !point || !is_initialized() || m_backend->get_command_manager().is_complete(point);
}

void ShaderFoundry::wait_for_fences(const std::vector<FenceID>& fence_ids)
{
    Core::TimelineSnapshot latest;
    if (const auto fences = m_fences.read()) {
        for (auto fence_id : fence_ids) {
            const auto it = fences->find(fence_id);
            if (it != fences->end() && it->second.point.timeline < Core::k_max_timelines) {
                auto& value = latest.values[it->second.point.timeline];
                value = std::max(value, it->second.point.value);
            }
        }
    }

    m_backend->get_command_manager().wait(latest);
}

void ShaderFoundry::release_fence(FenceID fence_id)
{
    if (fence_id == INVALID_FENCE)
        return;

    const auto fence = Memory::take_from(m_fences, fence_id);
    if (!fence || fence->cmd_id == INVALID_COMMAND_BUFFER) {
        return;
    }

    const auto taken = Memory::take_from(m_command_buffers, fence->cmd_id);
    if (!taken) {
        return;
    }

    const auto& state = *taken;
    auto& cmd_manager = m_backend->get_command_manager();
    cmd_manager.retire(state->cmd, fence->point);
    if (state->timestamp_pool) {
        cmd_manager.retire_resource(
            [device = get_device(), pool = state->timestamp_pool] { device.destroyQueryPool(pool); },
            fence->point);
        state->timestamp_pool = nullptr;
    }
    if (!state->holds.empty()) {
        cmd_manager.retire_resource(
            [holds = std::make_shared<std::vector<SlotLease>>(std::move(state->holds))] { },
            fence->point);
    }
    if (!state->image_holds.empty()) {
        cmd_manager.retire_resource(
            [held = std::move(state->image_holds)] { }, fence->point);
    }
}

bool ShaderFoundry::is_fence_signaled(FenceID fence_id)
{
    const auto fence = Memory::find_in(m_fences, fence_id);
    return fence && m_backend->get_command_manager().is_complete(fence->point);
}

CommandBufferID ShaderFoundry::begin_commands_with_wait(
    CommandBufferType type,
    SemaphoreID wait_semaphore,
    vk::PipelineStageFlags2 wait_stage)
{
    const auto semaphore = Memory::find_in(m_semaphores, wait_semaphore);
    if (!semaphore) {
        return INVALID_COMMAND_BUFFER;
    }

    const CommandBufferID id = begin_commands(type);

    if (const auto state = find_command(id)) {
        state->wait_semaphore = semaphore->semaphore;
        state->wait_stage = wait_stage;
    }

    return id;
}

vk::Semaphore ShaderFoundry::get_semaphore_handle(SemaphoreID semaphore_id)
{
    const auto semaphore = Memory::find_in(m_semaphores, semaphore_id);
    return semaphore ? semaphore->semaphore : vk::Semaphore {};
}

void ShaderFoundry::cleanup_sync_objects()
{
    auto device = get_device();

    m_fences.reset();

    if (const auto semaphores = m_semaphores.read()) {
        for (const auto& [id, state] : *semaphores) {
            if (state.semaphore) {
                device.destroySemaphore(state.semaphore);
            }
        }
    }
    m_semaphores.reset();

    MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Cleaned up sync objects");
}

//==============================================================================
// Memory Barriers
//==============================================================================

void ShaderFoundry::buffer_barrier(
    CommandBufferID cmd_id,
    vk::Buffer buffer,
    vk::AccessFlags2 src_access,
    vk::AccessFlags2 dst_access,
    vk::PipelineStageFlags2 src_stage,
    vk::PipelineStageFlags2 dst_stage)
{
    buffer_barrier(cmd_id, buffer, src_access, dst_access, src_stage, dst_stage,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
}

void ShaderFoundry::buffer_barrier(
    CommandBufferID cmd_id,
    vk::Buffer buffer,
    vk::AccessFlags2 src_access,
    vk::AccessFlags2 dst_access,
    vk::PipelineStageFlags2 src_stage,
    vk::PipelineStageFlags2 dst_stage,
    uint32_t src_family,
    uint32_t dst_family)
{
    const auto state = find_command(cmd_id);
    if (!state) {
        return;
    }

    vk::BufferMemoryBarrier2 barrier;
    barrier.srcStageMask = src_stage;
    barrier.srcAccessMask = src_access;
    barrier.dstStageMask = dst_stage;
    barrier.dstAccessMask = dst_access;
    barrier.srcQueueFamilyIndex = src_family == dst_family ? VK_QUEUE_FAMILY_IGNORED : src_family;
    barrier.dstQueueFamilyIndex = src_family == dst_family ? VK_QUEUE_FAMILY_IGNORED : dst_family;
    barrier.buffer = buffer;
    barrier.offset = 0;
    barrier.size = VK_WHOLE_SIZE;

    vk::DependencyInfo dependency;
    dependency.bufferMemoryBarrierCount = 1;
    dependency.pBufferMemoryBarriers = &barrier;

    state->cmd.pipelineBarrier2(dependency);
}

void ShaderFoundry::memory_barrier(
    CommandBufferID cmd_id,
    vk::AccessFlags2 src_access,
    vk::AccessFlags2 dst_access,
    vk::PipelineStageFlags2 src_stage,
    vk::PipelineStageFlags2 dst_stage)
{
    const auto state = find_command(cmd_id);
    if (!state) {
        return;
    }

    vk::MemoryBarrier2 barrier;
    barrier.srcStageMask = src_stage;
    barrier.srcAccessMask = src_access;
    barrier.dstStageMask = dst_stage;
    barrier.dstAccessMask = dst_access;

    vk::DependencyInfo dependency;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;

    state->cmd.pipelineBarrier2(dependency);
}

void ShaderFoundry::image_barrier(
    CommandBufferID cmd_id,
    vk::Image image,
    vk::ImageLayout old_layout,
    vk::ImageLayout new_layout,
    vk::AccessFlags2 src_access,
    vk::AccessFlags2 dst_access,
    vk::PipelineStageFlags2 src_stage,
    vk::PipelineStageFlags2 dst_stage)
{
    const auto state = find_command(cmd_id);
    if (!state) {
        return;
    }

    vk::ImageMemoryBarrier2 barrier;
    barrier.srcStageMask = src_stage;
    barrier.srcAccessMask = src_access;
    barrier.dstStageMask = dst_stage;
    barrier.dstAccessMask = dst_access;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;

    vk::DependencyInfo dependency;
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;

    state->cmd.pipelineBarrier2(dependency);
}

//==============================================================================
// Queue Management
//==============================================================================

vk::Queue ShaderFoundry::get_graphics_queue() const { return m_graphics_queue; }
vk::Queue ShaderFoundry::get_compute_queue() const { return m_compute_queue; }
vk::Queue ShaderFoundry::get_transfer_queue() const { return m_transfer_queue; }

//==============================================================================
// Profiling
//==============================================================================

void ShaderFoundry::begin_timestamp(CommandBufferID cmd_id, const std::string& label)
{
    const auto state = find_command(cmd_id);
    if (!state) {
        return;
    }

    if (!state->timestamp_pool) {
        vk::QueryPoolCreateInfo pool_info;
        pool_info.queryType = vk::QueryType::eTimestamp;
        pool_info.queryCount = 128;
        state->timestamp_pool = get_device().createQueryPool(pool_info);
    }

    auto query_index = static_cast<uint32_t>(state->timestamp_queries.size() * 2);
    state->timestamp_queries[label] = query_index;

    state->cmd.resetQueryPool(state->timestamp_pool, query_index, 2);
    state->cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eNone, state->timestamp_pool, query_index);
}

void ShaderFoundry::end_timestamp(CommandBufferID cmd_id, const std::string& label)
{
    const auto state = find_command(cmd_id);
    if (!state) {
        return;
    }

    auto query_it = state->timestamp_queries.find(label);
    if (query_it == state->timestamp_queries.end()) {
        return;
    }

    uint32_t query_index = query_it->second;
    state->cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, state->timestamp_pool, query_index + 1);
}

ShaderFoundry::TimestampResult ShaderFoundry::get_timestamp_result(CommandBufferID cmd_id, const std::string& label)
{
    if (const auto state = find_command(cmd_id)) {
        return resolve_timestamp(*state, label, true);
    }

    if (const auto finished = m_finished_timestamps.read()) {
        for (auto it = finished->rbegin(); it != finished->rend(); ++it) {
            if (it->cmd_id == cmd_id && it->result.label == label) {
                return it->result;
            }
        }
    }

    return { .label = label, .duration_ns = 0, .valid = false };
}

ShaderFoundry::TimestampResult ShaderFoundry::resolve_timestamp(const CommandBufferState& state, const std::string& label, bool wait)
{
    auto query_it = state.timestamp_queries.find(label);
    if (query_it == state.timestamp_queries.end() || !state.timestamp_pool) {
        return { .label = label, .duration_ns = 0, .valid = false };
    }

    uint32_t query_index = query_it->second;
    uint64_t timestamps[2];

    vk::QueryResultFlags flags = vk::QueryResultFlagBits::e64;
    if (wait) {
        flags |= vk::QueryResultFlagBits::eWait;
    }

    auto result = get_device().getQueryPoolResults(
        state.timestamp_pool,
        query_index,
        2,
        sizeof(timestamps),
        timestamps,
        sizeof(uint64_t),
        flags);

    if (result != vk::Result::eSuccess) {
        return { .label = label, .duration_ns = 0, .valid = false };
    }

    auto props = m_backend->get_context().get_physical_device().getProperties();
    float timestamp_period = props.limits.timestampPeriod;

    auto duration_ns = static_cast<uint64_t>((timestamps[1] - timestamps[0]) * timestamp_period);

    return { .label = label, .duration_ns = duration_ns, .valid = true };
}

//==============================================================================
// Internal Access
//==============================================================================

std::shared_ptr<Core::VKShaderModule> ShaderFoundry::get_vk_shader_module(ShaderID shader_id)
{
    const auto shader = ShaderFoundry::instance().find_shader(shader_id);
    return shader ? shader->module : nullptr;
}

//==============================================================================
// Utilities
//==============================================================================

vk::ShaderStageFlagBits ShaderFoundry::to_vulkan_stage(ShaderStage stage)
{
    switch (stage) {
    case ShaderStage::COMPUTE:
        return vk::ShaderStageFlagBits::eCompute;
    case ShaderStage::VERTEX:
        return vk::ShaderStageFlagBits::eVertex;
    case ShaderStage::FRAGMENT:
        return vk::ShaderStageFlagBits::eFragment;
    case ShaderStage::GEOMETRY:
        return vk::ShaderStageFlagBits::eGeometry;
    case ShaderStage::TESS_CONTROL:
        return vk::ShaderStageFlagBits::eTessellationControl;
    case ShaderStage::TESS_EVALUATION:
        return vk::ShaderStageFlagBits::eTessellationEvaluation;
    case ShaderStage::MESH:
        return vk::ShaderStageFlagBits::eMeshEXT;
    case ShaderStage::TASK:
        return vk::ShaderStageFlagBits::eTaskEXT;
    default:
        return vk::ShaderStageFlagBits::eCompute;
    }
}

std::optional<ShaderStage> ShaderFoundry::detect_stage_from_extension(const std::string& filepath)
{
    auto vk_stage = Core::VKShaderModule::detect_stage_from_extension(filepath);
    if (!vk_stage.has_value()) {
        return std::nullopt;
    }

    switch (*vk_stage) {
    case vk::ShaderStageFlagBits::eCompute:
        return ShaderStage::COMPUTE;
    case vk::ShaderStageFlagBits::eVertex:
        return ShaderStage::VERTEX;
    case vk::ShaderStageFlagBits::eFragment:
        return ShaderStage::FRAGMENT;
    case vk::ShaderStageFlagBits::eGeometry:
        return ShaderStage::GEOMETRY;
    case vk::ShaderStageFlagBits::eTessellationControl:
        return ShaderStage::TESS_CONTROL;
    case vk::ShaderStageFlagBits::eTessellationEvaluation:
        return ShaderStage::TESS_EVALUATION;
    case vk::ShaderStageFlagBits::eMeshEXT:
        return ShaderStage::MESH;
    case vk::ShaderStageFlagBits::eTaskEXT:
        return ShaderStage::TASK;
    default:
        return std::nullopt;
    }
}

//==============================================================================
// Private Helpers
//==============================================================================

std::shared_ptr<Core::VKShaderModule> ShaderFoundry::create_shader_module()
{
    /** Cleans the module up when its last holder lets go, whichever thread that is. */
    auto module = std::shared_ptr<Core::VKShaderModule>(new Core::VKShaderModule(), [](Core::VKShaderModule* released) {
        if (s_initialized) {
            released->cleanup(ShaderFoundry::instance().get_device());
        }
        delete released;
    });
    module->set_preserve_spirv(true);
    return module;
}

vk::Device ShaderFoundry::get_device() const
{
    return m_backend->get_context().get_device();
}

vk::PhysicalDevice ShaderFoundry::get_physical_device() const
{
    return m_backend->get_context().get_physical_device();
}

} // namespace MayaFlux::Portal::Graphics
