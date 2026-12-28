#include "BackendResoureManager.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKCommandManager.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKContext.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"

#include "MayaFlux/Buffers/VKBuffer.hpp"
#include "MayaFlux/Journal/Archivist.hpp"

#include <vulkan/vulkan_format_traits.hpp>
#include "MayaFlux/Registry/Service/BufferService.hpp"

namespace MayaFlux::Core {

namespace {
    struct FencedSubmission {
        vk::CommandBuffer cmd;
        TimelinePoint point {};
    };

    void record_barrier(
        vk::CommandBuffer cmd,
        vk::ImageMemoryBarrier2& barrier,
        vk::PipelineStageFlags2 src_stage,
        vk::PipelineStageFlags2 dst_stage)
    {
        barrier.srcStageMask = src_stage;
        barrier.dstStageMask = dst_stage;

        vk::DependencyInfo dependency {};
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &barrier;
        cmd.pipelineBarrier2(dependency);
    }

    void record_access_barrier(
        vk::CommandBuffer cmd,
        vk::Image image,
        const vk::ImageSubresourceRange& range,
        ImageAccess from,
        ImageAccess to)
    {
        record_image_barrier(cmd, image, range, from, to);
    }

    vk::ImageSubresourceRange full_range(const VKImage& image)
    {
        return { image.get_aspect_flags(), 0, image.get_mip_levels(), 0, image.get_array_layers() };
    }

    /**
     * @brief Barrier between two layouts of an image.
     *
     * A layout no ImageAccess describes gets a barrier over all commands and memory.
     */
    void record_layout_transition(
        vk::CommandBuffer cmd,
        vk::Image image,
        const vk::ImageSubresourceRange& range,
        vk::ImageLayout old_layout,
        vk::ImageLayout new_layout)
    {
        const auto from = image_access_of(old_layout);
        const auto to = image_access_of(new_layout);
        if (from && to) {
            record_access_barrier(cmd, image, range, *from, *to);
            return;
        }

        vk::ImageMemoryBarrier2 barrier {};
        barrier.oldLayout = old_layout;
        barrier.newLayout = new_layout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = range;
        barrier.srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
        barrier.dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;

        MF_WARN(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Using generic image layout transition");

        record_barrier(cmd, barrier,
            vk::PipelineStageFlagBits2::eAllCommands, vk::PipelineStageFlagBits2::eAllCommands);
    }

    /**
     * @brief The use an image in @p layout was last put to, as a barrier source.
     *
     * A host readback or upload waits for the work submitted so far before it
     * records, so the source names that last use and no more. A layout no
     * ImageAccess describes waits for every access.
     */
    ImageAccessInfo last_use(vk::ImageLayout layout)
    {
        if (const auto access = image_access_of(layout)) {
            return image_access_info(*access);
        }
        return { layout,
            vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite };
    }

    /**
     * @brief The use an image restored to @p layout is put to next, as a barrier destination.
     *
     * The caller's @p stage joins the stages of the layout's own use, for a
     * consumer that reads the image in a stage the layout does not name.
     */
    ImageAccessInfo restored_use(vk::ImageLayout layout, vk::PipelineStageFlags2 stage)
    {
        if (const auto access = image_access_of(layout)) {
            ImageAccessInfo info = image_access_info(*access);
            info.stages |= stage;
            return info;
        }
        return { layout, stage, vk::AccessFlagBits2::eMemoryRead };
    }

    /** @brief The subresource range of @p range inside @p image, or none if it lies outside. */
    std::optional<vk::ImageSubresourceRange> resolve_range(const VKImage& image, const ImageRange& range)
    {
        const uint32_t mips = image.get_mip_levels();
        const uint32_t layers = image.get_array_layers();
        if (range.base_mip >= mips || range.base_layer >= layers) {
            return std::nullopt;
        }

        const uint32_t mip_count = range.mip_count == VK_REMAINING_MIP_LEVELS
            ? mips - range.base_mip
            : range.mip_count;
        const uint32_t layer_count = range.layer_count == VK_REMAINING_ARRAY_LAYERS
            ? layers - range.base_layer
            : range.layer_count;
        if (mip_count == 0 || layer_count == 0
            || mip_count > mips - range.base_mip
            || layer_count > layers - range.base_layer) {
            return std::nullopt;
        }

        return vk::ImageSubresourceRange {
            image.get_aspect_flags(), range.base_mip, mip_count, range.base_layer, layer_count
        };
    }

    vk::ImageViewType default_view_type(const VKImage& image, uint32_t layer_count)
    {
        switch (image.get_type()) {
        case VKImage::Type::TYPE_1D:
            return layer_count > 1 ? vk::ImageViewType::e1DArray : vk::ImageViewType::e1D;
        case VKImage::Type::TYPE_3D:
            return vk::ImageViewType::e3D;
        case VKImage::Type::TYPE_CUBE:
            if (layer_count == 6) {
                return vk::ImageViewType::eCube;
            }
            return layer_count > 1 ? vk::ImageViewType::e2DArray : vk::ImageViewType::e2D;
        case VKImage::Type::TYPE_2D:
            break;
        }
        return layer_count > 1 ? vk::ImageViewType::e2DArray : vk::ImageViewType::e2D;
    }

    /** @brief Bytes of one layer over every mip level of an image. */
    size_t chain_bytes(const VKImage& image)
    {
        size_t total = 0;
        for (uint32_t level = 0; level < image.get_mip_levels(); ++level) {
            total += image.get_level_size_bytes(level);
        }
        return total;
    }

    vk::Extent3D level_extent(const VKImage& image, uint32_t level)
    {
        return { std::max(1U, image.get_width() >> level),
            std::max(1U, image.get_height() >> level),
            std::max(1U, image.get_depth() >> level) };
    }

    /** @brief Host image copy takes one aspect: color, or depth for a depth-only format. */
    bool host_copy_aspect(const VKImage& image)
    {
        const auto aspect = image.get_aspect_flags();
        return aspect == vk::ImageAspectFlagBits::eColor
            || aspect == vk::ImageAspectFlagBits::eDepth;
    }
}

BackendResourceManager::BackendResourceManager(VKContext& context, VKCommandManager& command_manager)
    : m_context(context)
    , m_command_manager(command_manager)
{
}

void BackendResourceManager::setup_backend_service(const std::shared_ptr<Registry::Service::BufferService>& buffer_service)
{
    buffer_service->initialize_buffer = [this](const std::shared_ptr<void>& vk_buf) -> void {
        auto buffer = std::static_pointer_cast<Buffers::VKBuffer>(vk_buf);
        this->initialize_buffer(buffer);
    };

    buffer_service->allocate_raw_buffer = [this](
                                              size_t size_bytes,
                                              uint32_t usage_flags,
                                              uint32_t memory_property_flags,
                                              bool host_visible,
                                              void*& out_buffer,
                                              void*& out_memory,
                                              void*& out_mapped_ptr) -> void {
        vk::Buffer buf;
        vk::DeviceMemory mem;
        void* mapped = nullptr;
        this->allocate_raw_buffer(
            size_bytes,
            vk::BufferUsageFlags(usage_flags),
            vk::MemoryPropertyFlags(memory_property_flags),
            host_visible,
            buf, mem, mapped);
        out_buffer = static_cast<VkBuffer>(buf);
        out_memory = static_cast<VkDeviceMemory>(mem);
        out_mapped_ptr = mapped;
        m_raw_allocations[static_cast<VkBuffer>(buf)] = std::make_shared<BufferAllocation>(
            m_context.get_device(), m_buffer_allocation_sizes, buf, mem, mapped != nullptr);
    };

    buffer_service->get_raw_device_address = [this](void* buffer) -> uint64_t {
        return m_context.get_device().getBufferAddress(
            vk::BufferDeviceAddressInfo { static_cast<VkBuffer>(buffer) });
    };

    buffer_service->retire_raw_buffer = [this](void* buffer) {
        const auto it = m_raw_allocations.find(static_cast<VkBuffer>(buffer));
        if (it == m_raw_allocations.end()) {
            return;
        }
        auto allocation = std::move(it->second);
        m_raw_allocations.erase(it);
        m_command_manager.retire_resource([held = std::move(allocation)] {}, m_command_manager.submitted());
    };

    buffer_service->destroy_buffer = [this](const std::shared_ptr<void>& vk_buf) {
        auto buffer = std::static_pointer_cast<Buffers::VKBuffer>(vk_buf);
        this->cleanup_buffer(buffer);
    };

    buffer_service->retire_buffer = [this](const std::shared_ptr<void>& vk_buf) {
        auto buffer = std::static_pointer_cast<Buffers::VKBuffer>(vk_buf);
        this->retire_buffer(buffer);
    };

    buffer_service->get_buffer_device_address = [this](const std::shared_ptr<void>& vk_buf) -> uint64_t {
        auto buffer = std::static_pointer_cast<Buffers::VKBuffer>(vk_buf);
        auto address = this->get_buffer_device_address(buffer);
        return static_cast<uint64_t>(address);
    };

    buffer_service->execute_immediate = [this](const std::function<void(void*)>& recorder) {
        this->execute_immediate_commands([recorder](vk::CommandBuffer cmd) {
            recorder(static_cast<void*>(cmd));
        });
    };

    buffer_service->execute_async = [this](const std::function<void(void*)>& recorder, std::vector<std::shared_ptr<void>> keep_alive)
        -> std::pair<uint32_t, uint64_t> {
        const TimelinePoint point = this->execute_async(
            [&recorder](vk::CommandBuffer cmd) { recorder(static_cast<void*>(cmd)); },
            std::move(keep_alive));
        return { point.timeline, point.value };
    };

    buffer_service->record_deferred = [this](const std::function<void(void*)>& recorder) {
        this->record_deferred_commands([recorder](vk::CommandBuffer cmd) {
            recorder(static_cast<void*>(cmd));
        });
    };

    buffer_service->flush_deferred = [this]() -> std::pair<uint32_t, uint64_t> {
        const TimelinePoint point = this->flush_deferred_commands();
        return { point.timeline, point.value };
    };

    buffer_service->flush_range = [this](void* memory, size_t offset, size_t size) {
        vk::DeviceMemory mem(reinterpret_cast<VkDeviceMemory>(memory));
        auto range = mapped_memory_range(mem, offset, size);
        if (auto result = m_context.get_device().flushMappedMemoryRanges(1, &range); result != vk::Result::eSuccess) {
            MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
                "Failed to flush mapped memory range: {}", vk::to_string(result));
        }
    };

    buffer_service->invalidate_range = [this](void* memory, size_t offset, size_t size) {
        vk::DeviceMemory mem(reinterpret_cast<VkDeviceMemory>(memory));
        auto range = mapped_memory_range(mem, offset, size);
        if (auto result = m_context.get_device().invalidateMappedMemoryRanges(1, &range); result != vk::Result::eSuccess) {
            MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
                "Failed to invalidate mapped memory range: {}", vk::to_string(result));
        }
    };

    buffer_service->map_buffer = [this](void* memory, size_t offset, size_t size) -> void* {
        vk::DeviceMemory mem(reinterpret_cast<VkDeviceMemory>(memory));
        return m_context.get_device().mapMemory(mem, offset, size == 0 ? VK_WHOLE_SIZE : size);
    };

    buffer_service->unmap_buffer = [this](void* memory) {
        vk::DeviceMemory mem(reinterpret_cast<VkDeviceMemory>(memory));
        m_context.get_device().unmapMemory(mem);
    };

    buffer_service->copy_buffer = [this](void* src, void* dst, size_t size, size_t src_off, size_t dst_off) {
        vk::Buffer s(static_cast<VkBuffer>(src));
        vk::Buffer d(static_cast<VkBuffer>(dst));
        execute_immediate_commands([&](vk::CommandBuffer cmd) {
            vk::BufferCopy region { src_off, dst_off, size };
            cmd.copyBuffer(s, d, 1, &region);
        });
    };

    buffer_service->execute_fenced = [this](const std::function<void(void*)>& recorder)
        -> std::shared_ptr<void> {
        vk::CommandBuffer cmd = m_command_manager.begin_single_time_commands();

        recorder(static_cast<void*>(cmd));

        cmd.end();

        const vk::CommandBuffer commands[] = { cmd };
        const auto waits = m_command_manager.produced_waits(vk::PipelineStageFlagBits2::eAllCommands);
        const TimelinePoint point = m_command_manager.submit(m_context.get_graphics_queue(), commands, waits);
        if (!point) {
            MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
                "execute_fenced: queue submit failed");
            m_command_manager.free_command_buffer(cmd);
            return nullptr;
        }

        auto handle = std::make_shared<FencedSubmission>();
        handle->cmd = cmd;
        handle->point = point;
        return handle;
    };

    buffer_service->wait_fenced = [this](const std::shared_ptr<void>& handle) {
        if (!handle)
            return;
        auto sub = std::static_pointer_cast<FencedSubmission>(handle);
        m_command_manager.wait(sub->point);
    };

    buffer_service->release_fenced = [this](const std::shared_ptr<void>& handle) {
        if (!handle)
            return;
        auto sub = std::static_pointer_cast<FencedSubmission>(handle);

        if (sub->cmd) {
            m_command_manager.retire(sub->cmd, sub->point);
            sub->cmd = nullptr;
        }
    };

    buffer_service->copy_buffer_fenced = [this, buffer_service](void* src, void* dst, size_t size, size_t src_off, size_t dst_off)
        -> std::shared_ptr<void> {
        vk::Buffer s(static_cast<VkBuffer>(src));
        vk::Buffer d(static_cast<VkBuffer>(dst));
        return buffer_service->execute_fenced([&](void* cmd_ptr) {
            vk::CommandBuffer cmd(static_cast<VkCommandBuffer>(cmd_ptr));
            vk::BufferCopy region { src_off, dst_off, static_cast<vk::DeviceSize>(size) };
            cmd.copyBuffer(s, d, 1, &region);
        });
    };

    buffer_service->await_dispatches = [this]() {
        const auto produced = m_command_manager.produced();
        if (!m_command_manager.is_complete(produced)) {
            m_command_manager.wait(produced);
        }
    };

    buffer_service->await_point = [this](uint32_t timeline, uint64_t value) {
        const TimelinePoint point { .timeline = timeline, .value = value };
        if (!m_command_manager.is_complete(point)) {
            m_command_manager.wait(point);
        }
    };

    buffer_service->fenced_point = [](const std::shared_ptr<void>& handle)
        -> std::pair<uint32_t, uint64_t> {
        if (!handle) {
            return { 0, 0 };
        }
        const auto submission = std::static_pointer_cast<FencedSubmission>(handle);
        return { submission->point.timeline, submission->point.value };
    };

    buffer_service->fenced_complete = [this](const std::shared_ptr<void>& handle) {
        return !handle || m_command_manager.is_complete(std::static_pointer_cast<FencedSubmission>(handle)->point);
    };
}

vk::MappedMemoryRange BackendResourceManager::mapped_memory_range(
    vk::DeviceMemory memory,
    vk::DeviceSize offset,
    vk::DeviceSize size) const
{
    vk::MappedMemoryRange range {};
    range.memory = memory;

    std::optional<vk::DeviceSize> known_size;
    if (const auto sizes = m_buffer_allocation_sizes->read()) {
        const auto allocation = sizes->find(static_cast<VkDeviceMemory>(memory));
        if (allocation != sizes->end()) {
            known_size = allocation->second;
        }
    }

    if (!known_size) {
        range.offset = offset;
        range.size = size == 0 ? VK_WHOLE_SIZE : size;
        return range;
    }

    const vk::DeviceSize allocation_size = *known_size;
    const vk::DeviceSize atom_size = std::max<vk::DeviceSize>(
        1, m_context.get_physical_device().getProperties().limits.nonCoherentAtomSize);
    const vk::DeviceSize start = std::min(offset, allocation_size);
    const vk::DeviceSize requested_end = size == 0 || size == VK_WHOLE_SIZE
        ? allocation_size
        : start + std::min(size, allocation_size - start);
    const vk::DeviceSize aligned_offset = (start / atom_size) * atom_size;
    const vk::DeviceSize rounded_end = requested_end > allocation_size - std::min(atom_size - 1, allocation_size)
        ? allocation_size
        : ((requested_end + atom_size - 1) / atom_size) * atom_size;

    range.offset = aligned_offset;
    range.size = rounded_end == allocation_size
        ? VK_WHOLE_SIZE
        : rounded_end - aligned_offset;
    return range;
}

void BackendResourceManager::allocate_raw_buffer(
    size_t size_bytes,
    vk::BufferUsageFlags usage,
    vk::MemoryPropertyFlags memory_properties,
    bool host_visible,
    vk::Buffer& out_buffer,
    vk::DeviceMemory& out_memory,
    void*& out_mapped_ptr)
{
    vk::BufferCreateInfo buffer_info {};
    buffer_info.size = size_bytes;
    buffer_info.usage = usage;
    buffer_info.sharingMode = vk::SharingMode::eExclusive;

    try {
        out_buffer = m_context.get_device().createBuffer(buffer_info);
    } catch (const vk::SystemError& e) {
        error_rethrow(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Failed to create raw VkBuffer: " + std::string(e.what()));
    }

    vk::MemoryRequirements mem_requirements = m_context.get_device().getBufferMemoryRequirements(out_buffer);

    vk::MemoryAllocateInfo alloc_info;
    alloc_info.allocationSize = mem_requirements.size;
    alloc_info.memoryTypeIndex = find_memory_type(mem_requirements.memoryTypeBits, memory_properties);
    vk::MemoryAllocateFlagsInfo alloc_flags {};
    alloc_flags.flags = vk::MemoryAllocateFlagBits::eDeviceAddress;
    alloc_info.pNext = &alloc_flags;

    try {
        out_memory = m_context.get_device().allocateMemory(alloc_info);
    } catch (const vk::SystemError& e) {
        m_context.get_device().destroyBuffer(out_buffer);
        error_rethrow(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Failed to allocate raw VkDeviceMemory: " + std::string(e.what()));
    }

    try {
        m_context.get_device().bindBufferMemory(out_buffer, out_memory, 0);
    } catch (const vk::SystemError& e) {
        m_context.get_device().freeMemory(out_memory);
        m_context.get_device().destroyBuffer(out_buffer);
        error_rethrow(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Failed to bind raw buffer memory: " + std::string(e.what()));
    }

    out_mapped_ptr = nullptr;
    if (host_visible) {
        try {
            out_mapped_ptr = m_context.get_device().mapMemory(out_memory, 0, VK_WHOLE_SIZE);
        } catch (const vk::SystemError& e) {
            m_context.get_device().freeMemory(out_memory);
            m_context.get_device().destroyBuffer(out_buffer);
            error_rethrow(
                Journal::Component::Core,
                Journal::Context::GraphicsBackend,
                std::source_location::current(),
                "Failed to map raw buffer memory: " + std::string(e.what()));
        }
    }

    m_buffer_allocation_sizes->update([key = static_cast<VkDeviceMemory>(out_memory), size = mem_requirements.size](AllocationSizes& sizes) {
        sizes.insert_or_assign(key, size);
    });
}

void BackendResourceManager::initialize_buffer(const std::shared_ptr<Buffers::VKBuffer>& buffer)
{
    if (!buffer) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Attempted to initialize null VKBuffer");
        return;
    }
    if (buffer->is_initialized()) {
        MF_WARN(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "VKBuffer already initialized, skipping");
        return;
    }

    vk::Buffer vk_buffer;
    vk::DeviceMemory memory;
    void* mapped_ptr = nullptr;

    allocate_raw_buffer(
        buffer->get_size_bytes(),
        buffer->get_usage_flags(),
        vk::MemoryPropertyFlags(buffer->get_memory_properties()),
        buffer->is_host_visible(),
        vk_buffer, memory, mapped_ptr);

    auto& resources = buffer->get_buffer_resources();
    resources.buffer = vk_buffer;
    resources.memory = memory;
    resources.mapped_ptr = mapped_ptr;

    m_buffer_allocations[buffer] = std::make_shared<BufferAllocation>(m_context.get_device(), m_buffer_allocation_sizes, vk_buffer, memory, mapped_ptr != nullptr);
    m_managed_buffers.push_back(buffer);

    MF_INFO(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "VKBuffer initialized: {} bytes, modality: {}, VkBuffer: {:p}",
        buffer->get_size_bytes(),
        Kakshya::modality_to_string(buffer->get_modality()),
        (void*)buffer->get_buffer());
}

void BackendResourceManager::cleanup_buffer(const std::shared_ptr<Buffers::VKBuffer>& buffer)
{
    if (!buffer) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Attempted to cleanup null VKBuffer");
        return;
    }

    auto it = std::ranges::find(m_managed_buffers, buffer);
    if (it == m_managed_buffers.end()) {
        return;
    }

    buffer->await_use();

    auto& res = it->get()->get_buffer_resources();
    auto allocation = std::move(m_buffer_allocations.at(buffer));
    m_buffer_allocations.erase(buffer);

    MF_INFO(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "VKBuffer cleaned up: {:p}", static_cast<void*>(res.buffer));

    res.mapped_ptr = nullptr;
    res.buffer = vk::Buffer {};
    res.memory = vk::DeviceMemory {};

    m_managed_buffers.erase(it);
}

void BackendResourceManager::retire_buffer(const std::shared_ptr<Buffers::VKBuffer>& buffer)
{
    if (!buffer) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Attempted to retire null VKBuffer");
        return;
    }

    auto it = std::ranges::find(m_managed_buffers, buffer);
    if (it == m_managed_buffers.end()) {
        return;
    }

    auto& res = it->get()->get_buffer_resources();
    auto allocation = std::move(m_buffer_allocations.at(buffer));
    m_buffer_allocations.erase(buffer);

    res.mapped_ptr = nullptr;
    res.buffer = vk::Buffer {};
    res.memory = vk::DeviceMemory {};

    m_managed_buffers.erase(it);

    m_command_manager.retire_resource([held = std::move(allocation)] {}, m_command_manager.submitted());
}

BackendResourceManager::BufferAllocation::~BufferAllocation()
{
    if (mapped) {
        device.unmapMemory(memory);
    }

    if (buffer) {
        device.destroyBuffer(buffer);
    }

    if (memory) {
        allocation_sizes->update([key = static_cast<VkDeviceMemory>(memory)](AllocationSizes& sizes) {
            return sizes.erase(key);
        });
        device.freeMemory(memory);
    }
}

BackendResourceManager::ImageAllocation::~ImageAllocation()
{
    for (const auto& [key, sub_view] : sub_views) {
        device.destroyImageView(sub_view);
    }
    if (view) {
        device.destroyImageView(view);
    }
    if (image) {
        device.destroyImage(image);
    }
    if (memory) {
        device.freeMemory(memory);
    }
}

void BackendResourceManager::flush_pending_buffer_operations()
{
    for (auto& buffer_wrapper : m_managed_buffers) {
        auto& resources = buffer_wrapper->get_buffer_resources();
        auto dirty_ranges = buffer_wrapper->get_and_clear_dirty_ranges();
        if (!dirty_ranges.empty()) {
            for (auto [offset, size] : dirty_ranges) {
                auto range = mapped_memory_range(resources.memory, offset, size);
                if (auto result = m_context.get_device().flushMappedMemoryRanges(1, &range); result != vk::Result::eSuccess) {
                    MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
                        "Failed to flush mapped memory range: {}", vk::to_string(result));
                }
            }
            MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
                "Flushed {} dirty ranges for buffer {:p}", dirty_ranges.size(),
                (void*)buffer_wrapper->get_buffer());
        }

        auto invalid_ranges = buffer_wrapper->get_and_clear_invalid_ranges();
        if (!invalid_ranges.empty()) {
            for (auto [offset, size] : invalid_ranges) {
                auto range = mapped_memory_range(buffer_wrapper->get_buffer_resources().memory, offset, size);
                if (auto result = m_context.get_device().invalidateMappedMemoryRanges(1, &range); result != vk::Result::eSuccess) {
                    MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
                        "Failed to invalidate mapped memory range: {}", vk::to_string(result));
                }
            }
            MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
                "Invalidated {} ranges for buffer {:p}", invalid_ranges.size(),
                (void*)buffer_wrapper->get_buffer());
        }
    }
}

vk::DeviceAddress BackendResourceManager::get_buffer_device_address(
    const std::shared_ptr<Buffers::VKBuffer>& buffer) const
{
    if (!buffer || !buffer->is_initialized()) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "get_buffer_device_address: buffer not initialized");
        return 0;
    }

    vk::BufferDeviceAddressInfo info {};
    info.buffer = buffer->get_buffer();
    // return static_cast<uint64_t>(m_context.get_device().getBufferAddress(info));
    return m_context.get_device().getBufferAddress(info);
}

void BackendResourceManager::initialize_image(const std::shared_ptr<VKImage>& image)
{
    if (!image) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Attempted to initialize null VKImage");
        return;
    }

    if (image->is_initialized()) {
        MF_WARN(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "VKImage already initialized, skipping");
        return;
    }

    // ========================================================================
    // Step 1: Create VkImage
    // ========================================================================

    vk::ImageCreateInfo image_info {};

    switch (image->get_type()) {
    case VKImage::Type::TYPE_1D:
        image_info.imageType = vk::ImageType::e1D;
        break;
    case VKImage::Type::TYPE_2D:
    case VKImage::Type::TYPE_CUBE:
        image_info.imageType = vk::ImageType::e2D;
        break;
    case VKImage::Type::TYPE_3D:
        image_info.imageType = vk::ImageType::e3D;
        break;
    }

    image_info.extent.width = image->get_width();
    image_info.extent.height = image->get_height();
    image_info.extent.depth = image->get_depth();
    image_info.mipLevels = image->get_mip_levels();
    image_info.arrayLayers = image->get_array_layers();
    image_info.format = image->get_format();
    image_info.tiling = vk::ImageTiling::eOptimal;
    image_info.initialLayout = vk::ImageLayout::eUndefined;
    image_info.usage = image->get_usage_flags();

    const auto optimal_features = m_context.get_format_properties(image->get_format()).optimalTilingFeatures;
    if ((image_info.usage & vk::ImageUsageFlagBits::eSampled)
        && !(optimal_features & vk::FormatFeatureFlagBits2::eSampledImage)) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Format {} does not support optimal-tiling sampled images",
            vk::to_string(image->get_format()));
        return;
    }

    const bool host_transfer = static_cast<bool>(
        optimal_features & vk::FormatFeatureFlagBits2::eHostImageTransfer);

    if (host_transfer) {
        image_info.usage |= vk::ImageUsageFlagBits::eHostTransfer;
    }

    image_info.sharingMode = vk::SharingMode::eExclusive;
    image_info.samples = vk::SampleCountFlagBits::e1; // No MSAA for now
    image_info.flags = (image->get_type() == VKImage::Type::TYPE_CUBE)
        ? vk::ImageCreateFlagBits::eCubeCompatible
        : vk::ImageCreateFlags {};

    vk::Image vk_image;
    try {
        vk_image = m_context.get_device().createImage(image_info);
    } catch (const vk::SystemError& e) {
        error_rethrow(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Failed to create VkImage: " + std::string(e.what()));
    }

    // ========================================================================
    // Step 2: Allocate memory
    // ========================================================================

    vk::MemoryRequirements mem_requirements;
    mem_requirements = m_context.get_device().getImageMemoryRequirements(vk_image);

    vk::MemoryAllocateInfo alloc_info {};
    alloc_info.allocationSize = mem_requirements.size;
    alloc_info.memoryTypeIndex = find_memory_type(
        mem_requirements.memoryTypeBits,
        vk::MemoryPropertyFlagBits::eDeviceLocal);

    vk::DeviceMemory memory;
    try {
        memory = m_context.get_device().allocateMemory(alloc_info);
    } catch (const vk::SystemError& e) {
        m_context.get_device().destroyImage(vk_image);
        error_rethrow(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Failed to allocate VkDeviceMemory for image: " + std::string(e.what()));
    }

    // ========================================================================
    // Step 3: Bind memory to image
    // ========================================================================

    try {
        m_context.get_device().bindImageMemory(vk_image, memory, 0);
    } catch (const vk::SystemError& e) {
        m_context.get_device().freeMemory(memory);
        m_context.get_device().destroyImage(vk_image);
        error_rethrow(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Failed to bind memory to VkImage: " + std::string(e.what()));
    }

    // ========================================================================
    // Step 4: Create image view
    // ========================================================================

    vk::ImageViewCreateInfo view_info {};

    switch (image->get_type()) {
    case VKImage::Type::TYPE_1D:
        view_info.viewType = (image->get_array_layers() > 1)
            ? vk::ImageViewType::e1DArray
            : vk::ImageViewType::e1D;
        break;
    case VKImage::Type::TYPE_2D:
        view_info.viewType = (image->get_array_layers() > 1)
            ? vk::ImageViewType::e2DArray
            : vk::ImageViewType::e2D;
        break;
    case VKImage::Type::TYPE_3D:
        view_info.viewType = vk::ImageViewType::e3D;
        break;
    case VKImage::Type::TYPE_CUBE:
        view_info.viewType = vk::ImageViewType::eCube;
        break;
    }

    view_info.image = vk_image;
    view_info.format = image->get_format();
    view_info.subresourceRange.aspectMask = image->get_aspect_flags();
    view_info.subresourceRange.baseMipLevel = 0;
    view_info.subresourceRange.levelCount = image->get_mip_levels();
    view_info.subresourceRange.baseArrayLayer = 0;
    view_info.subresourceRange.layerCount = image->get_array_layers();

    view_info.components.r = vk::ComponentSwizzle::eIdentity;
    view_info.components.g = vk::ComponentSwizzle::eIdentity;
    view_info.components.b = vk::ComponentSwizzle::eIdentity;
    view_info.components.a = vk::ComponentSwizzle::eIdentity;

    vk::ImageView image_view;
    try {
        image_view = m_context.get_device().createImageView(view_info);
    } catch (const vk::SystemError& e) {
        m_context.get_device().freeMemory(memory);
        m_context.get_device().destroyImage(vk_image);
        error_rethrow(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Failed to create VkImageView: " + std::string(e.what()));
    }

    // ========================================================================
    // Step 5: Store handles in VKImage
    // ========================================================================

    VKImageResources resources {};
    resources.image = vk_image;
    resources.image_view = image_view;
    resources.memory = memory;
    resources.sampler = nullptr;

    image->set_image_resources(resources);
    image->set_current_layout(vk::ImageLayout::eUndefined);
    image->set_host_transfer(host_transfer);
    m_image_allocations[image] = std::make_shared<ImageAllocation>(
        m_context.get_device(), vk_image, image_view, memory);

    MF_INFO(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "VKImage initialized: {}x{}x{}, format: {}, {} mips, {} layers",
        image->get_width(), image->get_height(), image->get_depth(),
        vk::to_string(image->get_format()),
        image->get_mip_levels(), image->get_array_layers());
}

void BackendResourceManager::cleanup_image(const std::shared_ptr<VKImage>& image)
{
    if (!image || !image->is_initialized()) {
        return;
    }

    auto allocation = m_image_allocations.find(image);
    if (allocation != m_image_allocations.end()) {
        auto held = std::move(allocation->second);
        m_image_allocations.erase(allocation);
        image->set_image_resources(VKImageResources {});
        image->set_host_transfer(false);
        m_command_manager.retire_resource([held = std::move(held)] {}, m_command_manager.submitted());
        return;
    }

    const auto& resources = image->get_image_resources();

    if (resources.image_view) {
        m_context.get_device().destroyImageView(resources.image_view);
    }

    if (resources.image) {
        m_context.get_device().destroyImage(resources.image);
    }

    if (resources.memory) {
        m_context.get_device().freeMemory(resources.memory);
    }

    image->set_image_resources(VKImageResources {});
    image->set_host_transfer(false);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "VKImage cleaned up");
}

std::shared_ptr<void> BackendResourceManager::retain_image_allocation(
    const std::shared_ptr<VKImage>& image) const
{
    const auto it = m_image_allocations.find(image);
    return it == m_image_allocations.end() ? nullptr : it->second;
}

void BackendResourceManager::load_host_copy_layouts()
{
    if (m_host_copy_layouts_ready) {
        return;
    }

    vk::PhysicalDeviceHostImageCopyProperties host_properties {};
    vk::PhysicalDeviceProperties2 properties {};
    properties.pNext = &host_properties;

    m_context.get_physical_device().getProperties2(&properties);

    m_host_copy_src_layouts.resize(host_properties.copySrcLayoutCount);
    m_host_copy_dst_layouts.resize(host_properties.copyDstLayoutCount);

    host_properties.pCopySrcLayouts = m_host_copy_src_layouts.data();
    host_properties.pCopyDstLayouts = m_host_copy_dst_layouts.data();

    m_context.get_physical_device().getProperties2(&properties);

    m_host_copy_src_layouts.resize(host_properties.copySrcLayoutCount);
    m_host_copy_dst_layouts.resize(host_properties.copyDstLayoutCount);

    m_host_copy_layouts_ready = true;
}

bool BackendResourceManager::host_copy_src_layout(vk::ImageLayout layout) const
{
    return std::ranges::find(m_host_copy_src_layouts, layout)
        != m_host_copy_src_layouts.end();
}

bool BackendResourceManager::host_copy_dst_layout(vk::ImageLayout layout) const
{
    return std::ranges::find(m_host_copy_dst_layouts, layout)
        != m_host_copy_dst_layouts.end();
}

void BackendResourceManager::transition_host_image(
    const std::shared_ptr<VKImage>& image,
    vk::ImageLayout old_layout,
    vk::ImageLayout new_layout,
    vk::ImageSubresourceRange range,
    vk::PipelineStageFlags2 restore_stage,
    SubmitMode mode)
{
    if (old_layout == new_layout) {
        return;
    }

    const bool can_transition_on_host = (old_layout == vk::ImageLayout::eUndefined || host_copy_src_layout(old_layout))
        && host_copy_dst_layout(new_layout);

    if (can_transition_on_host) {
        vk::HostImageLayoutTransitionInfo transition {};
        transition.image = image->get_image();
        transition.oldLayout = old_layout;
        transition.newLayout = new_layout;
        transition.subresourceRange = range;

        const auto result = m_context.get_device().transitionImageLayout(1, &transition);

        if (result != vk::Result::eSuccess) {
            error<std::runtime_error>(
                Journal::Component::Core,
                Journal::Context::GraphicsBackend,
                std::source_location::current(),
                "Host image layout transition failed: {}",
                vk::to_string(result));
        }

        return;
    }

    const ImageAccessInfo source = old_layout == vk::ImageLayout::eGeneral
        ? image_access_info(ImageAccess::HOST)
        : last_use(old_layout);
    const ImageAccessInfo destination = new_layout == vk::ImageLayout::eGeneral
        ? image_access_info(ImageAccess::HOST)
        : restored_use(new_layout, restore_stage);

    const auto record_command = [handle = image->get_image(), range, source, destination](vk::CommandBuffer cmd) {
        record_image_barrier(cmd, handle, range, source, destination);
    };

    switch (mode) {
    case SubmitMode::DEFERRED:
        record_deferred_commands(record_command, { image });
        break;
    case SubmitMode::ASYNC:
        execute_async(record_command, { image });
        break;
    case SubmitMode::IMMEDIATE:
        execute_immediate_commands(record_command);
        break;
    }
}

void BackendResourceManager::await_host_image_inputs()
{
    TimelineSnapshot pending = m_command_manager.produced();

    if (m_command_manager.has_deferred_commands()) {
        if (const auto point = flush_deferred_commands()) {
            auto& value = pending.values[point.timeline];
            value = std::max(value, point.value);
        }
    }

    m_command_manager.wait(pending);
}

void BackendResourceManager::upload_image_host(
    const std::shared_ptr<VKImage>& image,
    uint32_t base_layer,
    uint32_t layer_count,
    const void* data,
    size_t size)
{
    const bool valid_image = image
        && image->is_initialized()
        && image->supports_host_transfer()
        && host_copy_aspect(*image);

    const bool valid_layers = valid_image
        && layer_count > 0
        && base_layer < image->get_array_layers()
        && layer_count <= image->get_array_layers() - base_layer;

    if (!valid_layers || !data) {
        error<std::runtime_error>(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Host image upload requires an initialized host-transfer color or depth image and valid layers");
    }

    const size_t layer_bytes = image->get_base_level_size_bytes();
    const bool whole_chain = size == chain_bytes(*image) * layer_count;

    if (!whole_chain && size != layer_bytes * layer_count) {
        error<std::invalid_argument>(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Host image upload has {} bytes; {} required for the base level or {} for every level",
            size,
            layer_bytes * layer_count,
            chain_bytes(*image) * layer_count);
    }
    const uint32_t levels = whole_chain ? image->get_mip_levels() : 1U;

    load_host_copy_layouts();

    await_host_image_inputs();

    const vk::ImageSubresourceRange all {
        image->get_aspect_flags(),
        0,
        image->get_mip_levels(),
        0,
        image->get_array_layers()
    };

    const vk::ImageSubresourceRange target {
        image->get_aspect_flags(),
        0,
        levels,
        base_layer,
        layer_count
    };

    const auto old_layout = image->get_current_layout();
    const bool preserve_untouched = old_layout == vk::ImageLayout::eShaderReadOnlyOptimal;
    const auto transition_range = preserve_untouched ? target : all;

    transition_host_image(
        image,
        preserve_untouched ? vk::ImageLayout::eUndefined : old_layout,
        vk::ImageLayout::eGeneral,
        transition_range);

    std::vector<vk::MemoryToImageCopy> regions(levels);
    const auto* source = static_cast<const uint8_t*>(data);
    for (uint32_t level = 0; level < levels; ++level) {
        regions[level].pHostPointer = source;
        regions[level].imageSubresource = { image->get_aspect_flags(), level, base_layer, layer_count };
        regions[level].imageExtent = level_extent(*image, level);
        source += image->get_level_size_bytes(level) * layer_count;
    }

    vk::CopyMemoryToImageInfo copy {};
    copy.dstImage = image->get_image();
    copy.dstImageLayout = vk::ImageLayout::eGeneral;
    copy.regionCount = levels;
    copy.pRegions = regions.data();

    const auto result = m_context.get_device().copyMemoryToImage(&copy);

    if (result != vk::Result::eSuccess) {
        error<std::runtime_error>(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Host image upload failed: {}",
            vk::to_string(result));
    }

    transition_host_image(
        image,
        vk::ImageLayout::eGeneral,
        vk::ImageLayout::eShaderReadOnlyOptimal,
        transition_range,
        vk::PipelineStageFlagBits2::eFragmentShader
            | vk::PipelineStageFlagBits2::eComputeShader,
        SubmitMode::ASYNC);

    image->set_current_layout(vk::ImageLayout::eShaderReadOnlyOptimal);
}

void BackendResourceManager::download_image_host(
    const std::shared_ptr<VKImage>& image,
    void* data,
    size_t size,
    vk::ImageLayout restore_layout,
    vk::PipelineStageFlags2 restore_stage)
{
    const bool valid_image = image
        && image->is_initialized()
        && image->supports_host_transfer()
        && host_copy_aspect(*image)
        && image->get_current_layout() != vk::ImageLayout::eUndefined;

    if (!valid_image || !data) {
        error<std::runtime_error>(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Host image download requires an initialized host-transfer color or depth image with defined layout");
    }

    const size_t layer_bytes = image->get_base_level_size_bytes();
    const size_t chain = chain_bytes(*image);
    const bool whole_chain = image->get_mip_levels() > 1
        && (size == chain || size == chain * image->get_array_layers());
    const uint32_t layer_count = size == (whole_chain ? chain : layer_bytes) ? 1U : image->get_array_layers();
    const uint32_t levels = whole_chain ? image->get_mip_levels() : 1U;

    if (size != (whole_chain ? chain : layer_bytes) * layer_count) {
        error<std::invalid_argument>(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Host image download has {} bytes; one layer needs {} and all layers need {}",
            size,
            layer_bytes,
            layer_bytes * image->get_array_layers());
    }

    load_host_copy_layouts();

    await_host_image_inputs();

    const auto old_layout = image->get_current_layout();

    const vk::ImageSubresourceRange range {
        image->get_aspect_flags(),
        0,
        levels,
        0,
        layer_count
    };

    const auto copy_layout = host_copy_src_layout(old_layout)
        ? old_layout
        : vk::ImageLayout::eGeneral;

    ImageAccessInfo readable = image_access_info(ImageAccess::HOST);
    readable.layout = copy_layout;

    execute_immediate_commands([&](vk::CommandBuffer cmd) {
        record_image_barrier(cmd, image->get_image(), range, last_use(old_layout), readable);
    });

    std::vector<vk::ImageToMemoryCopy> regions(levels);
    auto* at = static_cast<uint8_t*>(data);
    for (uint32_t level = 0; level < levels; ++level) {
        regions[level].pHostPointer = at;
        regions[level].imageSubresource = { image->get_aspect_flags(), level, 0, layer_count };
        regions[level].imageExtent = level_extent(*image, level);
        at += image->get_level_size_bytes(level) * layer_count;
    }

    vk::CopyImageToMemoryInfo copy {};
    copy.srcImage = image->get_image();
    copy.srcImageLayout = copy_layout;
    copy.regionCount = levels;
    copy.pRegions = regions.data();

    const auto result = m_context.get_device().copyImageToMemory(&copy);

    if (result != vk::Result::eSuccess) {
        error<std::runtime_error>(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Host image download failed: {}",
            vk::to_string(result));
    }

    transition_host_image(
        image,
        copy_layout,
        restore_layout,
        range,
        restore_stage,
        SubmitMode::ASYNC);

    image->set_current_layout(restore_layout);
}

void BackendResourceManager::transition_image_layout(
    const std::shared_ptr<VKImage>& image,
    vk::ImageLayout new_layout,
    SubmitMode mode)
{
    if (!image || !image->is_initialized()) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "transition_image_layout: image is null or not initialized");
        return;
    }

    const vk::ImageLayout old_layout = image->get_current_layout();
    if (old_layout == new_layout) {
        return;
    }

    const vk::ImageSubresourceRange range {
        image->get_aspect_flags(),
        0,
        image->get_mip_levels(),
        0,
        image->get_array_layers()
    };

    if (old_layout == vk::ImageLayout::eUndefined && image->supports_host_transfer()) {
        load_host_copy_layouts();
        if (host_copy_dst_layout(new_layout)) {
            transition_host_image(image, old_layout, new_layout, range);
            image->set_current_layout(new_layout);
            return;
        }
    }

    const vk::Image handle = image->get_image();
    const auto record_command = [handle, old_layout, new_layout, range](vk::CommandBuffer cmd) {
        record_layout_transition(cmd, handle, range, old_layout, new_layout);
    };

    switch (mode) {
    case SubmitMode::DEFERRED:
        record_deferred_commands(record_command, { image });
        break;
    case SubmitMode::ASYNC:
        if (!execute_async(record_command, { image })) {
            return;
        }
        break;
    case SubmitMode::IMMEDIATE:
        execute_immediate_commands(record_command);
        break;
    }

    image->set_current_layout(new_layout);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Image layout transitioned: {} -> {}",
        vk::to_string(old_layout), vk::to_string(new_layout));
}

void BackendResourceManager::record_image_transition(
    vk::CommandBuffer cmd,
    const std::shared_ptr<VKImage>& image,
    ImageAccess from,
    ImageAccess to,
    const ImageRange& range)
{
    if (!cmd || !image || !image->is_initialized()) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "record_image_transition: command buffer is null or image is not initialized");
        return;
    }

    const auto subresource = resolve_range(*image, range);
    if (!subresource) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "record_image_transition: range lies outside the image ({} mips, {} layers)",
            image->get_mip_levels(), image->get_array_layers());
        return;
    }

    record_access_barrier(cmd, image->get_image(), *subresource, from, to);

    const bool whole = subresource->baseMipLevel == 0
        && subresource->levelCount == image->get_mip_levels()
        && subresource->baseArrayLayer == 0
        && subresource->layerCount == image->get_array_layers();
    if (whole) {
        image->set_current_layout(image_access_info(to).layout);
    }
}

vk::ImageView BackendResourceManager::get_image_view(
    const std::shared_ptr<VKImage>& image,
    const ImageViewKey& key)
{
    if (!image || !image->is_initialized()) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "get_image_view: image is null or not initialized");
        return {};
    }

    const auto allocation = m_image_allocations.find(image);
    if (allocation == m_image_allocations.end()) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "get_image_view: image is not managed by this backend");
        return {};
    }

    const auto subresource = resolve_range(*image, key.range);
    if (!subresource) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "get_image_view: range lies outside the image ({} mips, {} layers)",
            image->get_mip_levels(), image->get_array_layers());
        return {};
    }

    ImageViewKey resolved = key;
    resolved.range = ImageRange {
        .base_mip = subresource->baseMipLevel,
        .mip_count = subresource->levelCount,
        .base_layer = subresource->baseArrayLayer,
        .layer_count = subresource->layerCount
    };
    if (resolved.aspect == vk::ImageAspectFlags {}) {
        resolved.aspect = image->get_aspect_flags();
    }
    if (!resolved.type) {
        resolved.type = default_view_type(*image, resolved.range.layer_count);
    }

    auto& views = allocation->second->sub_views;
    for (const auto& [existing, view] : views) {
        if (existing == resolved) {
            return view;
        }
    }

    vk::ImageViewCreateInfo view_info {};
    view_info.image = image->get_image();
    view_info.viewType = *resolved.type;
    view_info.format = image->get_format();
    view_info.subresourceRange = vk::ImageSubresourceRange {
        resolved.aspect,
        resolved.range.base_mip, resolved.range.mip_count,
        resolved.range.base_layer, resolved.range.layer_count
    };

    vk::ImageView view;
    try {
        view = m_context.get_device().createImageView(view_info);
    } catch (const vk::SystemError& e) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "get_image_view: could not create the view: {}", e.what());
        return {};
    }

    views.emplace_back(resolved, view);
    return view;
}

void BackendResourceManager::upload_image_data(
    const std::shared_ptr<VKImage>& image,
    const void* data,
    size_t size,
    const std::shared_ptr<Buffers::VKBuffer>& staging,
    bool deferred)
{
    if (!image || !data) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Invalid parameters for upload_image_data");
        return;
    }

    if (!deferred) {
        if (image->supports_host_transfer()) {
            upload_image_host(image, 0, image->get_array_layers(), data, size);
        } else {
            upload_image_staged(image, 0, image->get_array_layers(), data, size);
        }

        MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Uploaded {} bytes to image {}x{}",
            size, image->get_width(), image->get_height());

        return;
    }

    if (!staging) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Deferred image upload requires staging");
        return;
    }

    if (!image->is_initialized()
        || size != image->get_base_level_size_bytes() * image->get_array_layers()
        || staging->get_size_bytes() < size) {
        error<std::invalid_argument>(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Deferred image upload requires initialized image storage and sufficient staging capacity");
    }

    void* mapped = staging->get_mapped_ptr();
    if (!mapped) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Deferred image upload staging buffer has no mapped pointer");
        return;
    }

    std::memcpy(mapped, data, size);
    staging->mark_dirty_range(0, size);

    auto& resources = staging->get_buffer_resources();
    auto range = mapped_memory_range(resources.memory, 0, VK_WHOLE_SIZE);

    if (auto result = m_context.get_device().flushMappedMemoryRanges(1, &range);
        result != vk::Result::eSuccess) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Deferred image upload staging flush failed: {}", vk::to_string(result));
    }

    auto record_command = [&](vk::CommandBuffer cmd) {
        record_layout_transition(cmd, image->get_image(), full_range(*image),
            image->get_current_layout(), vk::ImageLayout::eTransferDstOptimal);

        vk::BufferImageCopy region {};
        region.imageSubresource.aspectMask = image->get_aspect_flags();
        region.imageSubresource.layerCount = image->get_array_layers();
        region.imageOffset = vk::Offset3D { 0, 0, 0 };
        region.imageExtent = vk::Extent3D {
            image->get_width(),
            image->get_height(),
            image->get_depth()
        };

        cmd.copyBufferToImage(
            staging->get_buffer(),
            image->get_image(),
            vk::ImageLayout::eTransferDstOptimal,
            1, &region);

        record_layout_transition(cmd, image->get_image(), full_range(*image),
            vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal);
    };

    record_deferred_commands(record_command, { image, staging });

    image->set_current_layout(vk::ImageLayout::eShaderReadOnlyOptimal);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Deferred image upload: {} bytes to image {}x{}",
        size, image->get_width(), image->get_height());
}

void BackendResourceManager::download_image_data(
    const std::shared_ptr<VKImage>& image,
    void* data,
    size_t size,
    vk::ImageLayout restore_layout,
    vk::PipelineStageFlags2 restore_stage)
{
    if (!image || !data) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "download_image_data: invalid parameters");
        return;
    }

    if (image->supports_host_transfer()) {
        download_image_host(image, data, size, restore_layout, restore_stage);
        return;
    }

    auto staging = std::make_shared<Buffers::VKBuffer>(
        size,
        Buffers::VKBuffer::Usage::STAGING,
        Kakshya::DataModality::IMAGE_COLOR);
    initialize_buffer(staging);

    auto record_command = [&](vk::CommandBuffer cmd) {
        record_layout_transition(cmd, image->get_image(), full_range(*image),
            image->get_current_layout(), vk::ImageLayout::eTransferSrcOptimal);

        const bool whole_chain = image->get_mip_levels() > 1
            && size == chain_bytes(*image) * image->get_array_layers();
        std::vector<vk::BufferImageCopy> regions(whole_chain ? image->get_mip_levels() : 1U);
        vk::DeviceSize offset = 0;
        for (uint32_t level = 0; level < regions.size(); ++level) {
            regions[level].bufferOffset = offset;
            regions[level].imageSubresource = { image->get_aspect_flags(), level, 0, image->get_array_layers() };
            regions[level].imageExtent = level_extent(*image, level);
            offset += image->get_level_size_bytes(level) * image->get_array_layers();
        }

        cmd.copyImageToBuffer(
            image->get_image(),
            vk::ImageLayout::eTransferSrcOptimal,
            staging->get_buffer(),
            regions);

        record_image_barrier(cmd, image->get_image(), full_range(*image),
            image_access_info(ImageAccess::TRANSFER_SRC), restored_use(restore_layout, restore_stage));
    };

    auto device = m_context.get_device();

    vk::CommandBuffer cmd = m_command_manager.begin_single_time_commands();
    record_command(cmd);
    cmd.end();

    const vk::CommandBuffer commands[] = { cmd };
    const auto waits = m_command_manager.produced_waits(vk::PipelineStageFlagBits2::eAllCommands);
    const TimelinePoint point = m_command_manager.submit(m_context.get_graphics_queue(), commands, waits);
    if (!point) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "download_image_data: queue submit failed");
        m_command_manager.free_command_buffer(cmd);
        cleanup_buffer(staging);
        return;
    }

    image->set_current_layout(restore_layout);

    m_command_manager.wait(point);

    auto range = mapped_memory_range(staging->get_buffer_resources().memory, 0, VK_WHOLE_SIZE);
    if (auto result = device.invalidateMappedMemoryRanges(1, &range);
        result != vk::Result::eSuccess) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "download_image_data: invalidate failed: {}", vk::to_string(result));
    }

    void* mapped = staging->get_mapped_ptr();
    if (mapped) {
        std::memcpy(data, mapped, size);
    } else {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "download_image_data: staging buffer has no mapped pointer");
    }

    m_command_manager.free_command_buffer(cmd);

    cleanup_buffer(staging);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "download_image_data: {} bytes from image {}x{}",
        size, image->get_width(), image->get_height());
}

bool BackendResourceManager::upload_image_layer(
    const std::shared_ptr<VKImage>& image,
    uint32_t layer,
    const void* data,
    size_t size)
{
    if (!image || !data || layer >= image->get_array_layers()) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "upload_image_layer: invalid image, data or layer");
        return false;
    }

    const size_t layer_bytes = image->get_base_level_size_bytes();
    if (size != layer_bytes && size != chain_bytes(*image)) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "upload_image_layer: {} bytes given, layer needs {} or {} with every level",
            size, layer_bytes, chain_bytes(*image));
        return false;
    }

    if (image->supports_host_transfer()) {
        upload_image_host(image, layer, 1, data, size);
    } else {
        upload_image_staged(image, layer, 1, data, size);
    }

    return true;
}

void BackendResourceManager::upload_image_staged(
    const std::shared_ptr<VKImage>& image,
    uint32_t base_layer,
    uint32_t layer_count,
    const void* data,
    size_t size)
{
    const bool whole_chain = size == chain_bytes(*image) * layer_count;
    if (!image->is_initialized()
        || (!whole_chain && size != image->get_base_level_size_bytes() * layer_count)) {
        error<std::invalid_argument>(
            Journal::Component::Core,
            Journal::Context::GraphicsBackend,
            std::source_location::current(),
            "Staged image upload requires initialized image storage and {} bytes or {} with every level, not {}",
            image->get_base_level_size_bytes() * layer_count, chain_bytes(*image) * layer_count, size);
    }

    auto staging = std::make_shared<Buffers::VKBuffer>(
        size,
        Buffers::VKBuffer::Usage::STAGING,
        Kakshya::DataModality::IMAGE_COLOR);
    initialize_buffer(staging);

    void* mapped = staging->get_mapped_ptr();
    if (!mapped) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "upload_image_staged: staging buffer has no mapped pointer");
        cleanup_buffer(staging);
        return;
    }
    std::memcpy(mapped, data, size);

    auto range = mapped_memory_range(staging->get_buffer_resources().memory, 0, VK_WHOLE_SIZE);
    if (auto result = m_context.get_device().flushMappedMemoryRanges(1, &range);
        result != vk::Result::eSuccess) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "upload_image_staged: staging flush failed: {}", vk::to_string(result));
    }

    std::vector<vk::BufferImageCopy> regions(whole_chain ? image->get_mip_levels() : 1U);
    vk::DeviceSize offset = 0;
    for (uint32_t level = 0; level < regions.size(); ++level) {
        regions[level].bufferOffset = offset;
        regions[level].imageSubresource = { image->get_aspect_flags(), level, base_layer, layer_count };
        regions[level].imageExtent = level_extent(*image, level);
        offset += image->get_level_size_bytes(level) * layer_count;
    }

    execute_immediate_commands([&](vk::CommandBuffer cmd) {
        record_layout_transition(cmd, image->get_image(), full_range(*image),
            image->get_current_layout(), vk::ImageLayout::eTransferDstOptimal);
        cmd.copyBufferToImage(staging->get_buffer(), image->get_image(),
            vk::ImageLayout::eTransferDstOptimal, regions);
        record_layout_transition(cmd, image->get_image(), full_range(*image),
            vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal);
    });

    image->set_current_layout(vk::ImageLayout::eShaderReadOnlyOptimal);
    cleanup_buffer(staging);
}

bool BackendResourceManager::copy_image_layer(
    const std::shared_ptr<VKImage>& src,
    const std::shared_ptr<VKImage>& dst,
    uint32_t src_layer,
    uint32_t dst_layer,
    SubmitMode mode)
{
    if (!src || !dst || src == dst
        || src_layer >= src->get_array_layers() || dst_layer >= dst->get_array_layers()
        || vk::blockSize(src->get_format()) != vk::blockSize(dst->get_format())
        || vk::blockExtent(src->get_format()) != vk::blockExtent(dst->get_format())
        || src->get_width() != dst->get_width() || src->get_height() != dst->get_height()) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "copy_image_layer: needs two distinct images of one size and texel block, and layers they have");
        return false;
    }

    const auto settled_layout = [](const std::shared_ptr<VKImage>& image) {
        const auto layout = image->get_current_layout();
        const bool transient = layout == vk::ImageLayout::eUndefined
            || layout == vk::ImageLayout::eTransferSrcOptimal
            || layout == vk::ImageLayout::eTransferDstOptimal;
        return transient ? vk::ImageLayout::eShaderReadOnlyOptimal : layout;
    };
    const auto src_restore = settled_layout(src);
    const auto dst_restore = settled_layout(dst);

    std::vector<vk::ImageCopy> regions(std::min(src->get_mip_levels(), dst->get_mip_levels()));
    for (uint32_t level = 0; level < regions.size(); ++level) {
        regions[level].srcSubresource = { src->get_aspect_flags(), level, src_layer, 1 };
        regions[level].dstSubresource = { dst->get_aspect_flags(), level, dst_layer, 1 };
        regions[level].extent = level_extent(*src, level);
    }

    auto record_command = [&](vk::CommandBuffer cmd) {
        record_layout_transition(cmd, src->get_image(), full_range(*src),
            src->get_current_layout(), vk::ImageLayout::eTransferSrcOptimal);
        record_layout_transition(cmd, dst->get_image(), full_range(*dst),
            dst->get_current_layout(), vk::ImageLayout::eTransferDstOptimal);

        cmd.copyImage(
            src->get_image(), vk::ImageLayout::eTransferSrcOptimal,
            dst->get_image(), vk::ImageLayout::eTransferDstOptimal,
            regions);

        record_layout_transition(cmd, src->get_image(), full_range(*src),
            vk::ImageLayout::eTransferSrcOptimal, src_restore);
        record_layout_transition(cmd, dst->get_image(), full_range(*dst),
            vk::ImageLayout::eTransferDstOptimal, dst_restore);
    };

    switch (mode) {
    case SubmitMode::DEFERRED:
        record_deferred_commands(record_command, { src, dst });
        break;
    case SubmitMode::ASYNC:
        if (!execute_async(record_command, { src, dst })) {
            return false;
        }
        break;
    case SubmitMode::IMMEDIATE:
        execute_immediate_commands(record_command);
        break;
    }

    src->set_current_layout(src_restore);
    dst->set_current_layout(dst_restore);

    return true;
}

bool BackendResourceManager::supports_block_compression() const
{
    return m_context.get_physical_device().getFeatures().textureCompressionBC == VK_TRUE;
}

bool BackendResourceManager::supports_blit(
    vk::Format src_format, vk::Format dst_format, vk::Filter filter) const
{
    const auto src_features = m_context.get_format_properties(src_format).optimalTilingFeatures;
    const auto dst_features = m_context.get_format_properties(dst_format).optimalTilingFeatures;

    if (!(src_features & vk::FormatFeatureFlagBits2::eBlitSrc)
        || !(dst_features & vk::FormatFeatureFlagBits2::eBlitDst)) {
        return false;
    }

    return filter != vk::Filter::eLinear
        || static_cast<bool>(src_features & vk::FormatFeatureFlagBits2::eSampledImageFilterLinear);
}

bool BackendResourceManager::supports_render_target(vk::Format format, bool storage) const
{
    const auto features = m_context.get_format_properties(format).optimalTilingFeatures;
    vk::FormatFeatureFlags2 required = vk::FormatFeatureFlagBits2::eColorAttachment
        | vk::FormatFeatureFlagBits2::eSampledImage;
    if (storage) {
        required |= vk::FormatFeatureFlagBits2::eStorageImage;
    }
    return (features & required) == required;
}

bool BackendResourceManager::supports_color_blend(vk::Format format) const
{
    const auto features = m_context.get_format_properties(format).optimalTilingFeatures;
    return static_cast<bool>(features & vk::FormatFeatureFlagBits2::eColorAttachmentBlend);
}

bool BackendResourceManager::supports_independent_blend() const
{
    return m_context.get_physical_device().getFeatures().independentBlend == VK_TRUE;
}

bool BackendResourceManager::blit_image(
    const std::shared_ptr<VKImage>& src,
    const std::shared_ptr<VKImage>& dst,
    const vk::ImageBlit& region,
    vk::Filter filter,
    SubmitMode mode)
{
    if (!src || !dst || src == dst) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "blit_image: source and destination must be two distinct initialised images");
        return false;
    }

    if (!supports_blit(src->get_format(), dst->get_format(), filter)) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "blit_image: formats {} to {} do not support a {} blit",
            vk::to_string(src->get_format()), vk::to_string(dst->get_format()), vk::to_string(filter));
        return false;
    }

    const auto settled_layout = [](const std::shared_ptr<VKImage>& image) {
        const auto layout = image->get_current_layout();
        const bool transient = layout == vk::ImageLayout::eUndefined
            || layout == vk::ImageLayout::eTransferSrcOptimal
            || layout == vk::ImageLayout::eTransferDstOptimal;
        return transient ? vk::ImageLayout::eShaderReadOnlyOptimal : layout;
    };
    const auto src_restore = settled_layout(src);
    const auto dst_restore = settled_layout(dst);

    auto record_command = [&](vk::CommandBuffer cmd) {
        record_layout_transition(cmd, src->get_image(), full_range(*src),
            src->get_current_layout(), vk::ImageLayout::eTransferSrcOptimal);
        record_layout_transition(cmd, dst->get_image(), full_range(*dst),
            dst->get_current_layout(), vk::ImageLayout::eTransferDstOptimal);

        cmd.blitImage(
            src->get_image(), vk::ImageLayout::eTransferSrcOptimal,
            dst->get_image(), vk::ImageLayout::eTransferDstOptimal,
            1, &region, filter);

        record_layout_transition(cmd, src->get_image(), full_range(*src),
            vk::ImageLayout::eTransferSrcOptimal, src_restore);
        record_layout_transition(cmd, dst->get_image(), full_range(*dst),
            vk::ImageLayout::eTransferDstOptimal, dst_restore);
    };

    switch (mode) {
    case SubmitMode::DEFERRED:
        record_deferred_commands(record_command, { src, dst });
        break;
    case SubmitMode::ASYNC:
        if (!execute_async(record_command, { src, dst })) {
            return false;
        }
        break;
    case SubmitMode::IMMEDIATE:
        execute_immediate_commands(record_command);
        break;
    }

    src->set_current_layout(src_restore);
    dst->set_current_layout(dst_restore);

    return true;
}

bool BackendResourceManager::generate_mip_chain(
    const std::shared_ptr<VKImage>& image,
    vk::Filter filter,
    SubmitMode mode)
{
    if (!image || !image->is_initialized()) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "generate_mip_chain: image is null or not initialized");
        return false;
    }

    const uint32_t levels = image->get_mip_levels();
    if (levels < 2) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "generate_mip_chain: image has one mip level");
        return false;
    }

    if (image->get_aspect_flags() != vk::ImageAspectFlagBits::eColor) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "generate_mip_chain: only color images have a mip chain to generate");
        return false;
    }

    if (!supports_blit(image->get_format(), image->get_format(), filter)) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "generate_mip_chain: format {} does not support a {} blit",
            vk::to_string(image->get_format()), vk::to_string(filter));
        return false;
    }

    const vk::ImageLayout old_layout = image->get_current_layout();
    const auto old_access = image_access_of(old_layout);
    const bool transient = !old_access
        || *old_access == ImageAccess::UNDEFINED
        || *old_access == ImageAccess::TRANSFER_SRC
        || *old_access == ImageAccess::TRANSFER_DST;
    const ImageAccess settled = transient ? ImageAccess::SHADER_READ : *old_access;

    auto record_command = [&](vk::CommandBuffer cmd) {
        const vk::Image handle = image->get_image();
        const vk::ImageAspectFlags aspect = image->get_aspect_flags();
        const uint32_t layers = image->get_array_layers();
        const auto level_range = [aspect, layers](uint32_t base, uint32_t count) {
            return vk::ImageSubresourceRange { aspect, base, count, 0, layers };
        };

        record_layout_transition(cmd, handle, level_range(0, 1),
            old_layout, vk::ImageLayout::eTransferSrcOptimal);
        record_access_barrier(cmd, handle, level_range(1, levels - 1),
            ImageAccess::UNDEFINED, ImageAccess::TRANSFER_DST);

        auto width = static_cast<int32_t>(image->get_width());
        auto height = static_cast<int32_t>(image->get_height());
        auto depth = static_cast<int32_t>(image->get_depth());

        for (uint32_t level = 1; level < levels; ++level) {
            const int32_t next_width = std::max(1, width / 2);
            const int32_t next_height = std::max(1, height / 2);
            const int32_t next_depth = std::max(1, depth / 2);

            vk::ImageBlit region {};
            region.srcSubresource = { aspect, level - 1, 0, layers };
            region.srcOffsets = std::array<vk::Offset3D, 2> { vk::Offset3D { 0, 0, 0 }, vk::Offset3D { width, height, depth } };
            region.dstSubresource = { aspect, level, 0, layers };
            region.dstOffsets = std::array<vk::Offset3D, 2> { vk::Offset3D { 0, 0, 0 }, vk::Offset3D { next_width, next_height, next_depth } };

            cmd.blitImage(
                handle, vk::ImageLayout::eTransferSrcOptimal,
                handle, vk::ImageLayout::eTransferDstOptimal,
                1, &region, filter);

            record_access_barrier(cmd, handle, level_range(level - 1, 1),
                ImageAccess::TRANSFER_SRC, settled);
            if (level + 1 < levels) {
                record_access_barrier(cmd, handle, level_range(level, 1),
                    ImageAccess::TRANSFER_DST, ImageAccess::TRANSFER_SRC);
            }

            width = next_width;
            height = next_height;
            depth = next_depth;
        }

        record_access_barrier(cmd, handle, level_range(levels - 1, 1),
            ImageAccess::TRANSFER_DST, settled);
    };

    switch (mode) {
    case SubmitMode::DEFERRED:
        record_deferred_commands(record_command, { image });
        break;
    case SubmitMode::ASYNC:
        if (!execute_async(record_command, { image })) {
            return false;
        }
        break;
    case SubmitMode::IMMEDIATE:
        execute_immediate_commands(record_command);
        break;
    }

    image->set_current_layout(image_access_info(settled).layout);

    return true;
}

vk::Sampler BackendResourceManager::create_sampler(
    vk::Filter filter,
    vk::SamplerAddressMode address_mode,
    float max_anisotropy)
{
    size_t hash = 0;
    auto hash_combine = [](size_t& seed, size_t value) {
        seed ^= value + 0x9e3779b9 + (seed << 6) + (seed >> 2);
    };

    hash_combine(hash, static_cast<size_t>(filter));
    hash_combine(hash, static_cast<size_t>(address_mode));
    hash_combine(hash, std::hash<float> {}(max_anisotropy));

    auto it = m_sampler_cache.find(hash);
    if (it != m_sampler_cache.end()) {
        MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Reusing cached sampler (hash: 0x{:X})", hash);
        return it->second;
    }

    vk::SamplerCreateInfo sampler_info;
    sampler_info.magFilter = filter;
    sampler_info.minFilter = filter;
    sampler_info.mipmapMode = vk::SamplerMipmapMode::eLinear;
    sampler_info.addressModeU = address_mode;
    sampler_info.addressModeV = address_mode;
    sampler_info.addressModeW = address_mode;
    sampler_info.mipLodBias = 0.0F;
    sampler_info.anisotropyEnable = max_anisotropy > 0.0F;
    sampler_info.maxAnisotropy = max_anisotropy;
    sampler_info.compareEnable = VK_FALSE;
    sampler_info.compareOp = vk::CompareOp::eAlways;
    sampler_info.minLod = 0.0F;
    sampler_info.maxLod = VK_LOD_CLAMP_NONE;
    sampler_info.borderColor = vk::BorderColor::eFloatOpaqueBlack;
    sampler_info.unnormalizedCoordinates = VK_FALSE;

    vk::Sampler sampler;
    try {
        sampler = m_context.get_device().createSampler(sampler_info);
    } catch (const vk::SystemError& e) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Failed to create sampler: {}", e.what());
        return nullptr;
    }

    m_sampler_cache[hash] = sampler;

    MF_INFO(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Created sampler (filter: {}, address: {}, anisotropy: {}, hash: 0x{:X})",
        vk::to_string(filter), vk::to_string(address_mode), max_anisotropy, hash);

    return sampler;
}

void BackendResourceManager::destroy_sampler(vk::Sampler sampler)
{
    if (!sampler) {
        return;
    }

    for (auto it = m_sampler_cache.begin(); it != m_sampler_cache.end(); ++it) {
        if (it->second == sampler) {
            m_sampler_cache.erase(it);
            break;
        }
    }

    m_context.get_device().destroySampler(sampler);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Destroyed sampler");
}

uint32_t BackendResourceManager::find_memory_type(uint32_t type_filter, vk::MemoryPropertyFlags properties) const
{
    vk::PhysicalDeviceMemoryProperties mem_properties;
    mem_properties = m_context.get_physical_device().getMemoryProperties();

    for (uint32_t i = 0; i < mem_properties.memoryTypeCount; i++) {
        if ((type_filter & (1 << i)) && (mem_properties.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }

    error<std::runtime_error>(
        Journal::Component::Core,
        Journal::Context::GraphicsBackend,
        std::source_location::current(),
        "Failed to find suitable memory type");

    return 0;
}

void BackendResourceManager::execute_immediate_commands(const std::function<void(vk::CommandBuffer)>& recorder)
{
    vk::CommandBuffer cmd = m_command_manager.begin_single_time_commands();
    recorder(cmd);
    m_command_manager.end_single_time_commands(cmd, m_context.get_graphics_queue());
}

TimelinePoint BackendResourceManager::execute_async(
    const std::function<void(vk::CommandBuffer)>& recorder,
    std::vector<std::shared_ptr<void>> keep_alive)
{
    std::vector<std::shared_ptr<void>> allocations;
    for (const auto& held : keep_alive) {
        if (auto it = m_image_allocations.find(held); it != m_image_allocations.end()) {
            allocations.push_back(it->second);
        }
    }
    keep_alive.insert(keep_alive.end(), allocations.begin(), allocations.end());

    const vk::CommandBuffer cmd = m_command_manager.begin_single_time_commands();
    if (!cmd) {
        return {};
    }

    recorder(cmd);

    const TimelinePoint point = m_command_manager.end_single_time_commands_async(cmd, m_context.get_graphics_queue());
    if (!point) {
        return {};
    }

    m_command_manager.note_produced(point);
    if (!keep_alive.empty()) {
        m_command_manager.retire_resource([held = std::move(keep_alive)]() mutable { held.clear(); }, point);
    }
    return point;
}

void BackendResourceManager::record_deferred_commands(
    const std::function<void(vk::CommandBuffer)>& recorder,
    std::vector<std::shared_ptr<void>> keep_alive)
{
    std::vector<std::shared_ptr<void>> allocations;
    for (const auto& held : keep_alive) {
        if (auto it = m_buffer_allocations.find(held);
            it != m_buffer_allocations.end()) {
            allocations.push_back(it->second);
        }
        if (auto it = m_image_allocations.find(held);
            it != m_image_allocations.end()) {
            allocations.push_back(it->second);
        }
    }
    keep_alive.insert(keep_alive.end(), allocations.begin(), allocations.end());
    m_command_manager.record_deferred_commands(recorder, std::move(keep_alive));
}

TimelinePoint BackendResourceManager::flush_deferred_commands()
{
    return m_command_manager.flush_deferred(m_context.get_graphics_queue());
}

void BackendResourceManager::cleanup()
{
    for (auto& [hash, sampler] : m_sampler_cache) {
        if (sampler) {
            m_context.get_device().destroySampler(sampler);
        }
    }
    m_sampler_cache.clear();

    auto buffers = m_managed_buffers;
    for (const auto& buffer : buffers) {
        if (!buffer) {
            continue;
        }
        buffer->get_buffer_resources().back_buffers.clear();
        if (buffer->is_initialized()) {
            cleanup_buffer(buffer);
        }
    }
    m_managed_buffers.clear();
    m_buffer_allocations.clear();
    m_raw_allocations.clear();
    for (const auto& [image, allocation] : m_image_allocations) {
        image->set_image_resources(VKImageResources {});
        image->set_host_transfer(false);
    }
    m_image_allocations.clear();
    m_buffer_allocation_sizes->reset();
    m_host_copy_layouts_ready = false;
    m_host_copy_src_layouts.clear();
    m_host_copy_dst_layouts.clear();
}

size_t BackendResourceManager::compute_sampler_hash(vk::Filter filter, vk::SamplerAddressMode address_mode, float max_anisotropy) const
{
    size_t hash = 0;
    auto hash_combine = [](size_t& seed, size_t value) {
        seed ^= value + 0x9e3779b9 + (seed << 6) + (seed >> 2);
    };

    hash_combine(hash, static_cast<size_t>(filter));
    hash_combine(hash, static_cast<size_t>(address_mode));
    hash_combine(hash, std::hash<float> {}(max_anisotropy));

    return hash;
}

}
