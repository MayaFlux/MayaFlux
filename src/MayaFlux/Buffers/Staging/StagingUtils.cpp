#include "StagingUtils.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/ComputeMeshBuffer.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"

#include "MayaFlux/Kakshya/NDData/MeshInsertion.hpp"
#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Kakshya/Utils/DataUtils.hpp"
#include "MayaFlux/Kinesis/Discrete/Extract.hpp"
#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"

#include "MayaFlux/Registry/BackendRegistry.hpp"
#include "MayaFlux/Registry/Service/BufferService.hpp"

namespace MayaFlux::Buffers {

void await_dispatches()
{
    auto* buffer_service = Registry::BackendRegistry::instance()
                               .get_service<Registry::Service::BufferService>();

    if (buffer_service && buffer_service->await_dispatches) {
        buffer_service->await_dispatches();
    }
}

namespace {

    void record_transfer_visibility(vk::CommandBuffer cmd)
    {
        const vk::MemoryBarrier2 barrier {
            vk::PipelineStageFlagBits2::eTransfer,
            vk::AccessFlagBits2::eTransferWrite,
            vk::PipelineStageFlagBits2::eAllCommands,
            vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite
        };

        vk::DependencyInfo dependency {};
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &barrier;
        cmd.pipelineBarrier2(dependency);
    }

    template <typename Fill>
    void write_host_visible(const std::shared_ptr<VKBuffer>& target, size_t bytes, size_t dst_offset, const Fill& fill, bool awaited = false)
    {
        if (dst_offset + bytes > target->get_size_bytes()) {
            error<std::runtime_error>(
                Journal::Component::Buffers,
                Journal::Context::BufferProcessing,
                std::source_location::current(),
                "Upload data size {} at offset {} exceeds buffer capacity {}",
                bytes, dst_offset, target->get_size_bytes());
        }

        auto& target_resources = target->get_buffer_resources();
        void* mapped = target_resources.mapped_ptr;
        if (!mapped) {
            error<std::runtime_error>(
                Journal::Component::Buffers,
                Journal::Context::BufferProcessing,
                std::source_location::current(),
                "Host-visible buffer has no mapped pointer");
        }

        if (!awaited) {
            await_dispatches();
        }

        fill(static_cast<uint8_t*>(mapped) + dst_offset);

        target->mark_dirty_range(dst_offset, bytes);

        auto buffer_service = Registry::BackendRegistry::instance()
                                  .get_service<Registry::Service::BufferService>();

        if (!buffer_service) {
            error<std::runtime_error>(
                Journal::Component::Buffers,
                Journal::Context::BufferProcessing,
                std::source_location::current(),
                "upload_host_visible requires a valid buffer service");
        }

        auto dirty_ranges = target->get_and_clear_dirty_ranges();
        for (auto& [offset, size] : dirty_ranges) {
            buffer_service->flush_range(
                target_resources.memory,
                offset,
                size);
        }
    }

    template <typename Fill>
    void write_device_local(
        const std::shared_ptr<VKBuffer>& target,
        const std::shared_ptr<VKBuffer>& staging_buffer,
        size_t bytes,
        size_t dst_offset,
        const Fill& fill)
    {
        if (dst_offset + bytes > target->get_size_bytes()) {
            error<std::runtime_error>(
                Journal::Component::Buffers,
                Journal::Context::BufferProcessing,
                std::source_location::current(),
                "Upload data size {} at offset {} exceeds buffer capacity {}",
                bytes, dst_offset, target->get_size_bytes());
        }

        auto& staging_resources = staging_buffer->get_buffer_resources();

        void* staging_mapped = staging_resources.mapped_ptr;
        if (!staging_mapped) {
            error<std::runtime_error>(
                Journal::Component::Buffers,
                Journal::Context::BufferProcessing,
                std::source_location::current(),
                "Staging buffer has no mapped pointer");
        }

        auto buffer_service = Registry::BackendRegistry::instance()
                                  .get_service<Registry::Service::BufferService>();

        if (!buffer_service || !buffer_service->execute_async) {
            error<std::runtime_error>(
                Journal::Component::Buffers,
                Journal::Context::BufferProcessing,
                std::source_location::current(),
                "upload_device_local requires a valid buffer service");
        }

        staging_buffer->await_use();

        fill(staging_mapped);
        staging_buffer->mark_dirty_range(0, bytes);

        auto dirty_ranges = staging_buffer->get_and_clear_dirty_ranges();
        for (auto& [offset, size] : dirty_ranges) {
            buffer_service->flush_range(
                staging_resources.memory,
                offset,
                size);
        }

        const vk::Buffer source = staging_resources.buffer;
        const vk::Buffer destination = target->get_buffer_resources().buffer;

        const auto [timeline, value] = buffer_service->execute_async(
            [source, destination, bytes, dst_offset](void* command_buffer) {
                vk::CommandBuffer cmd(static_cast<VkCommandBuffer>(command_buffer));
                const vk::BufferCopy region { 0, dst_offset, bytes };
                cmd.copyBuffer(source, destination, 1, &region);
                record_transfer_visibility(cmd);
            },
            { staging_buffer, target });

        if (value == 0) {
            error<std::runtime_error>(
                Journal::Component::Buffers,
                Journal::Context::BufferProcessing,
                std::source_location::current(),
                "upload_device_local: copy submission failed");
        }

        staging_buffer->note_use(timeline, value);
        target->note_use(timeline, value);
        target->mark_content_dirty();
    }

} // namespace

void upload_host_visible(const std::shared_ptr<VKBuffer>& target, const Kakshya::DataVariant& data, size_t dst_offset)
{
    Kakshya::DataAccess accessor(
        const_cast<Kakshya::DataVariant&>(data),
        {},
        target->get_modality());

    auto [ptr, bytes, format_hint] = accessor.gpu_buffer();
    const void* source = ptr;
    const size_t count = bytes;

    write_host_visible(target, count, dst_offset, [source, count](void* destination) {
        std::memcpy(destination, source, count);
    });
}

void upload_device_local(const std::shared_ptr<VKBuffer>& target, const std::shared_ptr<VKBuffer>& staging_buffer, const Kakshya::DataVariant& data, size_t dst_offset)
{
    Kakshya::DataAccess accessor(
        const_cast<Kakshya::DataVariant&>(data),
        {},
        target->get_modality());

    auto [ptr, bytes, format_hint] = accessor.gpu_buffer();
    const void* source = ptr;
    const size_t count = bytes;

    write_device_local(target, staging_buffer, count, dst_offset, [source, count](void* destination) {
        std::memcpy(destination, source, count);
    });
}

uint64_t allocate_address_slot(VKBufferResources::GenerationSlot& slot, const void* data, size_t size)
{
    retire_slot(slot);

    const auto service = Registry::BackendRegistry::instance().get_service<Registry::Service::BufferService>();
    if (!service || !data || size == 0) {
        return 0;
    }

    const auto usage = static_cast<uint32_t>(static_cast<VkBufferUsageFlags>(
        vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress));
    const auto memory = static_cast<uint32_t>(static_cast<VkMemoryPropertyFlags>(
        vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent));

    void* out_buffer = nullptr;
    void* out_memory = nullptr;
    void* out_mapped = nullptr;
    service->allocate_raw_buffer(size, usage, memory, true, out_buffer, out_memory, out_mapped);
    if (!out_mapped) {
        service->retire_raw_buffer(out_buffer);
        return 0;
    }
    std::memcpy(out_mapped, data, size);

    slot.buffer = static_cast<vk::Buffer>(static_cast<VkBuffer>(out_buffer));
    slot.memory = static_cast<vk::DeviceMemory>(static_cast<VkDeviceMemory>(out_memory));
    slot.mapped_ptr = out_mapped;
    return service->get_raw_device_address(out_buffer);
}

void retire_slot(VKBufferResources::GenerationSlot& slot)
{
    if (slot.buffer) {
        if (const auto service = Registry::BackendRegistry::instance().get_service<Registry::Service::BufferService>()) {
            service->retire_raw_buffer(static_cast<VkBuffer>(slot.buffer));
        }
    }
    slot = {};
}

void upload_back_buffer(
    const VKBufferResources::GenerationSlot& slot,
    const void* data,
    size_t size,
    std::shared_ptr<VKBuffer>& staging)
{
    auto handle = upload_back_buffer_async(slot, data, size, staging);
    resolve_transfer(handle);
}

TransferHandle upload_back_buffer_async(
    const VKBufferResources::GenerationSlot& slot,
    const void* data,
    size_t size,
    std::shared_ptr<VKBuffer>& staging,
    size_t staging_offset)
{
    if (!data || size == 0)
        return {};

    if (slot.mapped_ptr) {
        await_dispatches();
        std::memcpy(slot.mapped_ptr, data, size);
        return {};
    }

    auto buffer_service = Registry::BackendRegistry::instance()
                              .get_service<Registry::Service::BufferService>();

    if (!buffer_service
        || !buffer_service->execute_fenced
        || !buffer_service->wait_fenced
        || !buffer_service->release_fenced
        || !buffer_service->flush_range) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "upload_back_buffer_async: BufferService unavailable");
    }

    if (!staging || staging->get_size_bytes() < staging_offset + size)
        staging = create_staging_buffer(staging_offset + size);

    void* ptr = staging->get_mapped_ptr();
    if (!ptr) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "upload_back_buffer_async: staging buffer has no mapped pointer");
    }

    std::memcpy(static_cast<uint8_t*>(ptr) + staging_offset, data, size);

    auto& resources = staging->get_buffer_resources();
    buffer_service->flush_range(resources.memory, staging_offset, size);

    auto handle = buffer_service->copy_buffer_fenced(
        static_cast<void*>(staging->get_buffer()),
        static_cast<void*>(slot.buffer),
        size, staging_offset, 0);

    if (!handle) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "upload_back_buffer_async: copy_buffer_fenced returned null");
    }

    return handle;
}

void resolve_transfer(TransferHandle& handle)
{
    if (!handle)
        return;

    auto buffer_service = Registry::BackendRegistry::instance()
                              .get_service<Registry::Service::BufferService>();

    if (buffer_service && buffer_service->wait_fenced && buffer_service->release_fenced) {
        buffer_service->wait_fenced(handle);
        buffer_service->release_fenced(handle);
    }

    handle.reset();
}

bool transfer_complete(const TransferHandle& handle)
{
    if (!handle)
        return true;

    const auto buffer_service = Registry::BackendRegistry::instance()
                                    .get_service<Registry::Service::BufferService>();
    return !buffer_service || !buffer_service->fenced_complete || buffer_service->fenced_complete(handle);
}

void download_host_visible(const std::shared_ptr<VKBuffer>& source, const std::shared_ptr<VKBuffer>& target)
{
    auto& source_resources = source->get_buffer_resources();
    void* mapped = source_resources.mapped_ptr;
    if (!mapped) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "Host-visible buffer has no mapped pointer");
    }

    await_dispatches();

    source->mark_invalid_range(0, source->get_size_bytes());

    auto buffer_service = Registry::BackendRegistry::instance()
                              .get_service<Registry::Service::BufferService>();

    if (!buffer_service) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "upload_host_visible requires a valid buffer service");
    }

    auto invalid_ranges = source->get_and_clear_invalid_ranges();
    for (auto& [offset, size] : invalid_ranges) {
        buffer_service->invalidate_range(
            source_resources.memory,
            offset,
            size);
    }

    std::vector<uint8_t> raw_bytes(source->get_size_bytes());
    std::memcpy(raw_bytes.data(), mapped, source->get_size_bytes());

    std::dynamic_pointer_cast<VKBuffer>(target)->set_data({ raw_bytes });
}

void download_device_local(const std::shared_ptr<VKBuffer>& source, const std::shared_ptr<VKBuffer>& target, const std::shared_ptr<VKBuffer>& staging_buffer)
{
    auto buffer_service = Registry::BackendRegistry::instance()
                              .get_service<Registry::Service::BufferService>();

    if (!buffer_service) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "download_device_local requires a valid buffer service");
    }

    buffer_service->copy_buffer(
        static_cast<void*>(source->get_buffer()),
        static_cast<void*>(staging_buffer->get_buffer()),
        source->get_size_bytes(), 0, 0);

    staging_buffer->mark_invalid_range(0, source->get_size_bytes());

    auto& staging_resources = staging_buffer->get_buffer_resources();
    auto invalid_ranges = staging_buffer->get_and_clear_invalid_ranges();
    for (auto& [offset, size] : invalid_ranges) {
        buffer_service->invalidate_range(
            staging_resources.memory,
            offset,
            size);
    }

    void* staging_mapped = staging_resources.mapped_ptr;
    if (!staging_mapped) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "Staging buffer has no mapped pointer");
    }

    std::vector<uint8_t> raw_bytes(source->get_size_bytes());
    std::memcpy(raw_bytes.data(), staging_mapped, source->get_size_bytes());

    std::dynamic_pointer_cast<VKBuffer>(target)->set_data({ raw_bytes });
}

TransferHandle download_back_buffer_async(
    const VKBufferResources::GenerationSlot& slot,
    size_t size,
    std::shared_ptr<VKBuffer>& staging,
    size_t staging_offset)
{
    if (size == 0 || slot.mapped_ptr)
        return {};

    auto buffer_service = Registry::BackendRegistry::instance()
                              .get_service<Registry::Service::BufferService>();

    if (!buffer_service
        || !buffer_service->execute_fenced
        || !buffer_service->wait_fenced
        || !buffer_service->release_fenced
        || !buffer_service->invalidate_range) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "download_back_buffer_async: BufferService unavailable");
    }

    if (!staging || staging->get_size_bytes() < staging_offset + size)
        staging = create_staging_buffer(staging_offset + size);

    return buffer_service->copy_buffer_fenced(
        static_cast<void*>(slot.buffer),
        static_cast<void*>(staging->get_buffer()),
        size, 0, staging_offset);
}

void resolve_back_buffer_read(
    TransferHandle& handle,
    const VKBufferResources::GenerationSlot& slot,
    void* data,
    size_t size,
    std::shared_ptr<VKBuffer>& staging,
    size_t staging_offset)
{
    if (!data || size == 0)
        return;

    if (!handle) {
        if (slot.mapped_ptr) {
            await_dispatches();
            std::memcpy(data, slot.mapped_ptr, size);
        }
        return;
    }

    auto buffer_service = Registry::BackendRegistry::instance()
                              .get_service<Registry::Service::BufferService>();

    buffer_service->wait_fenced(handle);

    auto& resources = staging->get_buffer_resources();
    buffer_service->invalidate_range(resources.memory, staging_offset, size);

    const auto* base = static_cast<const uint8_t*>(staging->get_mapped_ptr());
    std::memcpy(data, base + staging_offset, size);

    buffer_service->release_fenced(handle);
    handle.reset();
}

void download_back_buffer(
    const VKBufferResources::GenerationSlot& slot,
    void* data,
    size_t size,
    std::shared_ptr<VKBuffer>& staging)
{
    auto handle = download_back_buffer_async(slot, size, staging);
    resolve_back_buffer_read(handle, slot, data, size, staging);
}

bool is_device_local(const std::shared_ptr<VKBuffer>& buffer)
{
    return buffer && !buffer->is_host_visible();
}

bool is_transfer_source(const std::shared_ptr<VKBuffer>& buffer)
{
    return buffer
        && static_cast<bool>(buffer->get_usage_flags() & vk::BufferUsageFlagBits::eTransferSrc);
}

Portal::Graphics::GpuBufferHandle gpu_buffer_handle(const std::shared_ptr<VKBuffer>& buffer)
{
    if (!buffer) {
        return {};
    }

    const auto& resources = buffer->get_buffer_resources();
    return {
        .buffer = resources.buffer,
        .mapped_ptr = resources.mapped_ptr,
        .size_bytes = buffer->get_size_bytes(),
    };
}

Portal::Graphics::GpuBufferHandle gpu_buffer_handle(
    const VKBufferResources::GenerationSlot& slot,
    size_t size_bytes)
{
    if (!slot.buffer) {
        return {};
    }

    return {
        .buffer = slot.buffer,
        .mapped_ptr = slot.mapped_ptr,
        .size_bytes = size_bytes,
    };
}

VKBufferResources::GenerationSlot generation_slot(const Portal::Graphics::GpuBufferHandle& handle)
{
    VKBufferResources::GenerationSlot slot;
    slot.buffer = handle.buffer;
    slot.mapped_ptr = handle.mapped_ptr;
    return slot;
}

std::optional<Kakshya::VertexLayout> resolve_vertex_layout(
    const std::shared_ptr<VKBuffer>& source)
{
    if (!source || !source->is_initialized()) {
        return std::nullopt;
    }

    auto layout = source->get_vertex_layout();
    if (!layout || layout->stride_bytes == 0 || layout->vertex_count == 0
        || layout->vertex_count > source->get_size_bytes() / layout->stride_bytes) {
        return std::nullopt;
    }

    return layout;
}

std::optional<Kakshya::MeshData> triangle_soup_mesh(std::span<const uint8_t> vertex_bytes)
{
    std::vector<uint32_t> indices(vertex_bytes.size() / sizeof(Kakshya::MeshVertex));
    std::ranges::iota(indices, 0U);

    auto mesh_data = Kakshya::MeshData::empty();
    Kakshya::MeshInsertion ins(mesh_data.vertex_variant, mesh_data.index_variant);
    ins.insert_flat(
        vertex_bytes,
        std::span<const uint32_t>(indices),
        Kakshya::VertexLayout::for_meshes(sizeof(Kakshya::MeshVertex)));
    auto access = ins.build();
    if (!access) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "triangle_soup_mesh: MeshInsertion::build() failed");
        return std::nullopt;
    }
    mesh_data.layout = access->layout;

    return mesh_data;
}

std::optional<Kakshya::MeshData> download_compute_mesh(
    const std::shared_ptr<ComputeMeshBuffer>& buffer)
{
    if (!buffer) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "download_compute_mesh: null buffer");
        return std::nullopt;
    }

    const auto vertex_count = buffer->get_live_vertex_count();
    if (!vertex_count) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "download_compute_mesh: no mesh processor (setup_processors() has not been called) "
            "or the counter buffer is not host-visible or not allocated yet");
        return std::nullopt;
    }
    if (*vertex_count == 0) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "download_compute_mesh: live vertex count is zero");
        return std::nullopt;
    }

    std::vector<uint8_t> bytes(static_cast<size_t>(*vertex_count) * sizeof(Kakshya::MeshVertex));
    std::shared_ptr<VKBuffer> staging;
    download_back_buffer(generation_slot(gpu_buffer_handle(buffer)), bytes.data(), bytes.size(), staging);

    return triangle_soup_mesh(bytes);
}

std::shared_ptr<VKBuffer> create_staging_buffer(size_t size)
{
    auto buffer = std::make_shared<VKBuffer>(
        size,
        VKBuffer::Usage::STAGING,
        Kakshya::DataModality::UNKNOWN);

    auto buffer_service = Registry::BackendRegistry::instance()
                              .get_service<Registry::Service::BufferService>();
    if (!buffer_service) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "create_staging_buffer requires a valid buffer service");
    }

    buffer_service->initialize_buffer(buffer);

    return buffer;
}

std::shared_ptr<VKBuffer> create_image_staging_buffer(size_t size)
{
    auto buf = std::make_shared<VKBuffer>(
        size,
        VKBuffer::Usage::STAGING,
        Kakshya::DataModality::IMAGE_COLOR);

    auto buffer_service = Registry::BackendRegistry::instance()
                              .get_service<Registry::Service::BufferService>();

    if (!buffer_service) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "create_image_staging_buffer requires a valid buffer service");
    }

    buffer_service->initialize_buffer(buf);

    MF_DEBUG(Journal::Component::Buffers, Journal::Context::BufferProcessing,
        "create_image_staging_buffer: allocated {} bytes", size);

    return buf;
}

void ensure_gpu_capacity(
    const std::shared_ptr<VKBuffer>& target,
    const std::shared_ptr<VKBuffer>& staging,
    size_t required,
    float growth_factor)
{
    if (required <= target->get_size_bytes()) {
        return;
    }

    const auto new_size = static_cast<size_t>(static_cast<float>(required) * growth_factor);

    target->resize(new_size, false);

    if (staging) {
        staging->resize(new_size, false);
    }
}

void upload_intervals(
    const void* base,
    std::span<const std::pair<size_t, size_t>> intervals,
    const std::shared_ptr<VKBuffer>& target,
    std::shared_ptr<VKBuffer>& staging)
{
    if (!target) {
        error<std::invalid_argument>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "upload_intervals: target buffer is null");
    }

    std::vector<std::pair<size_t, size_t>> pending;
    pending.reserve(intervals.size());
    for (const auto& interval : intervals) {
        if (interval.first < interval.second) {
            pending.push_back(interval);
        }
    }

    if (!base || pending.empty()) {
        return;
    }

    const auto merged = Kinesis::Discrete::merge_intervals(pending);

    if (merged.back().second > target->get_size_bytes()) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "upload_intervals: range end {} exceeds buffer capacity {}",
            merged.back().second, target->get_size_bytes());
    }

    auto buffer_service = Registry::BackendRegistry::instance()
                              .get_service<Registry::Service::BufferService>();

    if (!buffer_service || !buffer_service->flush_range) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "upload_intervals requires a valid buffer service");
    }

    const auto* src = static_cast<const uint8_t*>(base);

    if (target->is_host_visible()) {
        auto* mapped = static_cast<uint8_t*>(target->get_mapped_ptr());
        if (!mapped) {
            error<std::runtime_error>(
                Journal::Component::Buffers,
                Journal::Context::BufferProcessing,
                std::source_location::current(),
                "Host-visible buffer has no mapped pointer");
        }

        const auto memory = target->get_buffer_resources().memory;
        for (const auto& [start, end] : merged) {
            std::memcpy(mapped + start, src + start, end - start);
            buffer_service->flush_range(memory, start, end - start);
        }
        target->mark_content_dirty();
        return;
    }

    if (!buffer_service->execute_async) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "upload_intervals requires execute_async for device-local targets");
    }

    size_t packed_bytes = 0;
    for (const auto& [start, end] : merged) {
        packed_bytes += end - start;
    }

    if (!staging || staging->get_size_bytes() < packed_bytes) {
        staging = create_staging_buffer(packed_bytes);
    }
    staging->await_use();

    auto* staged = static_cast<uint8_t*>(staging->get_mapped_ptr());
    if (!staged) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "Staging buffer has no mapped pointer");
    }

    std::vector<vk::BufferCopy> regions;
    regions.reserve(merged.size());
    size_t packed_offset = 0;
    for (const auto& [start, end] : merged) {
        const size_t length = end - start;
        std::memcpy(staged + packed_offset, src + start, length);
        regions.emplace_back(packed_offset, start, length);
        packed_offset += length;
    }

    auto& staging_resources = staging->get_buffer_resources();
    buffer_service->flush_range(staging_resources.memory, 0, packed_bytes);

    const vk::Buffer source = staging_resources.buffer;
    const vk::Buffer destination = target->get_buffer_resources().buffer;
    const auto [timeline, value] = buffer_service->execute_async(
        [source, destination, regions = std::move(regions)](void* command_buffer) {
            vk::CommandBuffer cmd(static_cast<VkCommandBuffer>(command_buffer));
            cmd.copyBuffer(source, destination, regions);
            record_transfer_visibility(cmd);
        },
        { staging, target });

    if (value == 0) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "upload_intervals: copy submission failed");
    }

    staging->note_use(timeline, value);
    target->note_use(timeline, value);
    target->mark_content_dirty();
}

void upload_to_gpu(
    const void* data,
    size_t size,
    const std::shared_ptr<VKBuffer>& target,
    const std::shared_ptr<VKBuffer>& staging,
    size_t dst_offset,
    bool awaited)
{
    if (!target) {
        error<std::invalid_argument>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "upload_to_gpu: target buffer is null");
    }

    if (size == 0) {
        return;
    }

    const auto copy = [data, size](void* destination) {
        std::memcpy(destination, data, size);
    };

    if (target->is_host_visible()) {
        write_host_visible(target, size, dst_offset, copy, awaited);
    } else {
        std::shared_ptr<VKBuffer> staging_buf = staging;

        if (!staging_buf) {
            staging_buf = create_staging_buffer(size);
        }

        write_device_local(target, staging_buf, size, dst_offset, copy);
    }
}

bool clear_gpu_buffer(const std::shared_ptr<VKBuffer>& target)
{
    if (!target || !target->is_initialized()) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "clear_gpu_buffer: buffer is null or not registered");
        return false;
    }

    if (target->is_host_visible() && target->get_mapped_ptr()) {
        target->await_use();
        std::memset(target->get_mapped_ptr(), 0, target->get_size_bytes());
        return true;
    }

    if (!(target->get_usage_flags() & vk::BufferUsageFlagBits::eTransferDst)) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "clear_gpu_buffer: unmapped buffer usage lacks transfer destination");
        return false;
    }

    auto* buffer_service = Registry::BackendRegistry::instance()
                               .get_service<Registry::Service::BufferService>();

    if (!buffer_service || !buffer_service->execute_async) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "clear_gpu_buffer: BufferService unavailable");
        return false;
    }

    const vk::Buffer buffer = target->get_buffer_resources().buffer;
    const auto [timeline, value] = buffer_service->execute_async(
        [buffer](void* command_buffer) {
            vk::CommandBuffer cmd(static_cast<VkCommandBuffer>(command_buffer));
            cmd.fillBuffer(buffer, 0, VK_WHOLE_SIZE, 0);
            record_transfer_visibility(cmd);
        },
        { target });

    if (value == 0) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "clear_gpu_buffer: fill submission failed");
        return false;
    }

    target->note_use(timeline, value);
    return true;
}

void upload_resizing(
    const void* data,
    size_t size,
    const std::shared_ptr<VKBuffer>& target,
    const std::shared_ptr<VKBuffer>& staging,
    float growth_factor)
{
    ensure_gpu_capacity(target, staging, size, growth_factor);
    upload_to_gpu(data, size, target, staging);
}

void download_from_gpu(
    const std::shared_ptr<VKBuffer>& source,
    void* data,
    size_t size,
    const std::shared_ptr<VKBuffer>& staging)
{
    if (!source) {
        error<std::invalid_argument>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "download_from_gpu: source buffer is null");
    }

    if (size == 0) {
        return;
    }

    auto temp_target = std::make_shared<VKBuffer>(
        size, VKBuffer::Usage::STAGING, Kakshya::DataModality::UNKNOWN);

    auto buffer_service = Registry::BackendRegistry::instance()
                              .get_service<Registry::Service::BufferService>();

    if (!buffer_service) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "download_from_gpu requires a valid buffer service");
    }

    buffer_service->initialize_buffer(temp_target);

    if (source->is_host_visible()) {
        download_host_visible(source, temp_target);
    } else {
        std::shared_ptr<VKBuffer> staging_buf = staging;

        if (!staging_buf) {
            staging_buf = create_staging_buffer(size);
        }

        download_device_local(source, temp_target, staging_buf);
    }

    auto temp_data = temp_target->get_data();

    if (temp_data.empty()) {
        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "download_from_gpu: failed to retrieve data from temporary buffer");
    }

    if (temp_data.size() > 1) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "download_from_gpu: unexpected multiple data variants in temporary buffer. Only the first will be used.");
    }

    Kakshya::DataAccess accessor(
        const_cast<Kakshya::DataVariant&>(temp_data[0]),
        {},
        source->get_modality());

    auto [ptr, bytes, format_hint] = accessor.gpu_buffer();

    std::memcpy(data, ptr, std::min(size, bytes));
}

std::span<const float> download_and_normalise(
    const std::shared_ptr<Core::VKImage>& image,
    std::vector<uint8_t>& raw_staging,
    std::vector<float>& work)
{
    if (!image || !image->is_initialized())
        return {};

    auto& loom = Portal::Graphics::TextureLoom::instance();

    const auto fmt_opt = loom.from_vulkan_format(image->get_format());
    if (!fmt_opt)
        return {};

    const size_t byte_size = static_cast<size_t>(image->get_width())
        * image->get_height()
        * loom.get_bytes_per_pixel(*fmt_opt);

    if (byte_size == 0)
        return {};

    raw_staging.resize(byte_size);
    loom.download_data(image, raw_staging.data(), byte_size);

    Kakshya::DataVariant variant { raw_staging };
    return Kakshya::as_normalised_float(variant, work);
}

void upload_audio_to_gpu(
    const std::shared_ptr<AudioBuffer>& audio_buffer,
    const std::shared_ptr<VKBuffer>& gpu_buffer,
    const std::shared_ptr<VKBuffer>& staging)
{
    const auto modality = gpu_buffer->get_modality();
    if (modality != Kakshya::DataModality::AUDIO_1D
        && modality != Kakshya::DataModality::AUDIO_MULTICHANNEL
        && modality != Kakshya::DataModality::UNKNOWN) {

        error<std::runtime_error>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "GPU buffer modality is {} but audio requires AUDIO_1D or AUDIO_MULTICHANNEL. "
            "Create VKBuffer with DataModality::AUDIO_1D or AUDIO_MULTICHANNEL.",
            Kakshya::modality_to_string(modality));
    }

    auto& audio_data = audio_buffer->get_data();

    if (audio_data.empty()) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "AudioBuffer contains no data to upload");
        return;
    }

    const void* data_ptr = audio_data.data();
    size_t data_bytes = audio_data.size() * sizeof(double);

    upload_to_gpu(data_ptr, data_bytes, gpu_buffer, staging);

    MF_DEBUG(Journal::Component::Buffers, Journal::Context::BufferProcessing,
        "Uploaded {} bytes of double-precision audio to GPU", data_bytes);
}

void download_audio_from_gpu(
    const std::shared_ptr<VKBuffer>& gpu_buffer,
    const std::shared_ptr<AudioBuffer>& audio_buffer,
    const std::shared_ptr<VKBuffer>& staging)
{
    Kakshya::DataVariant downloaded_data;

    auto dimensions = std::vector<Kakshya::DataDimension> {
        Kakshya::DataDimension::time(
            gpu_buffer->get_size_bytes() / sizeof(double),
            "samples")
    };
    Kakshya::DataAccess accessor = download_to_view<double>(
        gpu_buffer, downloaded_data, dimensions,
        Kakshya::DataModality::AUDIO_1D, staging);

    auto double_view = accessor.view<double>();

    audio_buffer->get_data() = std::vector<double>(double_view.begin(), double_view.end());

    MF_DEBUG(Journal::Component::Buffers, Journal::Context::BufferProcessing,
        "Downloaded {} samples of double-precision audio from GPU", double_view.size());
}

} // namespace MayaFlux::Buffers
