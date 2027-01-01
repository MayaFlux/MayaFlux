#include "CommandRelay.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/BackendResoureManager.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKCommandManager.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKContext.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VulkanBackend.hpp"
#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::Graphics {

CommandRelay& CommandRelay::instance()
{
    static CommandRelay relay;
    return relay;
}

CommandRelay::~CommandRelay()
{
    shutdown();
}

bool CommandRelay::initialize(const std::shared_ptr<Core::VulkanBackend>& backend)
{
    if (!backend) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
            "Cannot initialize CommandRelay with null backend");
        return false;
    }

    if (m_backend) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "CommandRelay already initialized");
        return true;
    }

    m_backend = backend;
    m_graphics_queue = m_backend->get_context().get_graphics_queue();
    m_compute_queue = m_backend->get_context().get_compute_queue();
    m_transfer_queue = m_backend->get_context().get_transfer_queue();

    MF_INFO(Journal::Component::Portal, Journal::Context::API, "CommandRelay initialized");
    return true;
}

void CommandRelay::stop()
{
    if (!m_backend) {
        return;
    }

    get_device().waitIdle();
    free_all_command_buffers();
}

void CommandRelay::shutdown()
{
    if (!m_backend) {
        return;
    }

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
            MF_WARN(Journal::Component::Portal, Journal::Context::API,
                "{} command buffers still exist during shutdown - freeing now",
                unreleased);
        }
    }
    if (any_commands) {
        free_all_command_buffers();
    }

    cleanup_sync_objects();

    m_finished_timestamps.reset();
    m_backend = nullptr;

    MF_INFO(Journal::Component::Portal, Journal::Context::API, "CommandRelay shutdown complete");
}

//==============================================================================
// Command Recording
//==============================================================================

CommandBufferID CommandRelay::begin_commands(CommandBufferType type)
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

CommandBufferID CommandRelay::begin_compute_commands(bool isolated)
{
    return begin_commands(isolated && m_compute_queue != m_graphics_queue
            ? CommandBufferType::COMPUTE
            : CommandBufferType::GRAPHICS);
}

CommandBufferID CommandRelay::begin_secondary_commands(
    vk::Format color_format,
    vk::Format depth_format)
{
    return begin_secondary_commands(std::span<const vk::Format> { &color_format, 1 }, depth_format);
}

CommandBufferID CommandRelay::begin_secondary_commands(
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

vk::CommandBuffer CommandRelay::get_command_buffer(CommandBufferID cmd_id)
{
    const auto state = find_command(cmd_id);
    return state ? state->cmd : vk::CommandBuffer {};
}

std::shared_ptr<CommandRelay::CommandBufferState> CommandRelay::find_command(CommandBufferID cmd_id) const
{
    return Memory::find_in(m_command_buffers, cmd_id).value_or(nullptr);
}

CommandBufferID CommandRelay::add_command(std::shared_ptr<CommandBufferState> state)
{
    const CommandBufferID id = m_next_command_id++;
    Memory::put_in(m_command_buffers, id, state);
    return id;
}

bool CommandRelay::end_commands(CommandBufferID cmd_id)
{
    const auto state = find_command(cmd_id);
    if (!state || !state->is_active) {
        return false;
    }

    state->cmd.end();
    state->is_active = false;
    return true;
}

void CommandRelay::free_all_command_buffers()
{
    if (!m_backend) {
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

    MF_INFO(Journal::Component::Portal, Journal::Context::API,
        "Freed all command buffers");
}

//==============================================================================
// Synchronization
//==============================================================================

void CommandRelay::retire_after_submit(std::span<const CommandBufferID> cmd_ids)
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

Core::TimelinePoint CommandRelay::flush_deferred()
{
    return m_backend->get_command_manager().flush_deferred(m_graphics_queue);
}

void CommandRelay::release_after_submit(std::function<void()> release)
{
    if (!is_initialized()) {
        return;
    }

    auto& cmd_manager = m_backend->get_command_manager();
    cmd_manager.retire_resource(std::move(release), cmd_manager.submitted());
}

void CommandRelay::wait_submitted()
{
    auto& cmd_manager = m_backend->get_command_manager();
    cmd_manager.wait(cmd_manager.submitted());
}

void CommandRelay::hold_until_complete(CommandBufferID cmd_id, SlotLease hold)
{
    if (!hold) {
        return;
    }

    if (const auto state = find_command(cmd_id)) {
        state->holds.push_back(std::move(hold));
    }
}

void CommandRelay::hold_image(CommandBufferID cmd_id, const std::shared_ptr<Core::VKImage>& image)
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

Core::TimelinePoint CommandRelay::submit_state(
    const CommandBufferState& state,
    std::span<const vk::SemaphoreSubmitInfo> signals)
{
    const CommandBufferState* const states[] = { &state };
    return submit_states(states, signals);
}

Core::TimelinePoint CommandRelay::submit_states(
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

void CommandRelay::wait_on(CommandBufferID cmd_id, Core::TimelinePoint after, vk::PipelineStageFlags2 stage)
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

void CommandRelay::set_host_consumed(CommandBufferID cmd_id)
{
    if (const auto state = find_command(cmd_id)) {
        state->host_consumed = true;
    }
}

uint32_t CommandRelay::queue_family(CommandBufferID cmd_id) const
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

void CommandRelay::collect_retired_commands()
{
    if (m_retired_commands.empty()) {
        return;
    }

    const auto& cmd_manager = m_backend->get_command_manager();
    m_retired_commands.sweep(
        [&cmd_manager](RetiredCommand& retired) { return cmd_manager.is_complete(retired.completion); },
        [this](RetiredCommand& retired) { release_command(retired.cmd_id); });
}

void CommandRelay::release_command(CommandBufferID cmd_id)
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

void CommandRelay::submit_and_wait(CommandBufferID cmd_id)
{
    const auto state = find_command(cmd_id);
    if (!state || !state->is_active) {
        return;
    }

    auto& cmd_manager = m_backend->get_command_manager();

    state->cmd.end();

    const Core::TimelinePoint point = submit_state(*state);
    if (!point) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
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

FenceID CommandRelay::submit_async(CommandBufferID cmd_id)
{
    const auto state = find_command(cmd_id);
    if (!state || !state->is_active) {
        return INVALID_FENCE;
    }

    state->cmd.end();

    const FenceID fence_id = m_next_fence_id++;

    const Core::TimelinePoint point = submit_state(*state);
    if (!point) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
            "Failed to submit command buffer");
        return INVALID_FENCE;
    }

    Memory::put_in(m_fences, fence_id, FenceState { .point = point, .cmd_id = cmd_id });
    state->is_active = false;

    return fence_id;
}

FenceID CommandRelay::submit_async(std::span<const CommandBufferID> cmd_ids)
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
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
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

SemaphoreID CommandRelay::submit_with_signal(CommandBufferID cmd_id)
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
        MF_ERROR(Journal::Component::Portal, Journal::Context::API,
            "Failed to submit command buffer");
        return INVALID_SEMAPHORE;
    }

    state->is_active = false;

    return semaphore_id;
}

void CommandRelay::wait_for_fence(FenceID fence_id)
{
    if (const auto fence = Memory::find_in(m_fences, fence_id)) {
        m_backend->get_command_manager().wait(fence->point);
    }
}

Core::TimelinePoint CommandRelay::fence_point(FenceID fence_id) const
{
    const auto fence = Memory::find_in(m_fences, fence_id);
    return fence ? fence->point : Core::TimelinePoint {};
}

void CommandRelay::wait_for(Core::TimelinePoint point) const
{
    if (point && is_initialized()) {
        m_backend->get_command_manager().wait(point);
    }
}

bool CommandRelay::is_complete(Core::TimelinePoint point) const
{
    return !point || !is_initialized() || m_backend->get_command_manager().is_complete(point);
}

void CommandRelay::wait_for_fences(const std::vector<FenceID>& fence_ids)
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

void CommandRelay::release_fence(FenceID fence_id)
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

bool CommandRelay::is_fence_signaled(FenceID fence_id)
{
    const auto fence = Memory::find_in(m_fences, fence_id);
    return fence && m_backend->get_command_manager().is_complete(fence->point);
}

CommandBufferID CommandRelay::begin_commands_with_wait(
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

vk::Semaphore CommandRelay::get_semaphore_handle(SemaphoreID semaphore_id)
{
    const auto semaphore = Memory::find_in(m_semaphores, semaphore_id);
    return semaphore ? semaphore->semaphore : vk::Semaphore {};
}

void CommandRelay::cleanup_sync_objects()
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

    MF_DEBUG(Journal::Component::Portal, Journal::Context::API,
        "Cleaned up sync objects");
}

//==============================================================================
// Memory Barriers
//==============================================================================

void CommandRelay::buffer_barrier(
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

void CommandRelay::buffer_barrier(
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

void CommandRelay::memory_barrier(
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

void CommandRelay::image_barrier(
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

vk::Queue CommandRelay::get_graphics_queue() const { return m_graphics_queue; }
vk::Queue CommandRelay::get_compute_queue() const { return m_compute_queue; }
vk::Queue CommandRelay::get_transfer_queue() const { return m_transfer_queue; }

//==============================================================================
// Profiling
//==============================================================================

void CommandRelay::begin_timestamp(CommandBufferID cmd_id, const std::string& label)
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

void CommandRelay::end_timestamp(CommandBufferID cmd_id, const std::string& label)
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

CommandRelay::TimestampResult CommandRelay::get_timestamp_result(CommandBufferID cmd_id, const std::string& label)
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

CommandRelay::TimestampResult CommandRelay::resolve_timestamp(const CommandBufferState& state, const std::string& label, bool wait)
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

vk::Device CommandRelay::get_device() const
{
    return m_backend->get_context().get_device();
}

vk::PhysicalDevice CommandRelay::get_physical_device() const
{
    return m_backend->get_context().get_physical_device();
}

} // namespace MayaFlux::Portal::Graphics
