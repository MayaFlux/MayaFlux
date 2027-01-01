#include "ComputePress.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKComputePipeline.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKDescriptorManager.hpp"
#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::Graphics {

ComputePress& ComputePress::instance()
{
    static ComputePress press;
    return press;
}

bool ComputePress::s_initialized = false;

bool ComputePress::initialize()
{
    if (s_initialized) {
        MF_WARN(Journal::Component::Portal, Journal::Context::GPUCompute,
            "ComputePress already initialized (static flag)");
        return true;
    }

    auto* foundry = &get_shader_foundry();
    auto* relay = &get_command_relay();
    if (!foundry->is_initialized() || !relay->is_initialized()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Cannot initialize ComputePress: ShaderFoundry and CommandRelay have to be initialized first");
        return false;
    }

    m_shader_foundry = foundry;
    m_command_relay = relay;
    m_descriptor_manager = std::make_shared<Core::VKDescriptorManager>();
    m_descriptor_manager->initialize(m_command_relay->get_device(), 1024);

    s_initialized = true;

    MF_INFO(Journal::Component::Portal, Journal::Context::GPUCompute,
        "ComputePress initialized");
    return true;
}

void ComputePress::stop()
{
    if (!s_initialized) {
        return;
    }

    MF_DEBUG(Journal::Component::Portal, Journal::Context::GPUCompute,
        "ComputePress stopped");
}

void ComputePress::shutdown()
{
    if (!s_initialized) {
        return;
    }

    MF_INFO(Journal::Component::Portal, Journal::Context::GPUCompute,
        "Shutting down ComputePress...");

    if (!m_shader_foundry || !m_shader_foundry->is_initialized() || !m_command_relay->is_initialized()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Cannot shutdown ComputePress: ShaderFoundry or CommandRelay has shut down before it");
        return;
    }

    auto device = m_command_relay->get_device();

    if (!device) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Cannot shutdown ComputePress: Vulkan device is null");
        return;
    }

    cleanup_pipelines();

    if (m_descriptor_manager && device) {
        m_descriptor_manager->cleanup(device);
        m_descriptor_manager.reset();
    }

    m_pipelines.reset();
    m_shader_foundry = nullptr;
    m_command_relay = nullptr;

    s_initialized = false;

    MF_INFO(Journal::Component::Portal, Journal::Context::GPUCompute,
        "ComputePress shutdown complete");
}

//==============================================================================
// Pipeline Creation
//==============================================================================

ComputePipelineID ComputePress::create_pipeline(
    ShaderID shader_id,
    const std::vector<std::vector<DescriptorBindingInfo>>& descriptor_sets,
    size_t push_constant_size,
    std::optional<size_t> push_set)
{
    if (!is_initialized()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "ComputePress not initialized");
        return INVALID_COMPUTE_PIPELINE;
    }

    if (push_set && (*push_set >= descriptor_sets.size()
            || (*push_set != 0 && *push_set != descriptor_sets.size() - 1))) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Push set {} must be the first or last of {} descriptor sets",
            *push_set, descriptor_sets.size());
        return INVALID_COMPUTE_PIPELINE;
    }

    auto shader_module = m_shader_foundry->get_vk_shader_module(shader_id);
    if (!shader_module) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid shader ID: {}", shader_id);
        return INVALID_COMPUTE_PIPELINE;
    }

    auto stage = m_shader_foundry->get_shader_stage(shader_id);
    if (stage != ShaderStage::COMPUTE) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Shader is not a compute shader (stage: {})", static_cast<int>(stage));
        return INVALID_COMPUTE_PIPELINE;
    }

    for (const auto& range : m_shader_foundry->get_shader_reflection(shader_id).push_constant_ranges) {
        push_constant_size = std::max(push_constant_size, static_cast<size_t>(range.offset) + range.size);
    }

    const size_t push_limit = m_command_relay->get_physical_device().getProperties().limits.maxPushConstantsSize;
    if (push_constant_size > push_limit) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "{} bytes of push constants exceed the device limit of {}",
            push_constant_size, push_limit);
        return INVALID_COMPUTE_PIPELINE;
    }

    auto state = std::make_shared<PipelineState>();
    state->shader_id = shader_id;
    state->push_set = push_set;

    auto device = m_command_relay->get_device();

    for (size_t set_index = 0; set_index < descriptor_sets.size(); ++set_index) {
        const auto& set_bindings = descriptor_sets[set_index];
        Core::DescriptorSetLayoutConfig layout_config;
        layout_config.push_descriptor = push_set && *push_set == set_index;

        for (const auto& binding : set_bindings) {
            layout_config.add_binding(
                binding.binding,
                binding.type,
                vk::ShaderStageFlagBits::eCompute,
                1);
        }

        state->layouts.push_back(m_descriptor_manager->create_layout(device, layout_config));
    }

    Core::ComputePipelineConfig pipeline_config;
    pipeline_config.shader = shader_module;
    pipeline_config.set_layouts = state->layouts;
    pipeline_config.cache = m_shader_foundry->get_pipeline_cache();

    if (push_constant_size > 0) {
        pipeline_config.add_push_constant(
            vk::ShaderStageFlagBits::eCompute,
            static_cast<uint32_t>(push_constant_size));
    }

    state->pipeline = std::make_shared<Core::VKComputePipeline>();
    if (!state->pipeline->create(device, pipeline_config)) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Failed to create compute pipeline");
        return INVALID_COMPUTE_PIPELINE;
    }

    state->layout = state->pipeline->get_layout();
    state->push_constant_size = push_constant_size;

    const ComputePipelineID id = m_next_pipeline_id++;
    const size_t set_count = state->layouts.size();
    Memory::put_in(m_pipelines, id, std::shared_ptr<const PipelineState>(std::move(state)));

    MF_INFO(Journal::Component::Portal, Journal::Context::GPUCompute,
        "Created compute pipeline (ID: {}, {} descriptor sets, {} bytes push constants)",
        id, set_count, push_constant_size);

    return id;
}

ComputePipelineID ComputePress::create_pipeline_auto(
    ShaderID shader_id,
    size_t push_constant_size,
    std::optional<size_t> push_set)
{
    if (!is_initialized()) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "ComputePress not initialized");
        return INVALID_COMPUTE_PIPELINE;
    }

    auto reflection = m_shader_foundry->get_shader_reflection(shader_id);

    std::map<uint32_t, std::vector<DescriptorBindingInfo>> bindings_by_set;
    for (const auto& binding : reflection.descriptor_bindings) {
        DescriptorBindingInfo config;
        config.set = binding.set;
        config.binding = binding.binding;
        config.type = binding.type;
        bindings_by_set[binding.set].push_back(config);
    }

    std::vector<std::vector<DescriptorBindingInfo>> descriptor_sets;
    descriptor_sets.reserve(bindings_by_set.size());
    for (const auto& [set_index, bindings] : bindings_by_set) {
        descriptor_sets.push_back(bindings);
    }

    size_t pc_size = push_constant_size;
    if (pc_size == 0 && !reflection.push_constant_ranges.empty()) {
        pc_size = reflection.push_constant_ranges[0].size;
    }

    MF_DEBUG(Journal::Component::Portal, Journal::Context::GPUCompute,
        "Auto-creating pipeline: {} descriptor sets, {} bindings total",
        descriptor_sets.size(), reflection.descriptor_bindings.size());

    return create_pipeline(shader_id, descriptor_sets, pc_size, push_set);
}

void ComputePress::destroy_pipeline(ComputePipelineID pipeline_id)
{
    const auto taken = Memory::take_from(m_pipelines, pipeline_id);
    if (!taken) {
        return;
    }

    if (auto pipeline = (*taken)->pipeline) {
        /** Held by the release action, which cleans up whether it runs or is dropped at shutdown. */
        const std::shared_ptr<void> held(nullptr,
            [pipeline, device = m_command_relay->get_device()](void*) { pipeline->cleanup(device); });
        m_command_relay->release_after_submit([held] { });
    }

    MF_DEBUG(Journal::Component::Portal, Journal::Context::GPUCompute,
        "Destroyed compute pipeline (ID: {})", pipeline_id);
}

std::shared_ptr<const ComputePress::PipelineState> ComputePress::find_pipeline(ComputePipelineID pipeline_id) const
{
    return Memory::find_in(m_pipelines, pipeline_id).value_or(nullptr);
}

void ComputePress::cleanup_pipelines()
{
    auto device = m_command_relay->get_device();

    if (const auto pipelines = m_pipelines.read()) {
        for (const auto& [id, state] : *pipelines) {
            if (state->pipeline) {
                state->pipeline->cleanup(device);
            }
        }
    }

    MF_DEBUG(Journal::Component::Portal, Journal::Context::GPUCompute,
        "Cleaned up all compute pipelines");
}

//==============================================================================
// Pipeline Binding
//==============================================================================

void ComputePress::bind_pipeline(CommandBufferID cmd_id, ComputePipelineID pipeline_id)
{
    const auto pipeline = find_pipeline(pipeline_id);
    if (!pipeline) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid pipeline ID: {}", pipeline_id);
        return;
    }

    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    pipeline->pipeline->bind(cmd);
}

void ComputePress::bind_descriptor_sets(
    CommandBufferID cmd_id,
    ComputePipelineID pipeline_id,
    const std::vector<DescriptorSetID>& descriptor_set_ids)
{
    const auto pipeline = find_pipeline(pipeline_id);
    if (!pipeline) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid pipeline ID: {}", pipeline_id);
        return;
    }

    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    std::vector<vk::DescriptorSet> vk_sets;
    for (auto ds_id : descriptor_set_ids) {
        vk_sets.push_back(m_shader_foundry->get_descriptor_set(ds_id));
    }

    const auto& layouts = pipeline->layouts;
    const size_t bindable_layouts = layouts.size() - (pipeline->push_set.has_value() ? 1U : 0U);
    if (vk_sets.empty() && (pipeline->push_set.has_value() || bindable_layouts == 0)) {
        return;
    }

    const uint32_t first_set = pipeline->push_set == 0U ? 1U : 0U;
    pipeline->pipeline->bind_descriptor_sets(cmd, vk_sets, first_set);
}

void ComputePress::push_descriptors(
    CommandBufferID cmd_id,
    ComputePipelineID pipeline_id,
    const std::vector<PushDescriptorWrite>& writes,
    std::span<const SlotLease> leases)
{
    const auto pipeline = find_pipeline(pipeline_id);
    if (!pipeline) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid pipeline ID: {}", pipeline_id);
        return;
    }

    if (!pipeline->push_set) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Pipeline {} has no push descriptor set", pipeline_id);
        return;
    }

    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    std::vector<vk::WriteDescriptorSet> vk_writes;
    vk_writes.reserve(writes.size());
    for (const auto& write : writes) {
        vk::WriteDescriptorSet vk_write {};
        vk_write.dstBinding = write.binding;
        vk_write.descriptorCount = 1;
        vk_write.descriptorType = write.type;

        switch (write.type) {
        case vk::DescriptorType::eSampler:
        case vk::DescriptorType::eCombinedImageSampler:
        case vk::DescriptorType::eSampledImage:
        case vk::DescriptorType::eStorageImage:
        case vk::DescriptorType::eInputAttachment:
            vk_write.pImageInfo = &write.image;
            break;
        default:
            vk_write.pBufferInfo = &write.buffer;
            break;
        }

        vk_writes.push_back(vk_write);
    }

    pipeline->pipeline->push_descriptors(
        cmd, static_cast<uint32_t>(*pipeline->push_set), vk_writes);

    for (const auto& lease : leases) {
        m_command_relay->hold_until_complete(cmd_id, lease);
    }
}

void ComputePress::push_constants(
    CommandBufferID cmd_id,
    ComputePipelineID pipeline_id,
    const void* data,
    size_t size)
{
    const auto pipeline = find_pipeline(pipeline_id);
    if (!pipeline) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid pipeline ID: {}", pipeline_id);
        return;
    }

    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    pipeline->pipeline->push_constants(
        cmd,
        vk::ShaderStageFlagBits::eCompute,
        0,
        static_cast<uint32_t>(size),
        data);
}

void ComputePress::push_constants(
    CommandBufferID cmd_id,
    ComputePipelineID pipeline_id,
    const void* data,
    size_t size,
    uint32_t offset)
{
    const auto pipeline = find_pipeline(pipeline_id);
    if (!pipeline) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid pipeline ID: {}", pipeline_id);
        return;
    }

    if (static_cast<size_t>(offset) + size > pipeline->push_constant_size) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Push constant range [{}, {}) exceeds the {} bytes declared for pipeline {}",
            offset, static_cast<size_t>(offset) + size,
            pipeline->push_constant_size, pipeline_id);
        return;
    }

    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    pipeline->pipeline->push_constants(
        cmd,
        vk::ShaderStageFlagBits::eCompute,
        offset,
        static_cast<uint32_t>(size),
        data);
}

//==============================================================================
// Dispatch
//==============================================================================

void ComputePress::dispatch(CommandBufferID cmd_id, uint32_t x, uint32_t y, uint32_t z)
{
    if (!is_initialized()) {
        return;
    }

    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    cmd.dispatch(x, y, z);

    MF_DEBUG(Journal::Component::Portal, Journal::Context::GPUCompute,
        "Dispatched compute: {}x{}x{} workgroups", x, y, z);
}

void ComputePress::dispatch_indirect(
    CommandBufferID cmd_id,
    vk::Buffer indirect_buffer,
    vk::DeviceSize offset)
{
    if (!is_initialized()) {
        return;
    }

    auto cmd = m_command_relay->get_command_buffer(cmd_id);
    if (!cmd) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid command buffer ID: {}", cmd_id);
        return;
    }

    cmd.dispatchIndirect(indirect_buffer, offset);

    MF_DEBUG(Journal::Component::Portal, Journal::Context::GPUCompute,
        "Dispatched compute indirect from buffer");
}

//==============================================================================
// Convenience Wrappers
//==============================================================================

std::vector<DescriptorSetID> ComputePress::allocate_pipeline_descriptors(ComputePipelineID pipeline_id)
{
    const auto pipeline = find_pipeline(pipeline_id);
    if (!pipeline) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
            "Invalid pipeline ID: {}", pipeline_id);
        return {};
    }

    std::vector<DescriptorSetID> descriptor_set_ids;
    for (size_t layout_index = 0; layout_index < pipeline->layouts.size(); ++layout_index) {
        if (pipeline->push_set == layout_index) {
            continue;
        }

        auto ds_id = m_shader_foundry->allocate_descriptor_set(pipeline->layouts[layout_index]);
        if (ds_id == INVALID_DESCRIPTOR_SET) {
            MF_ERROR(Journal::Component::Portal, Journal::Context::GPUCompute,
                "Failed to allocate descriptor set for pipeline {}", pipeline_id);
            return {};
        }
        descriptor_set_ids.push_back(ds_id);
    }

    MF_DEBUG(Journal::Component::Portal, Journal::Context::GPUCompute,
        "Allocated {} descriptor sets for pipeline {}",
        descriptor_set_ids.size(), pipeline_id);

    return descriptor_set_ids;
}

void ComputePress::bind_all(
    CommandBufferID cmd_id,
    ComputePipelineID pipeline_id,
    const std::vector<DescriptorSetID>& descriptor_set_ids,
    const void* push_constants_data,
    size_t push_constant_size)
{
    bind_pipeline(cmd_id, pipeline_id);
    bind_descriptor_sets(cmd_id, pipeline_id, descriptor_set_ids);

    if (push_constants_data && push_constant_size > 0) {
        this->push_constants(cmd_id, pipeline_id, push_constants_data, push_constant_size);
    }
}

void ComputePress::record_sequence(
    CommandBufferID cmd_id,
    const std::vector<ComputeStage>& stages,
    bool more_beside)
{
    if (!is_initialized()) {
        return;
    }

    auto& relay = *m_command_relay;

    for (size_t i = 0; i < stages.size(); ++i) {
        const auto& stage = stages[i];

        bind_all(
            cmd_id,
            stage.pipeline_id,
            stage.descriptor_set_ids,
            stage.push_constant_data.empty() ? nullptr : stage.push_constant_data.data(),
            stage.push_constant_data.size());

        if (!stage.push_writes.empty()) {
            push_descriptors(cmd_id, stage.pipeline_id, stage.push_writes);
        }

        if (stage.indirect.buffer) {
            relay.buffer_barrier(
                cmd_id,
                stage.indirect.buffer,
                vk::AccessFlagBits2::eShaderWrite,
                vk::AccessFlagBits2::eIndirectCommandRead,
                vk::PipelineStageFlagBits2::eComputeShader,
                vk::PipelineStageFlagBits2::eDrawIndirect);
            dispatch_indirect(cmd_id, stage.indirect.buffer, stage.indirect.offset);
        } else {
            dispatch(cmd_id, stage.groups[0], stage.groups[1], stage.groups[2]);
        }

        const bool runs_on = i + 1 < stages.size() ? stages[i + 1].concurrent : more_beside;
        if (!runs_on) {
            relay.memory_barrier(
                cmd_id,
                vk::AccessFlagBits2::eShaderWrite,
                vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eIndirectCommandRead,
                vk::PipelineStageFlagBits2::eComputeShader,
                vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eDrawIndirect);
        }

        MF_DEBUG(Journal::Component::Portal, Journal::Context::GPUCompute,
            "record_sequence: stage {} of {} recorded", i + 1, stages.size());
    }
}

} // namespace MayaFlux::Portal::Graphics
