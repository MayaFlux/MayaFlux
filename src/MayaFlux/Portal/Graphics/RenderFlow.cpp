#include "RenderFlow.hpp"

#include "ImageTarget.hpp"
#include "SamplerForge.hpp"
#include "TextureLoom.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/ImageAccess.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"

#include "LayoutTranslator.hpp"

#include "MayaFlux/Buffers/VKBuffer.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKGraphicsPipeline.hpp"

#include "MayaFlux/Core/Backends/Windowing/Window.hpp"
#include "MayaFlux/Registry/BackendRegistry.hpp"
#include "MayaFlux/Registry/Service/DisplayService.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::Graphics {

RenderFlow& RenderFlow::instance()
{
    static RenderFlow flow;
    return flow;
}

bool RenderFlow::s_initialized = false;

namespace {

    /**
     * @brief Translate semantic VertexLayout to Vulkan bindings/attributes
     * @param layout Semantic vertex layout
     * @return Tuple of (bindings, attributes)
     */
    std::pair<
        std::vector<Core::VertexBinding>,
        std::vector<Core::VertexAttribute>>
    translate_semantic_layout(const Kakshya::VertexLayout& layout)
    {
        using namespace MayaFlux::Portal::Graphics;

        auto [vk_bindings, vk_attributes] = VertexLayoutTranslator::translate_layout(layout);

        MF_DEBUG(Journal::Component::Portal, Journal::Context::Rendering,
            "Translated semantic vertex layout: {} bindings, {} attributes",
            vk_bindings.size(), vk_attributes.size());

        return { vk_bindings, vk_attributes };
    }

    template <typename T>
    constexpr size_t hash_bits(const T& value) noexcept
    {
        if constexpr (std::is_enum_v<T>) {
            return static_cast<size_t>(std::to_underlying(value));
        } else if constexpr (std::is_floating_point_v<T>) {
            return std::bit_cast<std::conditional_t<sizeof(T) == sizeof(uint32_t), uint32_t, uint64_t>>(value);
        } else if constexpr (std::is_pointer_v<T>) {
            return std::bit_cast<size_t>(value);
        } else if constexpr (requires { typename T::MaskType; }) {
            return static_cast<size_t>(static_cast<typename T::MaskType>(value));
        } else {
            return static_cast<size_t>(value);
        }
    }

    template <typename... Ts>
    constexpr void mix_hash(size_t& seed, const Ts&... values) noexcept
    {
        constexpr size_t k_multiplier = 0x517cc1b727220a95ULL;
        ((seed = (std::rotl(seed, 5) ^ hash_bits(values)) * k_multiplier), ...);
    }

} // anonymous namespace

struct RenderFlow::PipelineKey {
    size_t hash {};
    Core::GraphicsPipelineConfig config;
    std::vector<std::vector<vk::DescriptorSetLayoutBinding>> set_bindings;
    std::optional<uint32_t> push_set;
    std::vector<std::pair<uint32_t, uint32_t>> specialization_constants;

    void finalize() noexcept;

    bool operator==(const PipelineKey&) const = default;
};

struct RenderFlow::PipelineKeyHash {
    size_t operator()(const PipelineKey& key) const noexcept { return key.hash; }
};

struct RenderFlow::SharedPipelines {
    Memory::SnapshotCell<std::unordered_map<PipelineKey, std::weak_ptr<PipelineState>, PipelineKeyHash>> entries;
};

RenderFlow::RenderFlow()
    : m_shared_pipelines(std::make_unique<SharedPipelines>())
{
}

RenderFlow::~RenderFlow()
{
    shutdown();
}

void RenderFlow::PipelineKey::finalize() noexcept
{
    size_t seed = 0;

    mix_hash(seed, config.vertex_shader.get(), config.fragment_shader.get(),
        config.geometry_shader.get(), config.tess_control_shader.get(),
        config.tess_evaluation_shader.get(), config.mesh_shader.get(),
        config.task_shader.get());

    mix_hash(seed, config.topology, config.polygon_mode, config.cull_mode,
        config.front_face, config.line_width, config.depth_test_enable,
        config.depth_write_enable, config.depth_compare_op, config.stencil_test_enable,
        config.depth_clamp_enable, config.depth_bias_enable,
        config.depth_attachment_format);

    for (const auto& binding : config.vertex_bindings) {
        mix_hash(seed, binding.binding, binding.stride);
    }
    for (const auto& attribute : config.vertex_attributes) {
        mix_hash(seed, attribute.location, attribute.format, attribute.offset);
    }
    for (const auto& blend : config.color_blend_attachments) {
        mix_hash(seed, blend.blend_enable, blend.src_color_blend_factor,
            blend.dst_color_blend_factor);
    }
    for (const auto format : config.color_attachment_formats) {
        mix_hash(seed, format);
    }
    for (const auto& range : config.push_constant_ranges) {
        mix_hash(seed, range.stageFlags, range.size);
    }

    mix_hash(seed, push_set.value_or(UINT32_MAX));
    for (const auto& set : set_bindings) {
        mix_hash(seed, set.size());
        for (const auto& binding : set) {
            mix_hash(seed, binding.binding, binding.descriptorType, binding.descriptorCount);
        }
    }
    for (const auto& [constant_id, value] : specialization_constants) {
        mix_hash(seed, constant_id, value);
    }

    hash = seed;
}

//==============================================================================
// Initialization
//==============================================================================

bool RenderFlow::initialize()
{
    if (s_initialized) {
        MF_WARN(Journal::Component::Portal, Journal::Context::Rendering,
            "RenderFlow already initialized (static flag)");
        return true;
    }

    if (m_shader_foundry) {
        MF_WARN(Journal::Component::Portal, Journal::Context::Rendering,
            "RenderFlow already initialized");
        return true;
    }

    auto* foundry = &ShaderFoundry::instance();
    auto* relay = &CommandRelay::instance();
    if (!foundry->is_initialized() || !relay->is_initialized()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "ShaderFoundry and CommandRelay must be initialized before RenderFlow");
        return false;
    }

    auto* display_service = Registry::BackendRegistry::instance()
                                .get_service<Registry::Service::DisplayService>();

    if (!display_service) {
        MF_INFO(Journal::Component::Portal, Journal::Context::Rendering,
            "No DisplayService registered, RenderFlow will draw into image targets only");
    }

    m_shader_foundry = foundry;
    m_command_relay = relay;
    m_display_service = display_service;
    s_initialized = true;

    MF_INFO(Journal::Component::Portal, Journal::Context::Rendering,
        "RenderFlow initialized");
    return true;
}

void RenderFlow::stop()
{
    if (!s_initialized) {
        return;
    }

    MF_DEBUG(Journal::Component::Portal, Journal::Context::Rendering,
        "RenderFlow stopped");
}

void RenderFlow::shutdown()
{
    if (!s_initialized) {
        return;
    }

    MF_INFO(Journal::Component::Portal, Journal::Context::Rendering,
        "Shutting down RenderFlow...");

    if (!m_shader_foundry || !m_shader_foundry->is_initialized() || !m_command_relay->is_initialized()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Cannot shutdown RenderFlow: ShaderFoundry or CommandRelay has shut down before it");
        return;
    }

    auto device = m_command_relay->get_device();

    if (!device) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Cannot shutdown RenderFlow: Vulkan device is null");
        return;
    }

    m_resolve_pipelines.reset();

    cleanup_pipelines();

    m_window_associations.reset();

    m_shader_foundry = nullptr;
    m_command_relay = nullptr;
    m_display_service = nullptr;

    s_initialized = false;

    MF_INFO(Journal::Component::Portal, Journal::Context::Rendering,
        "RenderFlow shutdown complete");
}

//==============================================================================
// Utility Conversions (Portal enums → Vulkan enums)
//==============================================================================

namespace {

    vk::PrimitiveTopology to_vk_topology(PrimitiveTopology topology)
    {
        switch (topology) {
        case PrimitiveTopology::POINT_LIST:
            return vk::PrimitiveTopology::ePointList;
        case PrimitiveTopology::LINE_LIST:
            return vk::PrimitiveTopology::eLineList;
        case PrimitiveTopology::LINE_STRIP:
            return vk::PrimitiveTopology::eLineStrip;
        case PrimitiveTopology::TRIANGLE_LIST:
            return vk::PrimitiveTopology::eTriangleList;
        case PrimitiveTopology::TRIANGLE_STRIP:
            return vk::PrimitiveTopology::eTriangleStrip;
        case PrimitiveTopology::TRIANGLE_FAN:
            return vk::PrimitiveTopology::eTriangleFan;
        default:
            return vk::PrimitiveTopology::eTriangleList;
        }
    }

    vk::PolygonMode to_vk_polygon_mode(PolygonMode mode)
    {
        switch (mode) {
        case PolygonMode::FILL:
            return vk::PolygonMode::eFill;
        case PolygonMode::LINE:
            return vk::PolygonMode::eLine;
        case PolygonMode::POINT:
            return vk::PolygonMode::ePoint;
        default:
            return vk::PolygonMode::eFill;
        }
    }

    vk::CullModeFlags to_vk_cull_mode(CullMode mode)
    {
        switch (mode) {
        case CullMode::NONE:
            return vk::CullModeFlagBits::eNone;
        case CullMode::FRONT:
            return vk::CullModeFlagBits::eFront;
        case CullMode::BACK:
            return vk::CullModeFlagBits::eBack;
        case CullMode::FRONT_AND_BACK:
            return vk::CullModeFlagBits::eFrontAndBack;
        default:
            return vk::CullModeFlagBits::eBack;
        }
    }

    vk::CompareOp to_vk_compare_op(CompareOp op)
    {
        switch (op) {
        case CompareOp::NEVER:
            return vk::CompareOp::eNever;
        case CompareOp::LESS:
            return vk::CompareOp::eLess;
        case CompareOp::EQUAL:
            return vk::CompareOp::eEqual;
        case CompareOp::LESS_OR_EQUAL:
            return vk::CompareOp::eLessOrEqual;
        case CompareOp::GREATER:
            return vk::CompareOp::eGreater;
        case CompareOp::NOT_EQUAL:
            return vk::CompareOp::eNotEqual;
        case CompareOp::GREATER_OR_EQUAL:
            return vk::CompareOp::eGreaterOrEqual;
        case CompareOp::ALWAYS:
            return vk::CompareOp::eAlways;
        default:
            return vk::CompareOp::eLess;
        }
    }

    vk::BlendFactor to_vk_blend_factor(BlendFactor factor)
    {
        switch (factor) {
        case BlendFactor::ZERO:
            return vk::BlendFactor::eZero;
        case BlendFactor::ONE:
            return vk::BlendFactor::eOne;
        case BlendFactor::SRC_COLOR:
            return vk::BlendFactor::eSrcColor;
        case BlendFactor::ONE_MINUS_SRC_COLOR:
            return vk::BlendFactor::eOneMinusSrcColor;
        case BlendFactor::DST_COLOR:
            return vk::BlendFactor::eDstColor;
        case BlendFactor::ONE_MINUS_DST_COLOR:
            return vk::BlendFactor::eOneMinusDstColor;
        case BlendFactor::SRC_ALPHA:
            return vk::BlendFactor::eSrcAlpha;
        case BlendFactor::ONE_MINUS_SRC_ALPHA:
            return vk::BlendFactor::eOneMinusSrcAlpha;
        case BlendFactor::DST_ALPHA:
            return vk::BlendFactor::eDstAlpha;
        case BlendFactor::ONE_MINUS_DST_ALPHA:
            return vk::BlendFactor::eOneMinusDstAlpha;
        default:
            return vk::BlendFactor::eOne;
        }
    }

    vk::BlendOp to_vk_blend_op(BlendOp op)
    {
        switch (op) {
        case BlendOp::ADD:
            return vk::BlendOp::eAdd;
        case BlendOp::SUBTRACT:
            return vk::BlendOp::eSubtract;
        case BlendOp::REVERSE_SUBTRACT:
            return vk::BlendOp::eReverseSubtract;
        case BlendOp::MIN:
            return vk::BlendOp::eMin;
        case BlendOp::MAX:
            return vk::BlendOp::eMax;
        default:
            return vk::BlendOp::eAdd;
        }
    }
} // anonymous namespace

//==============================================================================
// Pipeline Creation
//==============================================================================

RenderPipelineID RenderFlow::create_pipeline(
    const RenderPipelineConfig& config,
    const std::vector<vk::Format>& color_formats,
    vk::Format depth_format,
    std::optional<uint32_t> push_set,
    const std::unordered_map<uint32_t, uint32_t>& specialization_constants)
{
    if (!is_initialized()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "RenderFlow not initialized");
        return INVALID_RENDER_PIPELINE;
    }

    if (config.mesh_shader == INVALID_SHADER && config.vertex_shader == INVALID_SHADER) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Pipeline requires either mesh shader or vertex shader");
        return INVALID_RENDER_PIPELINE;
    }

    if (color_formats.empty()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "At least one color format required for dynamic rendering pipeline");
        return INVALID_RENDER_PIPELINE;
    }

    Core::GraphicsPipelineConfig vk_config;

    vk_config.vertex_shader = m_shader_foundry->get_vk_shader_module(config.vertex_shader);
    if (config.fragment_shader != INVALID_SHADER) {
        vk_config.fragment_shader = m_shader_foundry->get_vk_shader_module(config.fragment_shader);
    }
    if (config.geometry_shader != INVALID_SHADER) {
        vk_config.geometry_shader = m_shader_foundry->get_vk_shader_module(config.geometry_shader);
    }
    if (config.tess_control_shader != INVALID_SHADER) {
        vk_config.tess_control_shader = m_shader_foundry->get_vk_shader_module(config.tess_control_shader);
    }
    if (config.tess_eval_shader != INVALID_SHADER) {
        vk_config.tess_evaluation_shader = m_shader_foundry->get_vk_shader_module(config.tess_eval_shader);
    }

    vk_config.mesh_shader = m_shader_foundry->get_vk_shader_module(config.mesh_shader);
    if (config.task_shader != INVALID_SHADER) {
        vk_config.task_shader = m_shader_foundry->get_vk_shader_module(config.task_shader);
    }

    if (config.fragment_shader != INVALID_SHADER) {
        vk_config.fragment_shader = m_shader_foundry->get_vk_shader_module(config.fragment_shader);
    }

    if (config.semantic_vertex_layout.has_value()) {
        MF_INFO(Journal::Component::Portal, Journal::Context::Rendering,
            "Pipeline using semantic VertexLayout ({} vertices, {} attributes)",
            config.semantic_vertex_layout->vertex_count,
            config.semantic_vertex_layout->attributes.size());

        auto [vk_bindings, vk_attributes] = translate_semantic_layout(
            config.semantic_vertex_layout.value());

        vk_config.vertex_bindings = vk_bindings;
        vk_config.vertex_attributes = vk_attributes;
        vk_config.use_vertex_shader_reflection = false;

    } else if (!config.vertex_bindings.empty() || !config.vertex_attributes.empty()) {
        MF_INFO(Journal::Component::Portal, Journal::Context::Rendering,
            "Pipeline using explicit vertex config ({} bindings, {} attributes)",
            config.vertex_bindings.size(), config.vertex_attributes.size());

        for (const auto& binding : config.vertex_bindings) {
            Core::VertexBinding vk_binding {};
            vk_binding.binding = binding.binding;
            vk_binding.stride = binding.stride;
            vk_binding.input_rate = binding.per_instance ? vk::VertexInputRate::eInstance : vk::VertexInputRate::eVertex;
            vk_config.vertex_bindings.push_back(vk_binding);
        }

        for (const auto& attr : config.vertex_attributes) {
            Core::VertexAttribute vk_attr {};
            vk_attr.location = attr.location;
            vk_attr.binding = attr.binding;
            vk_attr.format = attr.format;
            vk_attr.offset = attr.offset;
            vk_config.vertex_attributes.push_back(vk_attr);
        }

        vk_config.use_vertex_shader_reflection = false;
    } else {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::Rendering,
            "Pipeline will use shader reflection for vertex input");
        vk_config.use_vertex_shader_reflection = config.use_vertex_shader_reflection;
    }

    vk_config.topology = to_vk_topology(config.topology);
    vk_config.primitive_restart_enable = false;

    vk_config.polygon_mode = to_vk_polygon_mode(config.rasterization.polygon_mode);
    vk_config.cull_mode = to_vk_cull_mode(config.rasterization.cull_mode);
    vk_config.front_face = config.rasterization.front_face_ccw ? vk::FrontFace::eCounterClockwise : vk::FrontFace::eClockwise;
    vk_config.line_width = config.rasterization.line_width;
    vk_config.depth_clamp_enable = config.rasterization.depth_clamp;
    vk_config.depth_bias_enable = config.rasterization.depth_bias;

    vk_config.depth_test_enable = config.depth_stencil.depth_test_enable;
    vk_config.depth_write_enable = config.depth_stencil.depth_write_enable;
    vk_config.depth_compare_op = to_vk_compare_op(config.depth_stencil.depth_compare_op);
    vk_config.stencil_test_enable = config.depth_stencil.stencil_test_enable;

    for (const auto& blend : config.blend_attachments) {
        Core::ColorBlendAttachment vk_blend;
        vk_blend.blend_enable = blend.blend_enable;
        vk_blend.src_color_blend_factor = to_vk_blend_factor(blend.src_color_factor);
        vk_blend.dst_color_blend_factor = to_vk_blend_factor(blend.dst_color_factor);
        vk_blend.color_blend_op = to_vk_blend_op(blend.color_blend_op);
        vk_blend.src_alpha_blend_factor = to_vk_blend_factor(blend.src_alpha_factor);
        vk_blend.dst_alpha_blend_factor = to_vk_blend_factor(blend.dst_alpha_factor);
        vk_blend.alpha_blend_op = to_vk_blend_op(blend.alpha_blend_op);
        vk_config.color_blend_attachments.push_back(vk_blend);
    }

    std::vector<std::vector<vk::DescriptorSetLayoutBinding>> set_bindings;

    {
        std::vector<vk::DescriptorSetLayoutBinding> set0_bindings;

        vk::DescriptorSetLayoutBinding vt_b;
        vt_b.binding = 0;
        vt_b.descriptorType = vk::DescriptorType::eUniformBuffer;
        vt_b.descriptorCount = 1;
        vt_b.stageFlags = vk::ShaderStageFlagBits::eVertex;
        set0_bindings.push_back(vt_b);

        if (!config.descriptor_sets.empty()) {
            for (const auto& binding : config.descriptor_sets[0]) {
                if (binding.set == 0 && binding.binding != 0) {
                    vk::DescriptorSetLayoutBinding vk_b;
                    vk_b.binding = binding.binding;
                    vk_b.descriptorType = binding.type;
                    vk_b.descriptorCount = binding.count > 0 ? binding.count : 1;
                    vk_b.stageFlags = vk::ShaderStageFlagBits::eVertex
                        | vk::ShaderStageFlagBits::eFragment;
                    set0_bindings.push_back(vk_b);
                }
            }
        }

        set_bindings.push_back(std::move(set0_bindings));
    }

    for (const auto& desc_set : config.descriptor_sets) {
        bool all_set_zero = std::ranges::all_of(desc_set,
            [](const auto& b) { return b.set == 0; });
        if (all_set_zero)
            continue;

        std::vector<vk::DescriptorSetLayoutBinding> bindings;
        for (const auto& binding : desc_set) {
            if (binding.set == 0)
                continue;
            vk::DescriptorSetLayoutBinding vk_b;
            vk_b.binding = binding.binding;
            vk_b.descriptorType = binding.type;
            vk_b.descriptorCount = binding.count > 0 ? binding.count : 1;
            vk_b.stageFlags = vk::ShaderStageFlagBits::eVertex
                | vk::ShaderStageFlagBits::eFragment;
            bindings.push_back(vk_b);
        }

        if (bindings.empty())
            continue;

        set_bindings.push_back(std::move(bindings));
    }

    if (push_set && *push_set >= set_bindings.size()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Push descriptor set {} is out of range for a pipeline with {} descriptor sets",
            *push_set, set_bindings.size());
        return INVALID_RENDER_PIPELINE;
    }

    vk::ShaderStageFlags push_constant_stages;

    if (config.mesh_shader != INVALID_SHADER) {
        push_constant_stages = vk::ShaderStageFlagBits::eMeshEXT;
        if (config.task_shader != INVALID_SHADER) {
            push_constant_stages |= vk::ShaderStageFlagBits::eTaskEXT;
        }
        if (config.fragment_shader != INVALID_SHADER) {
            push_constant_stages |= vk::ShaderStageFlagBits::eFragment;
        }
    } else {
        push_constant_stages = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment;
        if (config.geometry_shader != INVALID_SHADER) {
            push_constant_stages |= vk::ShaderStageFlagBits::eGeometry;
        }
        if (config.tess_control_shader != INVALID_SHADER) {
            push_constant_stages |= vk::ShaderStageFlagBits::eTessellationControl;
        }
        if (config.tess_eval_shader != INVALID_SHADER) {
            push_constant_stages |= vk::ShaderStageFlagBits::eTessellationEvaluation;
        }
    }

    if (config.push_constant_size > 0) {
        vk::PushConstantRange range;
        range.stageFlags = push_constant_stages;
        range.offset = 0;
        range.size = static_cast<uint32_t>(config.push_constant_size);
        vk_config.push_constant_ranges.push_back(range);
    }

    vk_config.color_attachment_formats = color_formats;
    vk_config.depth_attachment_format = depth_format;

    vk_config.dynamic_states = {
        vk::DynamicState::eViewport,
        vk::DynamicState::eScissor
    };
    vk_config.cache = m_shader_foundry->get_pipeline_cache();

    std::vector<std::pair<uint32_t, uint32_t>> sorted_specialization(
        specialization_constants.begin(), specialization_constants.end());
    std::ranges::sort(sorted_specialization);

    PipelineKey pipeline_key {
        .config = std::move(vk_config),
        .set_bindings = std::move(set_bindings),
        .push_set = push_set,
        .specialization_constants = std::move(sorted_specialization)
    };
    pipeline_key.finalize();

    auto& shared_entries = m_shared_pipelines->entries;
    std::shared_ptr<PipelineState> shared;
    if (const auto entries = shared_entries.read()) {
        if (const auto cached = entries->find(pipeline_key); cached != entries->end()) {
            shared = cached->second.lock();
        }
    }
    if (shared) {
        const auto shared_id = m_next_pipeline_id.fetch_add(1);
        Memory::put_in(m_pipelines, shared_id, shared);
        MF_INFO(Journal::Component::Portal, Journal::Context::Rendering,
            "Graphics pipeline cache HIT (ID: {})", shared_id);
        return shared_id;
    }

    size_t push_bytes = config.push_constant_size;
    for (const ShaderID shader : { config.vertex_shader, config.fragment_shader, config.geometry_shader,
             config.tess_control_shader, config.tess_eval_shader, config.mesh_shader, config.task_shader }) {
        if (shader == INVALID_SHADER) {
            continue;
        }
        for (const auto& range : m_shader_foundry->get_shader_reflection(shader).push_constant_ranges) {
            push_bytes = std::max(push_bytes, static_cast<size_t>(range.offset) + range.size);
        }
    }

    const size_t push_limit = m_command_relay->get_physical_device().getProperties().limits.maxPushConstantsSize;
    if (push_bytes > push_limit) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "{} bytes of push constants exceed the device limit of {}",
            push_bytes, push_limit);
        return INVALID_RENDER_PIPELINE;
    }

    auto device = m_command_relay->get_device();

    std::vector<vk::DescriptorSetLayout> layouts;
    for (size_t index = 0; index < pipeline_key.set_bindings.size(); ++index) {
        const auto& bindings = pipeline_key.set_bindings[index];
        vk::DescriptorSetLayoutCreateInfo layout_info;
        std::vector<vk::DescriptorBindingFlags> binding_flags;
        vk::DescriptorSetLayoutBindingFlagsCreateInfo flags_info;
        if (push_set && *push_set == index) {
            layout_info.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptor;
            for (const auto& binding : bindings) {
                binding_flags.emplace_back(binding.descriptorCount > 1
                        ? vk::DescriptorBindingFlags { vk::DescriptorBindingFlagBits::ePartiallyBound }
                        : vk::DescriptorBindingFlags {});
            }
            flags_info.bindingCount = static_cast<uint32_t>(binding_flags.size());
            flags_info.pBindingFlags = binding_flags.data();
            layout_info.pNext = &flags_info;
        }
        layout_info.bindingCount = static_cast<uint32_t>(bindings.size());
        layout_info.pBindings = bindings.data();
        layouts.push_back(device.createDescriptorSetLayout(layout_info));
    }

    const vk::DescriptorSetLayout state_vt_layout = layouts.front();
    auto create_config = pipeline_key.config;
    create_config.descriptor_set_layouts = layouts;

    auto pipeline = std::make_shared<Core::VKGraphicsPipeline>();
    if (!pipeline->create(device, create_config, specialization_constants)) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Failed to create VKGraphicsPipeline for dynamic rendering");

        for (auto layout : layouts) {
            device.destroyDescriptorSetLayout(layout);
        }
        return INVALID_RENDER_PIPELINE;
    }

    auto pipeline_id = m_next_pipeline_id.fetch_add(1);
    auto state = std::make_shared<PipelineState>();
    state->device = device;
    state->shader_ids = { config.vertex_shader, config.fragment_shader };
    state->pipeline = pipeline;
    state->layouts = layouts;
    state->view_transform_layout = state_vt_layout;
    state->push_set = push_set;
    if (push_set) {
        for (const ShaderID shader_id : { config.vertex_shader, config.fragment_shader, config.geometry_shader,
                 config.tess_control_shader, config.tess_eval_shader, config.mesh_shader, config.task_shader }) {
            if (shader_id == INVALID_SHADER) {
                continue;
            }
            for (const auto& used : m_shader_foundry->get_active_descriptor_bindings(shader_id)) {
                if (used.set == *push_set
                    && std::ranges::find(state->push_required, used.binding) == state->push_required.end()) {
                    state->push_required.push_back(used.binding);
                }
            }
        }
    }
    state->layout = pipeline->get_layout();
    state->push_constant_stages = push_constant_stages;

    std::shared_ptr<PipelineState> kept;
    size_t unique_states = 0;
    shared_entries.update([&kept, &unique_states, &pipeline_key, &state](auto& entries) {
        if (const auto cached = entries.find(pipeline_key); cached != entries.end()) {
            if (auto live = cached->second.lock()) {
                kept = std::move(live);
                return false;
            }
        }
        std::erase_if(entries, [](const auto& entry) { return entry.second.expired(); });
        kept = state;
        entries.insert_or_assign(pipeline_key, state);
        unique_states = entries.size();
        return true;
    });
    Memory::put_in(m_pipelines, pipeline_id, kept);

    if (kept != state) {
        MF_INFO(Journal::Component::Portal, Journal::Context::Rendering,
            "Graphics pipeline made meanwhile on another thread, sharing it (ID: {})", pipeline_id);
        return pipeline_id;
    }

    MF_INFO(Journal::Component::Portal, Journal::Context::Rendering,
        "Graphics pipeline cache MISS, created (ID: {}, {} color attachments, {} unique states)",
        pipeline_id, color_formats.size(), unique_states);

    return pipeline_id;
}

void RenderFlow::destroy_pipeline(RenderPipelineID pipeline_id)
{
    if (!Memory::take_from(m_pipelines, pipeline_id)) {
        return;
    }

    MF_DEBUG(Journal::Component::Portal, Journal::Context::Rendering,
        "Destroyed graphics pipeline (ID: {})", pipeline_id);
}

std::shared_ptr<RenderFlow::PipelineState> RenderFlow::find_pipeline(RenderPipelineID pipeline_id) const
{
    return Memory::find_in(m_pipelines, pipeline_id).value_or(nullptr);
}

RenderFlow::PipelineState::~PipelineState()
{
    if (!device) {
        return;
    }

    if (pipeline) {
        pipeline->cleanup(device);
    }

    for (auto layout : layouts) {
        if (layout) {
            device.destroyDescriptorSetLayout(layout);
        }
    }
}

void RenderFlow::cleanup_pipelines()
{
    m_shared_pipelines->entries.reset();
    m_pipelines.reset();

    MF_DEBUG(Journal::Component::Portal, Journal::Context::Rendering,
        "Cleaned up all graphics pipelines");
}

vk::DescriptorSetLayout RenderFlow::get_view_transform_layout(
    RenderPipelineID pipeline_id) const
{
    const auto pipeline = find_pipeline(pipeline_id);
    return pipeline ? pipeline->view_transform_layout : vk::DescriptorSetLayout {};
}

//==============================================================================
// Dynamic Rendering
//==============================================================================

void RenderFlow::begin_rendering(
    CommandBufferID cmd_id,
    const std::shared_ptr<Core::Window>& window,
    vk::Image swapchain_image,
    const std::array<float, 4>& clear_color,
    vk::ImageView depth_image_view,
    bool resume,
    bool load_depth,
    bool store_depth)
{
    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    if (!window) {
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Cannot begin rendering for null window");
        return;
    }

    if (!swapchain_image) {
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Cannot begin rendering with null swapchain image");
        return;
    }

    auto association = find_window(window);
    if (!association) {
        MF_WARN(Journal::Component::Portal, Journal::Context::Rendering,
            "Window '{}' not registered for rendering. "
            "Call register_window_for_rendering() first.",
            window->get_create_info().title);
        add_window(window);
        association = find_window(window);
    }
    if (association) {
        association->swapchain_image = swapchain_image;
    }

    if (!m_display_service) {
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Cannot begin rendering for window '{}' without a DisplayService",
            window->get_create_info().title);
        return;
    }

    uint32_t width = 0, height = 0;
    m_display_service->get_swapchain_extent(window, width, height);

    if (width == 0 || height == 0) {
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid swapchain extent for window '{}': {}x{}",
            window->get_create_info().title, width, height);
        return;
    }

    vk::ImageView image_view = get_current_image_view(window);
    if (!image_view) {
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Failed to get image view for window '{}'",
            window->get_create_info().title);
        return;
    }

    if (resume) {
        constexpr auto attachment_stages = vk::PipelineStageFlagBits2::eColorAttachmentOutput
            | vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests;
        constexpr auto attachment_writes = vk::AccessFlagBits2::eColorAttachmentWrite
            | vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
        m_command_relay->memory_barrier(cmd_id,
            attachment_writes,
            attachment_writes | vk::AccessFlagBits2::eColorAttachmentRead
                | vk::AccessFlagBits2::eDepthStencilAttachmentRead,
            attachment_stages, attachment_stages);
    } else {
        vk::ImageMemoryBarrier2 pre_barrier {};
        pre_barrier.oldLayout = vk::ImageLayout::eUndefined;
        pre_barrier.newLayout = vk::ImageLayout::eColorAttachmentOptimal;
        pre_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre_barrier.image = swapchain_image;
        pre_barrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
        pre_barrier.subresourceRange.baseMipLevel = 0;
        pre_barrier.subresourceRange.levelCount = 1;
        pre_barrier.subresourceRange.baseArrayLayer = 0;
        pre_barrier.subresourceRange.layerCount = 1;
        pre_barrier.srcStageMask = vk::PipelineStageFlagBits2::eNone;
        pre_barrier.srcAccessMask = vk::AccessFlagBits2::eNone;
        pre_barrier.dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
        pre_barrier.dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite;

        vk::DependencyInfo pre_dependency;
        pre_dependency.imageMemoryBarrierCount = 1;
        pre_dependency.pImageMemoryBarriers = &pre_barrier;
        cmd.pipelineBarrier2(pre_dependency);
    }

    vk::RenderingAttachmentInfo color_attachment {};
    color_attachment.sType = vk::StructureType::eRenderingAttachmentInfo;
    color_attachment.pNext = nullptr;
    color_attachment.imageView = image_view;
    color_attachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
    color_attachment.resolveMode = vk::ResolveModeFlagBits::eNone;
    color_attachment.resolveImageView = nullptr;
    color_attachment.resolveImageLayout = vk::ImageLayout::eUndefined;
    color_attachment.loadOp = resume ? vk::AttachmentLoadOp::eLoad : vk::AttachmentLoadOp::eClear;
    color_attachment.storeOp = vk::AttachmentStoreOp::eStore;

    if (clear_color != default_color) {
        color_attachment.clearValue.color = vk::ClearColorValue(clear_color);
    } else {
        color_attachment.clearValue.color = vk::ClearColorValue(window->get_create_info().clear_color);
    }

    vk::RenderingAttachmentInfo depth_attachment {};
    if (depth_image_view) {
        depth_attachment.sType = vk::StructureType::eRenderingAttachmentInfo;
        depth_attachment.pNext = nullptr;
        depth_attachment.imageView = depth_image_view;
        depth_attachment.imageLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
        depth_attachment.resolveMode = vk::ResolveModeFlagBits::eNone;
        depth_attachment.resolveImageView = nullptr;
        depth_attachment.resolveImageLayout = vk::ImageLayout::eUndefined;
        depth_attachment.loadOp = load_depth ? vk::AttachmentLoadOp::eLoad : vk::AttachmentLoadOp::eClear;
        depth_attachment.storeOp = store_depth ? vk::AttachmentStoreOp::eStore : vk::AttachmentStoreOp::eDontCare;
        depth_attachment.clearValue.depthStencil = vk::ClearDepthStencilValue { 1.0F, 0 };
    }

    vk::RenderingInfo rendering_info {};
    rendering_info.sType = vk::StructureType::eRenderingInfo;
    rendering_info.pNext = nullptr;
    rendering_info.flags = vk::RenderingFlagBits::eContentsSecondaryCommandBuffers;
    rendering_info.renderArea.offset = vk::Offset2D { 0, 0 };
    rendering_info.renderArea.extent = vk::Extent2D { width, height };
    rendering_info.layerCount = 1;
    rendering_info.colorAttachmentCount = 1;
    rendering_info.pColorAttachments = &color_attachment;
    rendering_info.pDepthAttachment = depth_image_view ? &depth_attachment : nullptr;
    rendering_info.pStencilAttachment = nullptr;

    cmd.beginRendering(rendering_info);

    MF_TRACE(Journal::Component::Portal, Journal::Context::Rendering,
        "Began dynamic rendering for window '{}' ({}x{}, depth: {})",
        window->get_create_info().title, width, height,
        depth_image_view ? "yes" : "no");
}

void RenderFlow::release_draw_inputs(CommandBufferID cmd_id)
{
    m_command_relay->memory_barrier(
        cmd_id,
        vk::AccessFlagBits2::eVertexAttributeRead | vk::AccessFlagBits2::eIndexRead
            | vk::AccessFlagBits2::eIndirectCommandRead | vk::AccessFlagBits2::eUniformRead
            | vk::AccessFlagBits2::eShaderRead,
        vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eTransferWrite,
        vk::PipelineStageFlagBits2::eVertexInput | vk::PipelineStageFlagBits2::eVertexShader
            | vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eDrawIndirect,
        vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eTransfer);
}

void RenderFlow::end_rendering(
    CommandBufferID cmd_id,
    const std::shared_ptr<Core::Window>& window)
{
    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    cmd.endRendering();

    release_draw_inputs(cmd_id);

    const auto association = find_window(window);
    if (!association || !association->swapchain_image) {
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "No swapchain image tracked for window '{}'",
            window->get_create_info().title);
        return;
    }

    vk::ImageMemoryBarrier2 post_barrier {};
    post_barrier.oldLayout = vk::ImageLayout::eColorAttachmentOptimal;
    post_barrier.newLayout = vk::ImageLayout::ePresentSrcKHR;
    post_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post_barrier.image = association->swapchain_image;
    post_barrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
    post_barrier.subresourceRange.baseMipLevel = 0;
    post_barrier.subresourceRange.levelCount = 1;
    post_barrier.subresourceRange.baseArrayLayer = 0;
    post_barrier.subresourceRange.layerCount = 1;
    post_barrier.srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
    post_barrier.srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite;
    post_barrier.dstStageMask = vk::PipelineStageFlagBits2::eNone;
    post_barrier.dstAccessMask = vk::AccessFlagBits2::eNone;

    vk::DependencyInfo post_dependency;
    post_dependency.imageMemoryBarrierCount = 1;
    post_dependency.pImageMemoryBarriers = &post_barrier;
    cmd.pipelineBarrier2(post_dependency);

    association->swapchain_image = nullptr;

    MF_TRACE(Journal::Component::Portal, Journal::Context::Rendering,
        "Ended dynamic rendering for window '{}'",
        window->get_create_info().title);
}

namespace {

    /** The use a color image is in now, from the layout it is tracked in. Shader read when it has none. */
    Core::ImageAccess resting_use(const std::shared_ptr<Core::VKImage>& image)
    {
        return Core::image_access_of(image->get_current_layout()).value_or(Core::ImageAccess::SHADER_READ);
    }

    bool drawable_image(const std::shared_ptr<Core::VKImage>& image)
    {
        return image && image->is_initialized() && image->get_image_view();
    }

    bool keeps_depth(const ImageTarget& target, bool use_depth)
    {
        return use_depth && target.sample_depth() && drawable_image(target.depth_image());
    }

}

void RenderFlow::begin_rendering(
    CommandBufferID cmd_id, ImageTarget& target, bool use_depth, uint32_t layer, std::optional<bool> clear,
    bool load_depth, bool store_depth)
{
    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    if (layer >= target.layers()) {
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Cannot begin rendering into layer {} of an image target with {}", layer, target.layers());
        return;
    }

    auto& loom = get_texture_manager();
    const vk::ImageSubresourceRange color_range { vk::ImageAspectFlagBits::eColor, 0, 1, layer, 1 };
    const auto loading = clear.value_or(target.take_clear())
        ? vk::AttachmentLoadOp::eClear
        : vk::AttachmentLoadOp::eLoad;

    std::vector<vk::RenderingAttachmentInfo> color_attachments;
    color_attachments.reserve(target.attachment_count());
    for (size_t index = 0; index < target.attachment_count(); ++index) {
        const auto& image = target.image(index);
        if (!drawable_image(image)) {
            MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
                "Cannot begin rendering into an image target without an initialized image");
            return;
        }

        const vk::ImageView view = loom.attachment_view(image, layer);
        if (!view) {
            MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
                "Cannot begin rendering into an image target without a view of its first level");
            return;
        }

        Core::record_image_barrier(cmd, image->get_image(), color_range,
            resting_use(image), Core::ImageAccess::COLOR_ATTACHMENT);

        vk::RenderingAttachmentInfo attachment {};
        attachment.imageView = view;
        attachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
        attachment.resolveMode = vk::ResolveModeFlagBits::eNone;
        attachment.loadOp = loading;
        attachment.storeOp = vk::AttachmentStoreOp::eStore;
        attachment.clearValue.color = index == 0
            ? vk::ClearColorValue(target.clear_color())
            : vk::ClearColorValue(std::array<float, 4> {});
        color_attachments.push_back(attachment);
    }

    const auto& depth = target.depth_image();
    vk::RenderingAttachmentInfo depth_attachment {};
    if (use_depth && drawable_image(depth)) {
        const vk::ImageSubresourceRange depth_range { depth->get_aspect_flags(), 0, 1, 0, 1 };
        Core::record_image_barrier(cmd, depth->get_image(), depth_range,
            load_depth ? Core::ImageAccess::DEPTH_ATTACHMENT : Core::ImageAccess::UNDEFINED,
            Core::ImageAccess::DEPTH_ATTACHMENT);

        depth_attachment.imageView = depth->get_image_view();
        depth_attachment.imageLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
        depth_attachment.resolveMode = vk::ResolveModeFlagBits::eNone;
        depth_attachment.loadOp = load_depth ? vk::AttachmentLoadOp::eLoad : vk::AttachmentLoadOp::eClear;
        depth_attachment.storeOp = store_depth || target.sample_depth()
            ? vk::AttachmentStoreOp::eStore
            : vk::AttachmentStoreOp::eDontCare;
        depth_attachment.clearValue.depthStencil = vk::ClearDepthStencilValue { 1.0F, 0 };
    }

    vk::RenderingInfo rendering_info {};
    rendering_info.flags = vk::RenderingFlagBits::eContentsSecondaryCommandBuffers;
    rendering_info.renderArea.offset = vk::Offset2D { 0, 0 };
    rendering_info.renderArea.extent = vk::Extent2D { target.width(), target.height() };
    rendering_info.layerCount = 1;
    rendering_info.colorAttachmentCount = static_cast<uint32_t>(color_attachments.size());
    rendering_info.pColorAttachments = color_attachments.data();
    rendering_info.pDepthAttachment = depth_attachment.imageView ? &depth_attachment : nullptr;

    cmd.beginRendering(rendering_info);

    MF_TRACE(Journal::Component::Portal, Journal::Context::Rendering,
        "Began dynamic rendering into an image target ({}x{}, colors: {}, layer: {}, depth: {})",
        target.width(), target.height(), color_attachments.size(), layer,
        depth_attachment.imageView ? "yes" : "no");
}

void RenderFlow::end_rendering(CommandBufferID cmd_id, ImageTarget& target, uint32_t layer, bool depth_kept)
{
    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    cmd.endRendering();

    release_draw_inputs(cmd_id);

    const vk::ImageSubresourceRange color_range { vk::ImageAspectFlagBits::eColor, 0, 1, layer, 1 };
    for (size_t index = 0; index < target.attachment_count(); ++index) {
        const auto& image = target.image(index);
        if (!image || !image->is_initialized()) {
            continue;
        }
        Core::record_image_barrier(cmd, image->get_image(), color_range,
            Core::ImageAccess::COLOR_ATTACHMENT, Core::ImageAccess::SHADER_READ);
        image->set_current_layout(vk::ImageLayout::eShaderReadOnlyOptimal);
    }

    if (depth_kept) {
        const auto& depth = target.depth_image();
        const vk::ImageSubresourceRange depth_range { depth->get_aspect_flags(), 0, 1, 0, 1 };
        Core::record_image_barrier(cmd, depth->get_image(), depth_range,
            Core::ImageAccess::DEPTH_ATTACHMENT, Core::ImageAccess::SHADER_READ);
        depth->set_current_layout(vk::ImageLayout::eShaderReadOnlyOptimal);
    }

    MF_TRACE(Journal::Component::Portal, Journal::Context::Rendering,
        "Ended dynamic rendering into an image target");
}

void RenderFlow::record_mipped_copy(
    CommandBufferID cmd_id, vk::Image source, Core::ImageAccess resting, ImageTarget& into)
{
    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    const auto image = into.image();
    if (!cmd || !image || !source) {
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Cannot copy without a command buffer and both images");
        return;
    }
    m_command_relay->hold_image(cmd_id, image);

    const uint32_t levels = image->get_mip_levels();
    const auto range = [](uint32_t level, uint32_t count) {
        return vk::ImageSubresourceRange { vk::ImageAspectFlagBits::eColor, level, count, 0, 1 };
    };
    const auto blit = [&](vk::Image from, uint32_t from_level, vk::Extent2D from_extent,
                          uint32_t to_level, vk::Extent2D to_extent) {
        vk::ImageBlit region {};
        region.srcSubresource = { vk::ImageAspectFlagBits::eColor, from_level, 0, 1 };
        region.srcOffsets[1] = vk::Offset3D { static_cast<int32_t>(from_extent.width),
            static_cast<int32_t>(from_extent.height), 1 };
        region.dstSubresource = { vk::ImageAspectFlagBits::eColor, to_level, 0, 1 };
        region.dstOffsets[1] = vk::Offset3D { static_cast<int32_t>(to_extent.width),
            static_cast<int32_t>(to_extent.height), 1 };
        cmd.blitImage(from, vk::ImageLayout::eTransferSrcOptimal, image->get_image(),
            vk::ImageLayout::eTransferDstOptimal, region, vk::Filter::eLinear);
    };

    Core::record_image_barrier(cmd, source, range(0, 1), resting, Core::ImageAccess::TRANSFER_SRC);
    Core::record_image_barrier(cmd, image->get_image(), range(0, levels),
        resting_use(image), Core::ImageAccess::TRANSFER_DST);

    vk::Extent2D extent { into.width(), into.height() };
    blit(source, 0, extent, 0, extent);
    for (uint32_t level = 1; level < levels; ++level) {
        Core::record_image_barrier(cmd, image->get_image(), range(level - 1, 1),
            Core::ImageAccess::TRANSFER_DST, Core::ImageAccess::TRANSFER_SRC);
        const vk::Extent2D smaller { std::max(extent.width / 2, 1U), std::max(extent.height / 2, 1U) };
        blit(image->get_image(), level - 1, extent, level, smaller);
        extent = smaller;
    }

    if (levels > 1) {
        Core::record_image_barrier(cmd, image->get_image(), range(0, levels - 1),
            Core::ImageAccess::TRANSFER_SRC, Core::ImageAccess::SHADER_READ);
    }
    Core::record_image_barrier(cmd, image->get_image(), range(levels - 1, 1),
        Core::ImageAccess::TRANSFER_DST, Core::ImageAccess::SHADER_READ);
    image->set_current_layout(vk::ImageLayout::eShaderReadOnlyOptimal);
    Core::record_image_barrier(cmd, source, range(0, 1), Core::ImageAccess::TRANSFER_SRC, resting);
}

void RenderFlow::record_borrowed_scope(
    CommandBufferID cmd_id,
    ImageTarget& target,
    vk::ImageView depth,
    bool depth_drawn,
    std::span<const CommandBufferID> draws)
{
    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Cannot record a borrowed scope without a command buffer");
        return;
    }

    constexpr auto depth_stages = vk::PipelineStageFlagBits2::eEarlyFragmentTests
        | vk::PipelineStageFlagBits2::eLateFragmentTests;
    if (depth && depth_drawn) {
        m_command_relay->memory_barrier(cmd_id,
            vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
            vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
            depth_stages, depth_stages);
    }

    std::vector<vk::RenderingAttachmentInfo> colors(target.attachment_count());
    for (size_t index = 0; index < colors.size(); ++index) {
        const auto& image = target.image(index);
        m_command_relay->hold_image(cmd_id, image);
        Core::record_image_barrier(cmd, image->get_image(), { vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 },
            resting_use(image), Core::ImageAccess::COLOR_ATTACHMENT);

        colors[index].imageView = image->get_image_view();
        colors[index].imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
        colors[index].loadOp = vk::AttachmentLoadOp::eClear;
        colors[index].storeOp = vk::AttachmentStoreOp::eStore;
        colors[index].clearValue.color = vk::ClearColorValue(std::array<float, 4> {});
    }

    vk::RenderingAttachmentInfo depth_attachment {};
    if (depth) {
        depth_attachment.imageView = depth;
        depth_attachment.imageLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
        depth_attachment.loadOp = depth_drawn ? vk::AttachmentLoadOp::eLoad : vk::AttachmentLoadOp::eClear;
        depth_attachment.storeOp = vk::AttachmentStoreOp::eStore;
        depth_attachment.clearValue.depthStencil = vk::ClearDepthStencilValue { 1.0F, 0 };
    }

    vk::RenderingInfo rendering_info {};
    rendering_info.flags = vk::RenderingFlagBits::eContentsSecondaryCommandBuffers;
    rendering_info.renderArea.extent = vk::Extent2D { target.width(), target.height() };
    rendering_info.layerCount = 1;
    rendering_info.colorAttachmentCount = static_cast<uint32_t>(colors.size());
    rendering_info.pColorAttachments = colors.data();
    rendering_info.pDepthAttachment = depth ? &depth_attachment : nullptr;

    cmd.beginRendering(rendering_info);

    std::vector<vk::CommandBuffer> secondaries;
    for (const auto id : draws) {
        if (auto secondary = m_command_relay->get_command_buffer(id)) {
            secondaries.push_back(secondary);
        }
    }
    if (!secondaries.empty()) {
        cmd.executeCommands(secondaries);
    }

    end_rendering(cmd_id, target, 0, false);
}

CommandBufferID RenderFlow::record_resolve(
    const std::string& vertex,
    const std::string& fragment,
    std::span<const std::pair<uint32_t, std::shared_ptr<Core::VKImage>>> reads,
    const BlendAttachmentConfig& blend,
    std::span<const vk::Format> colors,
    uint32_t width,
    uint32_t height)
{
    if (colors.empty() || std::ranges::any_of(reads, [](const auto& read) { return !read.second; })) {
        return INVALID_COMMAND_BUFFER;
    }

    const std::tuple key { vertex, fragment, std::vector<vk::Format>(colors.begin(), colors.end()) };
    const auto& formats = std::get<2>(key);
    const auto matches = [&key](const auto& entry) { return entry.first == key; };
    RenderPipelineID held = INVALID_RENDER_PIPELINE;
    if (const auto resolves = m_resolve_pipelines.read()) {
        if (const auto found = std::ranges::find_if(*resolves, matches); found != resolves->end()) {
            held = found->second;
        }
    }

    if (held == INVALID_RENDER_PIPELINE) {
        RenderPipelineConfig config;
        config.vertex_shader = m_shader_foundry->load_shader(vertex, ShaderStage::VERTEX);
        config.fragment_shader = m_shader_foundry->load_shader(fragment, ShaderStage::FRAGMENT);
        config.topology = PrimitiveTopology::TRIANGLE_LIST;
        config.rasterization.cull_mode = CullMode::NONE;
        config.depth_stencil.depth_test_enable = false;
        config.depth_stencil.depth_write_enable = false;
        config.use_vertex_shader_reflection = false;

        config.blend_attachments.push_back(blend);

        BlendAttachmentConfig untouched;
        untouched.blend_enable = true;
        untouched.src_color_factor = untouched.src_alpha_factor = BlendFactor::ZERO;
        untouched.dst_color_factor = untouched.dst_alpha_factor = BlendFactor::ONE;
        config.blend_attachments.resize(formats.size(), untouched);

        config.descriptor_sets.emplace_back();
        for (const auto& [binding, image] : reads) {
            config.descriptor_sets.front().push_back({ .set = 0,
                .binding = binding,
                .type = vk::DescriptorType::eCombinedImageSampler,
                .buffer_info = {},
                .name = "resolveRead" + std::to_string(binding),
                .count = 1 });
        }

        const auto pipeline = create_pipeline(config, formats, vk::Format::eUndefined, 0U);
        if (pipeline == INVALID_RENDER_PIPELINE) {
            return INVALID_COMMAND_BUFFER;
        }
        m_resolve_pipelines.update([&held, &key, &matches, pipeline](auto& resolves) {
            if (const auto found = std::ranges::find_if(resolves, matches); found != resolves.end()) {
                held = found->second;
                return false;
            }
            held = pipeline;
            resolves.emplace_back(key, pipeline);
            return true;
        });
        if (held != pipeline) {
            destroy_pipeline(pipeline);
            m_shader_foundry->destroy_shader(config.vertex_shader);
            m_shader_foundry->destroy_shader(config.fragment_shader);
        }
    }

    const auto cmd_id = m_command_relay->begin_secondary_commands(std::span<const vk::Format> { formats });
    auto cmd = m_command_relay->get_command_buffer(cmd_id);

    cmd.setViewport(0, vk::Viewport { 0.0F, 0.0F, static_cast<float>(width), static_cast<float>(height), 0.0F, 1.0F });
    cmd.setScissor(0, vk::Rect2D { {}, { width, height } });
    bind_pipeline(cmd_id, held);

    const auto sampler = get_sampler_factory().get_or_create(SamplerPresets::nearest_clamped());
    std::vector<vk::DescriptorImageInfo> images(reads.size());
    std::vector<vk::WriteDescriptorSet> writes(reads.size());
    for (size_t index = 0; index < reads.size(); ++index) {
        const auto& [binding, image] = reads[index];
        images[index] = vk::DescriptorImageInfo {
            sampler, image->get_image_view(), vk::ImageLayout::eShaderReadOnlyOptimal
        };
        writes[index].dstBinding = binding;
        writes[index].descriptorCount = 1;
        writes[index].descriptorType = vk::DescriptorType::eCombinedImageSampler;
        writes[index].pImageInfo = &images[index];
        m_command_relay->hold_image(cmd_id, image);
    }
    push_descriptors(cmd_id, held, writes);
    draw(cmd_id, 3);

    m_command_relay->end_commands(cmd_id);
    return cmd_id;
}

Core::TimelinePoint RenderFlow::draw_image_target(
    ImageTarget& target,
    const std::vector<CommandBufferID>& secondary_ids,
    bool use_depth,
    uint32_t layer,
    std::optional<bool> clear)
{
    std::vector<std::pair<CommandBufferID, bool>> draws;
    draws.reserve(secondary_ids.size());
    for (const auto id : secondary_ids)
        draws.emplace_back(id, use_depth);
    if (draws.empty())
        draws.emplace_back(INVALID_COMMAND_BUFFER, use_depth);

    return draw_image_target_split(target, draws, layer, clear);
}

Core::TimelinePoint RenderFlow::draw_image_target_split(
    ImageTarget& target,
    const std::vector<std::pair<CommandBufferID, bool>>& draws,
    uint32_t layer,
    std::optional<bool> clear,
    const std::function<void(CommandBufferID)>& before,
    const std::vector<Break>& breaks)
{
    const auto primary_id = m_command_relay->begin_commands(CommandRelay::CommandBufferType::GRAPHICS);
    auto primary = m_command_relay->get_command_buffer(primary_id);
    if (!primary) {
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Failed to create a primary command buffer for an image target");
        return {};
    }

    try {
        for (size_t index = 0; index < target.attachment_count(); ++index) {
            m_command_relay->hold_image(primary_id, target.image(index));
        }
        if (target.depth_image())
            m_command_relay->hold_image(primary_id, target.depth_image());

        if (before) {
            before(primary_id);
        }

        size_t drawn = 0;
        bool depth_drawn = false;
        bool opened = false;
        auto pending = breaks.begin();
        auto first = draws.begin();
        do {
            const auto split = pending != breaks.end()
                ? draws.begin() + static_cast<std::ptrdiff_t>(std::min(pending->first, draws.size()))
                : draws.end();
            const bool depth = first != split && first->second;
            const auto last = std::find_if(first, split,
                [depth](const auto& draw) { return draw.second != depth; });
            const bool breaking = pending != breaks.end() && last == split;
            const bool depth_later = pending != breaks.end() || std::any_of(last, draws.end(),
                [](const auto& draw) { return draw.second; });

            begin_rendering(primary_id, target, depth, layer,
                opened ? std::optional<bool> { false } : clear,
                depth && depth_drawn, depth && depth_later);

            std::vector<vk::CommandBuffer> secondaries;
            for (auto draw = first; draw != last; ++draw) {
                if (auto secondary = m_command_relay->get_command_buffer(draw->first))
                    secondaries.push_back(secondary);
            }
            if (!secondaries.empty())
                primary.executeCommands(secondaries);
            drawn += secondaries.size();

            end_rendering(primary_id, target, layer, !depth_later && keeps_depth(target, depth));

            opened = true;
            depth_drawn = depth_drawn || depth;
            first = last;

            if (breaking) {
                depth_drawn = pending->second(primary_id, depth_drawn) || depth_drawn;
                ++pending;
            }
        } while (first != draws.end() || pending != breaks.end());

        const auto fence = m_command_relay->submit_async(primary_id);
        const auto point = m_command_relay->fence_point(fence);
        m_command_relay->release_fence(fence);

        if (target.image()->get_mip_levels() > 1) {
            get_texture_manager().generate_mipmaps(target.image(), target.mip_filter(), SubmitMode::ASYNC);
        }

        MF_RT_DEBUG(Journal::Component::Portal, Journal::Context::Rendering,
            "Drew {} buffers into an image target", drawn);
        return point;
    } catch (const std::exception& e) {
        m_command_relay->retire_after_submit(std::span<const CommandBufferID> { &primary_id, 1 });
        MF_RT_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Failed to draw into an image target: {}", e.what());
        return {};
    }
}

//==============================================================================
// Command Recording
//==============================================================================

void RenderFlow::bind_pipeline(CommandBufferID cmd_id, RenderPipelineID pipeline_id)
{
    const auto pipeline = find_pipeline(pipeline_id);
    if (!pipeline) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid pipeline ID: {}", pipeline_id);
        return;
    }

    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    pipeline->pipeline->bind(cmd);
}

void RenderFlow::bind_vertex_buffers(
    CommandBufferID cmd_id,
    const std::vector<std::shared_ptr<Buffers::VKBuffer>>& buffers,
    uint32_t first_binding)
{
    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    std::vector<vk::Buffer> vk_buffers;
    std::vector<vk::DeviceSize> offsets(buffers.size(), 0);

    vk_buffers.reserve(buffers.size());
    for (const auto& buf : buffers) {
        vk_buffers.push_back(buf->get_buffer());
    }

    cmd.bindVertexBuffers(first_binding, vk_buffers, offsets);
}

void RenderFlow::bind_index_buffer(
    CommandBufferID cmd_id,
    const std::shared_ptr<Buffers::VKBuffer>& buffer,
    vk::IndexType index_type)
{
    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    cmd.bindIndexBuffer(buffer->get_index_buffer(), 0, index_type);
}

std::optional<uint32_t> RenderFlow::first_unwritten_push_binding(
    RenderPipelineID pipeline_id,
    const std::vector<vk::WriteDescriptorSet>& writes) const
{
    const auto pipeline = find_pipeline(pipeline_id);
    if (!pipeline || !pipeline->push_set) {
        return std::nullopt;
    }

    for (const uint32_t required : pipeline->push_required) {
        const bool written = std::ranges::any_of(writes, [required](const vk::WriteDescriptorSet& write) {
            return write.dstBinding == required;
        });
        if (!written) {
            return required;
        }
    }

    return std::nullopt;
}

void RenderFlow::push_descriptors(
    CommandBufferID cmd_id,
    RenderPipelineID pipeline_id,
    const std::vector<vk::WriteDescriptorSet>& writes,
    std::span<const SlotLease> leases)
{
    const auto pipeline = find_pipeline(pipeline_id);
    if (!pipeline) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid pipeline ID: {}", pipeline_id);
        return;
    }

    if (!pipeline->push_set) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Pipeline {} has no push descriptor set", pipeline_id);
        return;
    }

    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    pipeline->pipeline->push_descriptors(cmd, *pipeline->push_set, writes);

    for (const auto& lease : leases) {
        m_command_relay->hold_until_complete(cmd_id, lease);
    }
}

void RenderFlow::bind_descriptor_sets(
    CommandBufferID cmd_id,
    RenderPipelineID pipeline_id,
    const std::vector<DescriptorSetID>& descriptor_sets,
    uint32_t first_set)
{
    const auto pipeline = find_pipeline(pipeline_id);
    if (!pipeline) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid pipeline ID: {}", pipeline_id);
        return;
    }

    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    std::vector<vk::DescriptorSet> vk_sets;
    vk_sets.reserve(descriptor_sets.size());
    for (auto ds_id : descriptor_sets) {
        vk_sets.push_back(m_shader_foundry->get_descriptor_set(ds_id));
    }

    cmd.bindDescriptorSets(
        vk::PipelineBindPoint::eGraphics,
        pipeline->layout,
        first_set,
        vk_sets,
        nullptr);
}

void RenderFlow::push_constants(
    CommandBufferID cmd_id,
    RenderPipelineID pipeline_id,
    const void* data,
    size_t size,
    uint32_t offset)
{
    const auto pipeline = find_pipeline(pipeline_id);
    if (!pipeline) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid pipeline ID: {}", pipeline_id);
        return;
    }

    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    cmd.pushConstants(
        pipeline->layout,
        pipeline->push_constant_stages,
        offset,
        static_cast<uint32_t>(size),
        data);
}

void RenderFlow::draw(
    CommandBufferID cmd_id,
    uint32_t vertex_count,
    uint32_t instance_count,
    uint32_t first_vertex,
    uint32_t first_instance)
{
    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    cmd.draw(vertex_count, instance_count, first_vertex, first_instance);
}

void RenderFlow::draw_indexed(
    CommandBufferID cmd_id,
    uint32_t index_count,
    uint32_t instance_count,
    uint32_t first_index,
    int32_t vertex_offset,
    uint32_t first_instance)
{
    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        return;
    }

    cmd.drawIndexed(index_count, instance_count, first_index,
        vertex_offset, first_instance);
}

void RenderFlow::draw_mesh_tasks(
    CommandBufferID cmd_id,
    uint32_t group_count_x,
    uint32_t group_count_y,
    uint32_t group_count_z)
{
    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    cmd.drawMeshTasksEXT(group_count_x, group_count_y, group_count_z);
}

void RenderFlow::draw_mesh_tasks_indirect(
    CommandBufferID cmd_id,
    const std::shared_ptr<Buffers::VKBuffer>& buffer,
    vk::DeviceSize offset,
    uint32_t draw_count,
    uint32_t stride)
{
    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd || !buffer)
        return;

    cmd.drawMeshTasksIndirectEXT(buffer->get_buffer(), offset, draw_count, stride);
}

//==========================================================================
// Window Rendering Registration
//==========================================================================

void RenderFlow::register_window_for_rendering(const std::shared_ptr<Core::Window>& window)
{
    if (!window) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Cannot register null window");
        return;
    }

    if (!window->is_graphics_registered()) {
        MF_WARN(Journal::Component::Portal, Journal::Context::Rendering,
            "Window '{}' not registered with graphics backend yet.",
            window->get_create_info().title);
    }

    if (add_window(window)) {
        MF_INFO(Journal::Component::Portal, Journal::Context::Rendering,
            "Registered window '{}' for dynamic rendering",
            window->get_create_info().title);
    }
}

void RenderFlow::unregister_window(const std::shared_ptr<Core::Window>& window)
{
    if (!window) {
        return;
    }

    if (Memory::take_from(m_window_associations, window)) {
        MF_DEBUG(Journal::Component::Portal, Journal::Context::Rendering,
            "Unregistered window '{}' from rendering",
            window->get_create_info().title);
    }
}

bool RenderFlow::is_window_registered(const std::shared_ptr<Core::Window>& window) const
{
    return window && find_window(window);
}

std::vector<std::shared_ptr<Core::Window>> RenderFlow::get_registered_windows() const
{
    std::vector<std::shared_ptr<Core::Window>> windows;

    if (const auto associations = m_window_associations.read()) {
        windows.reserve(associations->size());
        for (const auto& [key, association] : *associations) {
            if (auto window = association->window.lock()) {
                windows.push_back(window);
            }
        }
    }

    return windows;
}

std::shared_ptr<RenderFlow::WindowRenderAssociation> RenderFlow::find_window(
    const std::shared_ptr<Core::Window>& window) const
{
    return Memory::find_in(m_window_associations, window).value_or(nullptr);
}

bool RenderFlow::add_window(const std::shared_ptr<Core::Window>& window)
{
    if (find_window(window)) {
        return false;
    }

    const auto association = std::make_shared<WindowRenderAssociation>(WindowRenderAssociation { .window = window });
    return m_window_associations.update([&window, &association](auto& associations) {
        if (associations.find(window) != associations.end()) {
            return false;
        }
        associations.insert_or_assign(window, association);
        return true;
    });
}

vk::ImageView RenderFlow::get_current_image_view(const std::shared_ptr<Core::Window>& window)
{
    if (!m_display_service) {
        return nullptr;
    }
    auto view_ptr = m_display_service->get_current_image_view(window);
    if (!view_ptr) {
        return nullptr;
    }
    return *static_cast<vk::ImageView*>(view_ptr);
}

//==============================================================================
// Convenience Methods
//==============================================================================

std::vector<DescriptorSetID> RenderFlow::allocate_pipeline_descriptors(
    RenderPipelineID pipeline_id,
    uint32_t first_layout_index)
{
    const auto pipeline = find_pipeline(pipeline_id);
    if (!pipeline) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
            "Invalid pipeline ID: {}", pipeline_id);
        return {};
    }

    const auto& layouts = pipeline->layouts;
    std::vector<DescriptorSetID> descriptor_set_ids;

    for (uint32_t i = first_layout_index; i < layouts.size(); ++i) {
        if (pipeline->push_set && *pipeline->push_set == i) {
            continue;
        }
        auto ds_id = m_shader_foundry->allocate_descriptor_set(layouts[i]);
        if (ds_id == INVALID_DESCRIPTOR_SET) {
            MF_ERROR(Journal::Component::Portal, Journal::Context::Rendering,
                "Failed to allocate descriptor set for pipeline {}", pipeline_id);
            return {};
        }
        descriptor_set_ids.push_back(ds_id);
    }

    MF_DEBUG(Journal::Component::Portal, Journal::Context::Rendering,
        "Allocated {} descriptor sets for pipeline {} (starting at layout index {})",
        descriptor_set_ids.size(), pipeline_id, first_layout_index);

    return descriptor_set_ids;
}

} // namespace MayaFlux::Portal::Graphics
