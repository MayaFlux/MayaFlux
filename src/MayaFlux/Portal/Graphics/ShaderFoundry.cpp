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

    if (!m_command_buffers.empty()) {
        const auto unreleased = std::ranges::count_if(m_command_buffers, [this](const auto& entry) {
            return std::ranges::none_of(m_retired_commands, [&entry](const RetiredCommand& retired) {
                return retired.cmd_id == entry.first;
            });
        });
        if (unreleased > 0) {
            MF_WARN(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "{} command buffers still exist during shutdown - freeing now",
                unreleased);
        }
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

    auto it = m_shader_cache.find(filepath);
    if (it != m_shader_cache.end()) {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Using cached shader: {}", filepath);
        return it->second;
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

    m_shader_cache[filepath] = shader;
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
    auto it = m_shader_cache.find(cache_key);
    if (it != m_shader_cache.end()) {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Using cached shader: {}", cache_key);
        return it->second;
    }

    auto shader = compile_from_source(source, stage, entry_point);
    if (!shader) {
        return nullptr;
    }

    m_shader_cache[cache_key] = shader;
    return shader;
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

    auto it = m_shader_cache.find(spirv_path);
    if (it != m_shader_cache.end()) {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Using cached SPIR-V shader: {}", spirv_path);
        return it->second;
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

    m_shader_cache[spirv_path] = shader;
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

    std::string cache_key;
    if (source_type == DetectedSourceType::FILE_GLSL || source_type == DetectedSourceType::FILE_SPIRV) {
        cache_key = content;
    } else {
        cache_key = generate_source_cache_key(content, stage.value_or(ShaderStage::COMPUTE));
    }

    auto id_it = m_shader_filepath_cache.find(cache_key);
    if (id_it != m_shader_filepath_cache.end()) {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Using cached shader ID for: {}", cache_key);
        retain_shader(id_it->second);
        return id_it->second;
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

    ShaderID id = m_next_shader_id++;

    ShaderState& state = m_shaders[id];
    state.module = shader_module;
    state.filepath = cache_key;
    state.stage = *stage;
    state.entry_point = entry_point;

    m_shader_filepath_cache[cache_key] = id;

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

        auto kernel_id_it = m_shader_filepath_cache.find(key);
        if (kernel_id_it != m_shader_filepath_cache.end()) {
            MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "Using cached kernel shader: {}", key);
            retain_shader(kernel_id_it->second);
            return kernel_id_it->second;
        }

        auto module = compile_from_source_cached(glsl, ShaderStage::COMPUTE, key);
        if (!module) {
            MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
                "Failed to compile kernel shader");
            return INVALID_SHADER;
        }
        const ShaderID id = m_next_shader_id++;
        auto& state = m_shaders[id];
        state.module = module;
        state.filepath = key;
        state.stage = ShaderStage::COMPUTE;
        state.entry_point = "main";
        m_shader_filepath_cache[key] = id;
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

    auto id_it = m_shader_filepath_cache.find(key);
    if (id_it != m_shader_filepath_cache.end()) {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Using cached generated shader: {}", key);
        retain_shader(id_it->second);
        return id_it->second;
    }

    auto module = compile_from_spirv_asm(asm_text, ShaderStage::COMPUTE);
    if (!module) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Failed to compile generated shader (key: {})", key);
        return INVALID_SHADER;
    }

    const ShaderID id = m_next_shader_id++;
    auto& state = m_shaders[id];
    state.module = module;
    state.filepath = key;
    state.stage = ShaderStage::COMPUTE;
    state.entry_point = "main";

    m_shader_filepath_cache[key] = id;

    MF_INFO(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Compiled generated shader (ID: {}, key: {})", id, key);

    return id;
}

ShaderID ShaderFoundry::load_fragment_pass(ShaderID source, FragmentPass pass, uint32_t depth_binding)
{
    const auto found = m_shaders.find(source);
    if (found == m_shaders.end() || found->second.stage != ShaderStage::FRAGMENT) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Shader {} is not a loaded fragment shader", source);
        return INVALID_SHADER;
    }

    const std::string key = "pass_" + std::to_string(source) + "_"
        + std::to_string(static_cast<int>(pass)) + "_" + std::to_string(depth_binding);
    if (const auto cached = m_shader_filepath_cache.find(key); cached != m_shader_filepath_cache.end()) {
        retain_shader(cached->second);
        return cached->second;
    }

    const std::string entry_point = found->second.entry_point;
    const auto code = rewrite_fragment(found->second.module->get_spirv(), entry_point, pass, depth_binding);
    if (!code) {
        MF_WARN(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Fragment shader '{}' cannot take pass {}", found->second.filepath, static_cast<int>(pass));
        return INVALID_SHADER;
    }

    auto module = create_shader_module();
    if (!module->create_from_spirv(get_device(), *code, vk::ShaderStageFlagBits::eFragment,
            entry_point, m_config.enable_reflection)) {
        return INVALID_SHADER;
    }

    const ShaderID id = m_next_shader_id++;
    auto& state = m_shaders[id];
    state.module = module;
    state.filepath = key;
    state.stage = ShaderStage::FRAGMENT;
    state.entry_point = entry_point;
    m_shader_filepath_cache[key] = id;
    return id;
}

std::optional<std::filesystem::path> ShaderFoundry::resolve_shader_path(const std::string& filepath) const
{
    namespace fs = std::filesystem;

    fs::path path(filepath);
    std::error_code ec;

    if (path.is_absolute() || fs::exists(path, ec)) {
        return path;
    }

    std::vector<std::string> user_paths;

#ifdef MAYAFLUX_PROJECT_SHADER_DIR
    user_paths.emplace_back(MAYAFLUX_PROJECT_SHADER_DIR);
#endif

    user_paths.insert(user_paths.end(),
        { "./shaders", "./data/shaders", "../shaders", "../data/shaders", "data/shaders" });

    if (std::string_view(Config::SHADER_EXAMPLE_DIR).length() > 0) {
        user_paths.emplace_back(Config::SHADER_EXAMPLE_DIR);
    }

    const std::vector<std::string> library_paths = {
        Config::SHADER_BUILD_OUTPUT_DIR,
        Config::SHADER_INSTALL_DIR,
        Config::SHADER_SOURCE_DIR
    };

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
    invalidate_cache(filepath);
    m_shader_filepath_cache.erase(filepath);
    return load_shader(filepath);
}

void ShaderFoundry::retain_shader(ShaderID shader_id)
{
    if (const auto it = m_shaders.find(shader_id); it != m_shaders.end())
        ++it->second.holders;
}

void ShaderFoundry::destroy_shader(ShaderID shader_id)
{
    const auto it = m_shaders.find(shader_id);
    if (it == m_shaders.end() || --it->second.holders > 0)
        return;

    if (const auto cached = m_shader_filepath_cache.find(it->second.filepath);
        cached != m_shader_filepath_cache.end() && cached->second == shader_id) {
        m_shader_filepath_cache.erase(cached);
        m_shader_cache.erase(it->second.filepath);
    }
    if (it->second.module) {
        it->second.module->cleanup(get_device());
    }
    m_shaders.erase(it);
}

//==============================================================================
// Shader Introspection
//==============================================================================

ShaderReflectionInfo ShaderFoundry::get_shader_reflection(ShaderID shader_id)
{
    auto it = m_shaders.find(shader_id);
    if (it == m_shaders.end()) {
        return {};
    }

    const auto& reflection = it->second.module->get_reflection();

    ShaderReflectionInfo info;
    info.stage = it->second.stage;
    info.entry_point = it->second.entry_point;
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

    auto it = m_shaders.find(shader_id);
    if (it == m_shaders.end()) {
        return bindings;
    }

    for (const auto& binding : it->second.module->get_active_bindings()) {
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
    auto it = m_shaders.find(shader_id);
    if (it != m_shaders.end()) {
        return it->second.stage;
    }
    return ShaderStage::COMPUTE;
}

std::string ShaderFoundry::get_shader_entry_point(ShaderID shader_id)
{
    auto it = m_shaders.find(shader_id);
    if (it != m_shaders.end()) {
        return it->second.entry_point;
    }
    return "main";
}

bool ShaderFoundry::is_cached(const std::string& cache_key) const
{
    return m_shader_cache.find(cache_key) != m_shader_cache.end();
}

std::vector<std::string> ShaderFoundry::get_cached_keys() const
{
    std::vector<std::string> keys;
    keys.reserve(m_shader_cache.size());
    for (const auto& [key, _] : m_shader_cache) {
        keys.push_back(key);
    }
    return keys;
}

void ShaderFoundry::cleanup_shader_modules()
{
    auto device = get_device();

    for (auto& [key, shader_module] : m_shader_cache) {
        if (shader_module) {
            shader_module->cleanup(device);
        }
    }

    for (auto& [id, state] : m_shaders) {
        if (state.module) {
            state.module->cleanup(device);
        }
    }

    m_shader_cache.clear();
    m_shaders.clear();
    m_shader_filepath_cache.clear();

    MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
        "Cleaned up shader modules");
}

//==============================================================================
// Hot-Reload Support
//==============================================================================

void ShaderFoundry::invalidate_cache(const std::string& cache_key)
{
    auto it = m_shader_cache.find(cache_key);
    if (it != m_shader_cache.end()) {
        m_shader_cache.erase(it);
        MF_DEBUG(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Invalidated shader cache: {}", cache_key);
    }
}

void ShaderFoundry::clear_cache()
{
    m_shader_cache.clear();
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
    DescriptorSetID id = m_next_descriptor_set_id++;

    DescriptorSetState& state = m_descriptor_sets[id];
    state.descriptor_set = m_global_descriptor_manager->allocate_set(get_device(), layout);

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
    auto it = m_descriptor_sets.find(descriptor_set_id);
    if (it == m_descriptor_sets.end()) {
        return;
    }

    vk::DescriptorBufferInfo buffer_info;
    buffer_info.buffer = buffer;
    buffer_info.offset = offset;
    buffer_info.range = size;

    vk::WriteDescriptorSet write;
    write.dstSet = it->second.descriptor_set;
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
        auto it = m_descriptor_sets.find(w.descriptor_set_id);
        if (it == m_descriptor_sets.end()) {
            continue;
        }

        buffer_infos.emplace_back(w.buffer, w.offset, w.size);

        vk::WriteDescriptorSet write;
        write.dstSet = it->second.descriptor_set;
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
    auto it = m_descriptor_sets.find(descriptor_set_id);
    if (it == m_descriptor_sets.end()) {
        return;
    }

    vk::DescriptorImageInfo image_info;
    image_info.imageView = image_view;
    image_info.sampler = sampler;
    image_info.imageLayout = layout;

    vk::WriteDescriptorSet write;
    write.dstSet = it->second.descriptor_set;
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
    auto it = m_descriptor_sets.find(descriptor_set_id);
    if (it == m_descriptor_sets.end()) {
        return;
    }

    vk::DescriptorImageInfo image_info;
    image_info.imageView = image_view;
    image_info.imageLayout = layout;

    vk::WriteDescriptorSet write;
    write.dstSet = it->second.descriptor_set;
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
        auto it = m_descriptor_sets.find(w.descriptor_set_id);
        if (it == m_descriptor_sets.end()) {
            continue;
        }

        vk::DescriptorImageInfo info;
        info.imageView = w.image_view;
        info.sampler = w.sampler;
        info.imageLayout = w.layout;
        image_infos.push_back(info);

        vk::WriteDescriptorSet write;
        write.dstSet = it->second.descriptor_set;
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
    auto it = m_descriptor_sets.find(descriptor_set_id);
    if (it == m_descriptor_sets.end()) {
        error<std::invalid_argument>(
            Journal::Component::Portal,
            Journal::Context::ShaderCompilation,
            std::source_location::current(),
            "Invalid DescriptorSetID: {}", descriptor_set_id);
    }
    return it->second.descriptor_set;
}

void ShaderFoundry::cleanup_descriptor_resources()
{
    auto device = get_device();

    m_descriptor_sets.clear();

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

    CommandBufferID id = m_next_command_id++;

    CommandBufferState& state = m_command_buffers[id];

    state.cmd = (type == CommandBufferType::COMPUTE)
        ? cmd_manager.begin_single_time_commands_compute()
        : cmd_manager.begin_single_time_commands();

    state.type = type;
    state.is_active = true;

    return id;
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

    CommandBufferID id = m_next_command_id++;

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

    CommandBufferState& state = m_command_buffers[id];
    state.cmd = cmd;
    state.type = CommandBufferType::GRAPHICS;
    state.level = CommandBufferLevel::SECONDARY;
    state.is_active = true;

    return id;
}

vk::CommandBuffer ShaderFoundry::get_command_buffer(CommandBufferID cmd_id)
{
    auto it = m_command_buffers.find(cmd_id);
    if (it != m_command_buffers.end()) {
        return it->second.cmd;
    }
    return nullptr;
}

bool ShaderFoundry::end_commands(CommandBufferID cmd_id)
{
    auto it = m_command_buffers.find(cmd_id);
    if (it == m_command_buffers.end() || !it->second.is_active) {
        return false;
    }

    it->second.cmd.end();
    it->second.is_active = false;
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

    for (auto& [id, state] : m_command_buffers) {
        if (state.is_active) {
            cmd_manager.free_command_buffer(state.cmd);
        }
        if (state.timestamp_pool) {
            device.destroyQueryPool(state.timestamp_pool);
        }
    }
    m_command_buffers.clear();
    m_retired_commands.clear();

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
        if (!m_command_buffers.contains(cmd_id)) {
            continue;
        }
        if (!completion) {
            completion = m_backend->get_command_manager().submitted();
        }
        m_retired_commands.push_back({ .cmd_id = cmd_id, .completion = *completion });
    }
}

Core::TimelinePoint ShaderFoundry::flush_deferred()
{
    return m_backend->get_command_manager().flush_deferred(m_graphics_queue);
}

void ShaderFoundry::release_after_submit(std::function<void()> release)
{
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

    auto it = m_command_buffers.find(cmd_id);
    if (it != m_command_buffers.end()) {
        it->second.holds.push_back(std::move(hold));
    }
}

void ShaderFoundry::hold_image(CommandBufferID cmd_id, const std::shared_ptr<Core::VKImage>& image)
{
    auto it = m_command_buffers.find(cmd_id);
    if (it == m_command_buffers.end() || !it->second.is_active || !image) {
        return;
    }

    auto allocation = m_backend->get_resource_manager().retain_image_allocation(image);
    if (allocation && std::ranges::find(it->second.image_holds, allocation) == it->second.image_holds.end()) {
        it->second.image_holds.push_back(std::move(allocation));
    }
}

Core::TimelinePoint ShaderFoundry::submit_state(
    const CommandBufferState& state,
    std::span<const vk::SemaphoreSubmitInfo> signals)
{
    vk::Queue queue;
    switch (state.type) {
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

    std::vector<vk::SemaphoreSubmitInfo> waits;
    if (state.wait_semaphore) {
        waits.emplace_back(state.wait_semaphore, 0, state.wait_stage);
    }

    const vk::CommandBuffer commands[] = { state.cmd };
    auto& cmd_manager = m_backend->get_command_manager();
    const Core::TimelinePoint point = cmd_manager.submit(queue, commands, waits, signals);
    cmd_manager.note_produced(point);
    return point;
}

void ShaderFoundry::collect_retired_commands()
{
    if (m_retired_commands.empty()) {
        return;
    }

    const auto& cmd_manager = m_backend->get_command_manager();
    std::erase_if(m_retired_commands, [this, &cmd_manager](const RetiredCommand& retired) {
        if (!cmd_manager.is_complete(retired.completion)) {
            return false;
        }
        release_command(retired.cmd_id);
        return true;
    });
}

void ShaderFoundry::release_command(CommandBufferID cmd_id)
{
    auto it = m_command_buffers.find(cmd_id);
    if (it == m_command_buffers.end()) {
        return;
    }

    if (it->second.timestamp_pool) {
        get_device().destroyQueryPool(it->second.timestamp_pool);
    }

    m_backend->get_command_manager().free_command_buffer(it->second.cmd);
    m_command_buffers.erase(it);
}

void ShaderFoundry::submit_and_wait(CommandBufferID cmd_id)
{
    auto it = m_command_buffers.find(cmd_id);
    if (it == m_command_buffers.end() || !it->second.is_active) {
        return;
    }

    auto& cmd_manager = m_backend->get_command_manager();

    it->second.cmd.end();

    const Core::TimelinePoint point = submit_state(it->second);
    if (!point) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Failed to submit command buffer");
        return;
    }
    cmd_manager.wait(point);

    if (it->second.timestamp_pool) {
        for (const auto& query : it->second.timestamp_queries) {
            m_finished_timestamps.push({ cmd_id, resolve_timestamp(it->second, query.first, false) });
        }

        get_device().destroyQueryPool(it->second.timestamp_pool);
        it->second.timestamp_pool = nullptr;
    }

    cmd_manager.free_command_buffer(it->second.cmd);

    it->second.is_active = false;
    m_command_buffers.erase(it);
}

FenceID ShaderFoundry::submit_async(CommandBufferID cmd_id)
{
    auto cmd_it = m_command_buffers.find(cmd_id);
    if (cmd_it == m_command_buffers.end() || !cmd_it->second.is_active) {
        return INVALID_FENCE;
    }

    cmd_it->second.cmd.end();

    FenceID fence_id = m_next_fence_id++;

    const Core::TimelinePoint point = submit_state(cmd_it->second);
    if (!point) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Failed to submit command buffer");
        return INVALID_FENCE;
    }

    m_fences[fence_id] = { .point = point, .cmd_id = cmd_id };
    cmd_it->second.is_active = false;

    return fence_id;
}

SemaphoreID ShaderFoundry::submit_with_signal(CommandBufferID cmd_id)
{
    auto cmd_it = m_command_buffers.find(cmd_id);
    if (cmd_it == m_command_buffers.end() || !cmd_it->second.is_active) {
        return INVALID_SEMAPHORE;
    }

    cmd_it->second.cmd.end();

    SemaphoreID semaphore_id = m_next_semaphore_id++;

    vk::SemaphoreCreateInfo semaphore_info;
    SemaphoreState& semaphore_state = m_semaphores[semaphore_id];
    semaphore_state.semaphore = get_device().createSemaphore(semaphore_info);

    const vk::SemaphoreSubmitInfo signal_info {
        semaphore_state.semaphore, 0, vk::PipelineStageFlagBits2::eAllCommands
    };

    if (!submit_state(cmd_it->second, std::span { &signal_info, 1 })) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::ShaderCompilation,
            "Failed to submit command buffer");
        return INVALID_SEMAPHORE;
    }

    cmd_it->second.is_active = false;

    return semaphore_id;
}

void ShaderFoundry::wait_for_fence(FenceID fence_id)
{
    auto it = m_fences.find(fence_id);
    if (it == m_fences.end()) {
        return;
    }

    m_backend->get_command_manager().wait(it->second.point);
}

Core::TimelinePoint ShaderFoundry::fence_point(FenceID fence_id) const
{
    const auto it = m_fences.find(fence_id);
    return it != m_fences.end() ? it->second.point : Core::TimelinePoint {};
}

void ShaderFoundry::wait_for_fences(const std::vector<FenceID>& fence_ids)
{
    Core::TimelineSnapshot latest;
    for (auto fence_id : fence_ids) {
        auto it = m_fences.find(fence_id);
        if (it != m_fences.end() && it->second.point.timeline < Core::k_max_timelines) {
            auto& value = latest.values[it->second.point.timeline];
            value = std::max(value, it->second.point.value);
        }
    }

    m_backend->get_command_manager().wait(latest);
}

void ShaderFoundry::release_fence(FenceID fence_id)
{
    if (fence_id == INVALID_FENCE)
        return;

    auto it = m_fences.find(fence_id);
    if (it == m_fences.end())
        return;

    const FenceState state = it->second;
    m_fences.erase(it);

    if (state.cmd_id != INVALID_COMMAND_BUFFER) {
        auto cmd_it = m_command_buffers.find(state.cmd_id);
        if (cmd_it != m_command_buffers.end()) {
            auto& cmd_manager = m_backend->get_command_manager();
            cmd_manager.retire(cmd_it->second.cmd, state.point);
            if (cmd_it->second.timestamp_pool) {
                cmd_manager.retire_resource(
                    [device = get_device(), pool = cmd_it->second.timestamp_pool] { device.destroyQueryPool(pool); },
                    state.point);
            }
            if (!cmd_it->second.holds.empty()) {
                cmd_manager.retire_resource(
                    [holds = std::make_shared<std::vector<SlotLease>>(std::move(cmd_it->second.holds))] { },
                    state.point);
            }
            if (!cmd_it->second.image_holds.empty()) {
                cmd_manager.retire_resource(
                    [held = std::move(cmd_it->second.image_holds)] {}, state.point);
            }
            m_command_buffers.erase(cmd_it);
        }
    }
}

bool ShaderFoundry::is_fence_signaled(FenceID fence_id)
{
    auto it = m_fences.find(fence_id);
    if (it == m_fences.end()) {
        return false;
    }

    return m_backend->get_command_manager().is_complete(it->second.point);
}

CommandBufferID ShaderFoundry::begin_commands_with_wait(
    CommandBufferType type,
    SemaphoreID wait_semaphore,
    vk::PipelineStageFlags2 wait_stage)
{
    auto sem_it = m_semaphores.find(wait_semaphore);
    if (sem_it == m_semaphores.end()) {
        return INVALID_COMMAND_BUFFER;
    }

    const CommandBufferID id = begin_commands(type);

    auto& state = m_command_buffers[id];
    state.wait_semaphore = sem_it->second.semaphore;
    state.wait_stage = wait_stage;

    return id;
}

vk::Semaphore ShaderFoundry::get_semaphore_handle(SemaphoreID semaphore_id)
{
    auto it = m_semaphores.find(semaphore_id);
    if (it != m_semaphores.end()) {
        return it->second.semaphore;
    }
    return nullptr;
}

void ShaderFoundry::cleanup_sync_objects()
{
    auto device = get_device();

    m_fences.clear();

    for (auto& [id, state] : m_semaphores) {
        if (state.semaphore) {
            device.destroySemaphore(state.semaphore);
        }
    }
    m_semaphores.clear();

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
    auto it = m_command_buffers.find(cmd_id);
    if (it == m_command_buffers.end()) {
        return;
    }

    vk::BufferMemoryBarrier2 barrier;
    barrier.srcStageMask = src_stage;
    barrier.srcAccessMask = src_access;
    barrier.dstStageMask = dst_stage;
    barrier.dstAccessMask = dst_access;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = buffer;
    barrier.offset = 0;
    barrier.size = VK_WHOLE_SIZE;

    vk::DependencyInfo dependency;
    dependency.bufferMemoryBarrierCount = 1;
    dependency.pBufferMemoryBarriers = &barrier;

    it->second.cmd.pipelineBarrier2(dependency);
}

void ShaderFoundry::memory_barrier(
    CommandBufferID cmd_id,
    vk::AccessFlags2 src_access,
    vk::AccessFlags2 dst_access,
    vk::PipelineStageFlags2 src_stage,
    vk::PipelineStageFlags2 dst_stage)
{
    auto it = m_command_buffers.find(cmd_id);
    if (it == m_command_buffers.end()) {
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

    it->second.cmd.pipelineBarrier2(dependency);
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
    auto it = m_command_buffers.find(cmd_id);
    if (it == m_command_buffers.end()) {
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

    it->second.cmd.pipelineBarrier2(dependency);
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
    auto it = m_command_buffers.find(cmd_id);
    if (it == m_command_buffers.end()) {
        return;
    }

    if (!it->second.timestamp_pool) {
        vk::QueryPoolCreateInfo pool_info;
        pool_info.queryType = vk::QueryType::eTimestamp;
        pool_info.queryCount = 128;
        it->second.timestamp_pool = get_device().createQueryPool(pool_info);
    }

    auto query_index = static_cast<uint32_t>(it->second.timestamp_queries.size() * 2);
    it->second.timestamp_queries[label] = query_index;

    it->second.cmd.resetQueryPool(it->second.timestamp_pool, query_index, 2);
    it->second.cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eNone, it->second.timestamp_pool, query_index);
}

void ShaderFoundry::end_timestamp(CommandBufferID cmd_id, const std::string& label)
{
    auto it = m_command_buffers.find(cmd_id);
    if (it == m_command_buffers.end()) {
        return;
    }

    auto query_it = it->second.timestamp_queries.find(label);
    if (query_it == it->second.timestamp_queries.end()) {
        return;
    }

    uint32_t query_index = query_it->second;
    it->second.cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, it->second.timestamp_pool, query_index + 1);
}

ShaderFoundry::TimestampResult ShaderFoundry::get_timestamp_result(CommandBufferID cmd_id, const std::string& label)
{
    auto it = m_command_buffers.find(cmd_id);
    if (it != m_command_buffers.end()) {
        return resolve_timestamp(it->second, label, true);
    }

    for (size_t i = 0; i < m_finished_timestamps.capacity(); ++i) {
        const auto& entry = m_finished_timestamps[i];
        if (entry.cmd_id == cmd_id && entry.result.label == label) {
            return entry.result;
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
    auto& foundry = ShaderFoundry::instance();
    auto it = foundry.m_shaders.find(shader_id);
    if (it != foundry.m_shaders.end()) {
        return it->second.module;
    }
    return nullptr;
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
    auto module = std::make_shared<Core::VKShaderModule>();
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
