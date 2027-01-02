#include "GpuResourceManager.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"
#include "MayaFlux/Kakshya/Semantic/TensorContainer.hpp"
#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Yantra {

//==============================================================================
// Buffer slot
//==============================================================================

struct VulkanBufferSlot {
    vk::Buffer buffer;
    vk::DeviceMemory memory;
    void* mapped_ptr { nullptr };
    size_t allocated_bytes {};
    uint64_t address {};
    /** The host reads it uncached, a few bytes at a time over the bus. */
    bool slow_to_read { false };
};

//==============================================================================
// PIMPL — one per pipeline unit
//==============================================================================

struct GpuResourceManagerImpl {
    std::vector<VulkanBufferSlot> buffers;

    /** True when set 0 is a push descriptor set and the allocated sets start at set 1. */
    bool push_set_zero {};

    /** Set 0 writes, one per binding, recorded into each command buffer that dispatches the unit. */
    std::vector<Portal::Graphics::PushDescriptorWrite> push_writes;

    /** Buffer last written into each allocated set's binding, so unchanged bindings are not rewritten. */
    std::map<std::pair<uint32_t, uint32_t>, std::pair<vk::Buffer, size_t>> written;
};

//==============================================================================
// File-local helpers
//==============================================================================

namespace {

    std::optional<uint32_t> try_memory_type(vk::PhysicalDevice phys,
        uint32_t type_filter,
        vk::MemoryPropertyFlags props)
    {
        auto mem_props = phys.getMemoryProperties();
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
            if ((type_filter & (1U << i))
                && (mem_props.memoryTypes[i].propertyFlags & props) == props) {
                return i;
            }
        }
        return std::nullopt;
    }

    uint32_t find_memory_type(vk::PhysicalDevice phys,
        uint32_t type_filter,
        vk::MemoryPropertyFlags props,
        vk::MemoryPropertyFlags fallback_props = {})
    {
        if (const auto type = try_memory_type(phys, type_filter, props))
            return *type;
        if (fallback_props) {
            if (const auto type = try_memory_type(phys, type_filter, fallback_props))
                return *type;
        }
        error<std::runtime_error>(
            Journal::Component::Yantra,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "GpuResourceManager: no suitable memory type found");
    }

    void free_slot(vk::Device device, VulkanBufferSlot& slot)
    {
        if (slot.mapped_ptr) {
            device.unmapMemory(slot.memory);
            slot.mapped_ptr = nullptr;
        }
        if (slot.buffer) {
            device.destroyBuffer(slot.buffer);
            slot.buffer = vk::Buffer {};
        }
        if (slot.memory) {
            device.freeMemory(slot.memory);
            slot.memory = vk::DeviceMemory {};
        }
        slot.allocated_bytes = 0;
        slot.address = 0;
    }

    /** @brief Where a manager records: the piece it was given, its recording, or nowhere. */
    struct RecordingTarget {
        GpuDispatchRecorder* recording { nullptr };
        GpuDispatchRecorder::Piece* piece { nullptr };

        [[nodiscard]] explicit operator bool() const noexcept { return piece || recording; }
        [[nodiscard]] Portal::Graphics::CommandBufferID command() const { return piece ? piece->command() : recording->command(); }
    };

    /**
     * @brief Run release once work recorded or submitted so far has completed.
     *
     * With a recording, work it holds but has not submitted counts too.
     */
    void release_after_use(const RecordingTarget& target, std::function<void()> release)
    {
        if (target.piece) {
            target.piece->release_after(std::move(release));
        } else if (target.recording) {
            target.recording->release_after(std::move(release));
        } else {
            Portal::Graphics::get_command_relay().release_after_submit(std::move(release));
        }
    }

    /**
     * @brief Detach a slot's buffer and free it once work using it has completed.
     */
    void retire_slot(VulkanBufferSlot& slot, const RecordingTarget& target)
    {
        if (!slot.buffer && !slot.memory) {
            slot = VulkanBufferSlot {};
            return;
        }

        release_after_use(target, [device = Portal::Graphics::get_command_relay().get_device(), retired = slot]() mutable {
            free_slot(device, retired);
        });
        slot = VulkanBufferSlot {};
    }

    /**
     * @brief Allocate and map a host visible buffer slot.
     *
     * By default the memory is host cached system memory, which suits buffers
     * the host reads back. With prefer_device_local the slot first tries
     * device local, host visible, host coherent memory (the BAR heap), so a
     * buffer that only shaders touch is read and written at device speed
     * instead of across the bus. When no such memory type exists, or the heap
     * is full, the default memory is used, so the request never fails where
     * the default would succeed. Host reads of device local memory are
     * uncached, so it is meant for small or write only host access.
     *
     * A slot that already holds a buffer has it retired, not freed, since
     * recorded or submitted work may still read it. The size is rounded up to
     * a multiple of four bytes. The buffer always accepts transfer writes, so
     * recorded writes and fills can cover any slot, transfer reads, which is
     * how the host gets at memory it reads slowly, and indirect commands.
     *
     * With any_queue every queue family may read it without being given it first.
     */
    void allocate_slot(vk::Device device, vk::PhysicalDevice phys,
        VulkanBufferSlot& slot, size_t byte_size, const RecordingTarget& target,
        vk::BufferUsageFlags extra_usage = vk::BufferUsageFlagBits::eStorageBuffer,
        bool prefer_device_local = false, bool any_queue = false)
    {
        retire_slot(slot, target);

        byte_size = (byte_size + 3U) & ~size_t { 3U };

        vk::BufferCreateInfo bi;
        bi.size = byte_size;
        bi.usage = extra_usage | vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eTransferDst
            | vk::BufferUsageFlagBits::eIndirectBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress;
        bi.sharingMode = vk::SharingMode::eExclusive;
        std::vector<uint32_t> families;
        if (any_queue) {
            families.resize(phys.getQueueFamilyProperties().size());
            std::iota(families.begin(), families.end(), 0U);
        }
        if (families.size() > 1) {
            bi.sharingMode = vk::SharingMode::eConcurrent;
            bi.setQueueFamilyIndices(families);
        }
        slot.buffer = device.createBuffer(bi);

        auto req = device.getBufferMemoryRequirements(slot.buffer);

        vk::MemoryAllocateInfo ai;
        ai.allocationSize = req.size;
        vk::MemoryAllocateFlagsInfo alloc_flags {};
        alloc_flags.flags = vk::MemoryAllocateFlagBits::eDeviceAddress;
        ai.pNext = &alloc_flags;

        if (prefer_device_local) {
            const auto resident = try_memory_type(phys, req.memoryTypeBits,
                vk::MemoryPropertyFlagBits::eDeviceLocal
                    | vk::MemoryPropertyFlagBits::eHostVisible
                    | vk::MemoryPropertyFlagBits::eHostCoherent);
            if (resident) {
                ai.memoryTypeIndex = *resident;
                try {
                    slot.memory = device.allocateMemory(ai);
                } catch (const vk::SystemError&) {
                    slot.memory = vk::DeviceMemory {};
                }
            }
        }

        if (!slot.memory) {
            ai.memoryTypeIndex = find_memory_type(phys, req.memoryTypeBits,
                vk::MemoryPropertyFlagBits::eHostVisible
                    | vk::MemoryPropertyFlagBits::eHostCoherent
                    | vk::MemoryPropertyFlagBits::eHostCached,
                vk::MemoryPropertyFlagBits::eHostVisible
                    | vk::MemoryPropertyFlagBits::eHostCoherent);
            slot.memory = device.allocateMemory(ai);
        }

        device.bindBufferMemory(slot.buffer, slot.memory, 0);
        slot.address = device.getBufferAddress(vk::BufferDeviceAddressInfo { slot.buffer });
        slot.mapped_ptr = device.mapMemory(slot.memory, 0, VK_WHOLE_SIZE);
        slot.allocated_bytes = byte_size;
        slot.slow_to_read = !(phys.getMemoryProperties().memoryTypes[ai.memoryTypeIndex].propertyFlags & vk::MemoryPropertyFlagBits::eHostCached);
    }

    [[nodiscard]] vk::DescriptorType element_type_to_vk(GpuBufferBinding::ElementType et)
    {
        switch (et) {
        case GpuBufferBinding::ElementType::IMAGE_STORAGE:
            return vk::DescriptorType::eStorageImage;
        case GpuBufferBinding::ElementType::IMAGE_SAMPLED:
            return vk::DescriptorType::eCombinedImageSampler;
        default:
            return vk::DescriptorType::eStorageBuffer;
        }
    }

    void set_push_write(GpuResourceManagerImpl& impl, const Portal::Graphics::PushDescriptorWrite& write)
    {
        const auto it = std::ranges::find(impl.push_writes, write.binding, &Portal::Graphics::PushDescriptorWrite::binding);
        if (it != impl.push_writes.end()) {
            *it = write;
        } else {
            impl.push_writes.push_back(write);
        }
    }

    [[nodiscard]] size_t allocated_set_index(const GpuResourceManagerImpl& impl, uint32_t set)
    {
        return impl.push_set_zero ? set - 1U : set;
    }

    constexpr size_t k_update_chunk_bytes = 65536;

    /**
     * @brief Order a transfer write to buffer after earlier shader access, and
     *        later shader access after it.
     */
    void record_transfer_barriers(Portal::Graphics::CommandBufferID cmd_id, vk::Buffer buffer, bool before)
    {
        auto& relay = Portal::Graphics::get_command_relay();
        if (before) {
            relay.buffer_barrier(cmd_id, buffer,
                vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eTransferWrite,
                vk::AccessFlagBits2::eTransferWrite,
                vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eDrawIndirect | vk::PipelineStageFlagBits2::eTransfer,
                vk::PipelineStageFlagBits2::eTransfer);
        } else {
            relay.buffer_barrier(cmd_id, buffer,
                vk::AccessFlagBits2::eTransferWrite,
                vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eIndirectCommandRead,
                vk::PipelineStageFlagBits2::eTransfer,
                vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eDrawIndirect);
        }
    }

    /**
     * @brief Write bytes into a slot from the host, or record the write when a
     *        recording is attached.
     *
     * A recorded write runs in order with the recorded dispatches, so it never
     * lands in memory a recorded or earlier submitted dispatch still reads. The
     * byte count is rounded up to four, which allocate_slot leaves room for.
     */
    void write_slot(const RecordingTarget& target, const VulkanBufferSlot& slot, const void* data, size_t byte_size, size_t byte_offset = 0)
    {
        if (byte_size == 0)
            return;

        if (!target) {
            std::memcpy(static_cast<std::byte*>(slot.mapped_ptr) + byte_offset, data, byte_size);
            return;
        }

        const size_t padded = std::min((byte_size + 3U) & ~size_t { 3U }, slot.allocated_bytes - byte_offset);
        std::vector<uint8_t> staged(padded, 0);
        std::memcpy(staged.data(), data, std::min(byte_size, padded));

        auto& relay = Portal::Graphics::get_command_relay();
        const auto cmd_id = target.command();
        auto cmd = relay.get_command_buffer(cmd_id);

        record_transfer_barriers(cmd_id, slot.buffer, true);
        for (size_t offset = 0; offset < padded; offset += k_update_chunk_bytes) {
            const size_t chunk = std::min(k_update_chunk_bytes, padded - offset);
            cmd.updateBuffer(slot.buffer, byte_offset + offset, chunk, staged.data() + offset);
        }
        record_transfer_barriers(cmd_id, slot.buffer, false);
    }

    /**
     * @brief Fill a whole slot with one 32-bit value, from the host or recorded.
     */
    void fill_slot(const RecordingTarget& target, const VulkanBufferSlot& slot, uint32_t value)
    {
        if (!slot.buffer)
            return;

        if (!target) {
            auto* words = static_cast<uint32_t*>(slot.mapped_ptr);
            std::fill_n(words, slot.allocated_bytes / sizeof(uint32_t), value);
            return;
        }

        const auto cmd_id = target.command();
        auto cmd = Portal::Graphics::get_command_relay().get_command_buffer(cmd_id);
        record_transfer_barriers(cmd_id, slot.buffer, true);
        cmd.fillBuffer(slot.buffer, 0, VK_WHOLE_SIZE, value);
        record_transfer_barriers(cmd_id, slot.buffer, false);
    }

    /** Most bytes read straight from memory the host reads slowly. A copy costs a submission. */
    constexpr size_t k_direct_read_bytes = 1024;

    [[nodiscard]] bool reads_by_copy(const VulkanBufferSlot& slot, size_t byte_size)
    {
        return slot.slow_to_read && byte_size > k_direct_read_bytes;
    }

    /** @brief Record the copy of part of one slot to the start of another, after every earlier write to it. */
    void record_copy(Portal::Graphics::CommandBufferID cmd_id, const VulkanBufferSlot& from, size_t byte_offset, const VulkanBufferSlot& to, size_t byte_size)
    {
        auto& relay = Portal::Graphics::get_command_relay();
        relay.buffer_barrier(cmd_id, from.buffer,
            vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eTransferWrite, vk::AccessFlagBits2::eTransferRead,
            vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eTransfer, vk::PipelineStageFlagBits2::eTransfer);
        relay.get_command_buffer(cmd_id).copyBuffer(from.buffer, to.buffer, vk::BufferCopy { byte_offset, 0, byte_size });
    }

    /**
     * @brief Read bytes from a slot once every recorded write to it has run.
     *
     * With a recording, it is submitted and waited for first. Memory the host
     * reads slowly is copied to cached memory on the device, except for a few
     * bytes, or where another queue has the buffer.
     *
     * @param compute_isolated Which queue the slot belongs to.
     */
    void read_slot(GpuDispatchRecorder* recording, const VulkanBufferSlot& slot, bool compute_isolated, bool copies, void* dest, size_t byte_size, size_t byte_offset = 0)
    {
        if (recording)
            recording->wait();
        if (!copies || !reads_by_copy(slot, byte_size)) {
            std::memcpy(dest, static_cast<const std::byte*>(slot.mapped_ptr) + byte_offset, byte_size);
            return;
        }

        auto& relay = Portal::Graphics::get_command_relay();
        VulkanBufferSlot cached;
        allocate_slot(relay.get_device(), relay.get_physical_device(), cached, byte_size, {});
        const auto cmd_id = relay.begin_compute_commands(compute_isolated);
        record_copy(cmd_id, slot, byte_offset, cached, byte_size);
        GpuDispatchRecorder::record_closing_barrier(cmd_id);
        relay.set_host_consumed(cmd_id);
        relay.submit_and_wait(cmd_id);
        std::memcpy(dest, cached.mapped_ptr, byte_size);
        free_slot(relay.get_device(), cached);
    }

} // anonymous namespace

struct SharedAllocation {
    VulkanBufferSlot slot;
    std::shared_ptr<GpuDispatchRecorder> recording;
    bool compute_isolated { true };
    /** Another queue owns the buffer until its owner asks for it again, so no copy is made here. */
    std::atomic<bool> handed_over { false };

    SharedAllocation() = default;
    SharedAllocation(const SharedAllocation&) = delete;
    SharedAllocation& operator=(const SharedAllocation&) = delete;

    ~SharedAllocation()
    {
        if (!slot.buffer && !slot.memory)
            return;

        auto& relay = Portal::Graphics::get_command_relay();
        if (!relay.is_initialized())
            return;

        release_after_use({ .recording = recording.get() }, [device = relay.get_device(), retired = slot]() mutable {
            free_slot(device, retired);
        });
    }
};

struct SharedOwnerToken { };

/** One piece of cached memory that reading a shared buffer leaves for the next time. */
struct SpareMemory {
    std::atomic<VulkanBufferSlot*> kept { nullptr };

    SpareMemory() = default;
    SpareMemory(const SpareMemory&) = delete;
    SpareMemory& operator=(const SpareMemory&) = delete;

    ~SpareMemory() { drop(kept.exchange(nullptr, std::memory_order_acq_rel)); }

    static void drop(VulkanBufferSlot* slot)
    {
        const std::unique_ptr<VulkanBufferSlot> held(slot);
        if (auto& relay = Portal::Graphics::get_command_relay(); held && relay.is_initialized())
            free_slot(relay.get_device(), *held);
    }

    [[nodiscard]] std::unique_ptr<VulkanBufferSlot> take(size_t byte_size)
    {
        std::unique_ptr<VulkanBufferSlot> slot(kept.exchange(nullptr, std::memory_order_acq_rel));
        if (slot && slot->allocated_bytes >= byte_size)
            return slot;
        drop(slot.release());
        auto& relay = Portal::Graphics::get_command_relay();
        auto made = std::make_unique<VulkanBufferSlot>();
        allocate_slot(relay.get_device(), relay.get_physical_device(), *made, byte_size, {});
        return made;
    }

    void give_back(std::unique_ptr<VulkanBufferSlot> slot) { drop(kept.exchange(slot.release(), std::memory_order_acq_rel)); }
};

struct SharedCell {
    std::shared_ptr<SharedAllocation> allocation;
    /** Memory that renewing set aside. It is taken again once nobody else holds it. */
    std::vector<std::shared_ptr<SharedAllocation>> aside;
    GpuBufferBinding::ElementType element_type { GpuBufferBinding::ElementType::FLOAT32 };
    /** The host wrote it when it was made, and nothing writes it again. */
    bool written_once { false };
    uint64_t generation { 0 };
    std::weak_ptr<SharedOwnerToken> owner;
    std::shared_ptr<GpuDispatchRecorder> recording;
    std::shared_ptr<SpareMemory> spare = std::make_shared<SpareMemory>();
};

struct HostCopy::State {
    std::shared_ptr<SharedAllocation> from;
    std::shared_ptr<SpareMemory> spare;
    std::unique_ptr<VulkanBufferSlot> to;
    size_t byte_offset {};
    size_t byte_size {};

    State() = default;
    State(const State&) = delete;
    State& operator=(const State&) = delete;
    ~State()
    {
        if (to)
            spare->give_back(std::move(to));
    }
};

namespace {

    std::optional<SharedBufferInfo> describe_cell(const SharedCell& cell)
    {
        if (!cell.allocation)
            return std::nullopt;
        const size_t width = Portal::Graphics::element_type_bytes(cell.element_type);
        const size_t bytes = cell.allocation->slot.allocated_bytes;
        return SharedBufferInfo {
            .element_type = cell.element_type,
            .element_count = width > 0 ? bytes / width : 0,
            .byte_size = bytes,
            .generation = cell.generation,
        };
    }

}

SharedSlot::SharedSlot(std::shared_ptr<SharedCell> cell)
    : m_cell(std::move(cell))
{
}

SharedSlot SharedSlot::holding(std::span<const std::byte> bytes, GpuBufferBinding::ElementType element_type)
{
    auto& relay = Portal::Graphics::get_command_relay();
    if (bytes.empty() || Portal::Graphics::element_type_bytes(element_type) == 0 || !relay.is_initialized()) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::BufferProcessing,
            "SharedSlot::holding needs a device, values, and an element type that has a size");
        return {};
    }

    auto allocation = std::make_shared<SharedAllocation>();
    allocate_slot(relay.get_device(), relay.get_physical_device(), allocation->slot, bytes.size(), {},
        vk::BufferUsageFlagBits::eStorageBuffer, true, true);
    auto* values = static_cast<std::byte*>(allocation->slot.mapped_ptr);
    std::ranges::copy(bytes, values);
    std::fill(values + bytes.size(), values + allocation->slot.allocated_bytes, std::byte { 0 });

    auto cell = std::make_shared<SharedCell>();
    cell->allocation = std::move(allocation);
    cell->element_type = element_type;
    cell->written_once = true;
    cell->generation = 1;
    return SharedSlot { std::move(cell) };
}

bool SharedSlot::is_written_once() const noexcept
{
    return m_cell && m_cell->written_once;
}

SharedSlot::operator bool() const noexcept
{
    return m_cell && m_cell->allocation;
}

std::optional<SharedBufferInfo> SharedSlot::info() const
{
    return m_cell ? describe_cell(*m_cell) : std::nullopt;
}

uint64_t SharedSlot::address() const
{
    return *this ? m_cell->allocation->slot.address : 0U;
}

Portal::Graphics::GpuBufferHandle SharedSlot::handle() const
{
    if (!*this)
        return {};
    const auto& slot = m_cell->allocation->slot;
    return { .buffer = slot.buffer, .mapped_ptr = slot.mapped_ptr, .size_bytes = slot.allocated_bytes };
}

std::shared_ptr<const void> SharedSlot::hold() const
{
    if (!*this)
        return nullptr;
    return m_cell->allocation;
}

std::function<bool(std::span<std::byte>)> SharedSlot::reader(size_t byte_offset) const
{
    if (!*this)
        return {};
    return [allocation = m_cell->allocation, recording = m_cell->recording, byte_offset](std::span<std::byte> destination) {
        if (byte_offset > allocation->slot.allocated_bytes || destination.size() > allocation->slot.allocated_bytes - byte_offset)
            return false;
        read_slot(recording.get(), allocation->slot, allocation->compute_isolated, !allocation->handed_over.load(std::memory_order_acquire), destination.data(), destination.size(), byte_offset);
        return true;
    };
}

std::function<bool(std::span<std::byte>)> SharedSlot::reader(size_t byte_offset, std::shared_ptr<Kakshya::DeviceWork> after) const
{
    if (!after)
        return reader(byte_offset);
    if (!*this)
        return {};
    return [allocation = m_cell->allocation, after = std::move(after), byte_offset](std::span<std::byte> destination) {
        if (byte_offset > allocation->slot.allocated_bytes || destination.size() > allocation->slot.allocated_bytes - byte_offset)
            return false;
        if (!after->wait())
            return false;
        read_slot(nullptr, allocation->slot, allocation->compute_isolated, !allocation->handed_over.load(std::memory_order_acquire), destination.data(), destination.size(), byte_offset);
        return true;
    };
}

HostCopy::HostCopy(const SharedSlot& slot, size_t byte_offset, size_t byte_size)
    : m_state(std::make_shared<State>())
{
    if (!slot || byte_offset > slot.m_cell->allocation->slot.allocated_bytes || byte_size > slot.m_cell->allocation->slot.allocated_bytes - byte_offset) {
        error<std::invalid_argument>(
            Journal::Component::Yantra,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "HostCopy: there is no buffer that holds {} bytes from byte {} on", byte_size, byte_offset);
    }
    m_state->from = slot.m_cell->allocation;
    m_state->spare = slot.m_cell->spare;
    m_state->byte_offset = byte_offset;
    m_state->byte_size = byte_size;
}

bool HostCopy::is_needed() const
{
    return reads_by_copy(m_state->from->slot, m_state->byte_size) && !m_state->from->handed_over.load(std::memory_order_acquire);
}

void HostCopy::record(GpuDispatchRecorder::Piece& piece)
{
    m_state->to = m_state->spare->take(m_state->byte_size);
    record_copy(piece.command(), m_state->from->slot, m_state->byte_offset, *m_state->to, m_state->byte_size);
    piece.release_after([held = m_state] { });
}

bool HostCopy::read(std::span<std::byte> destination) const
{
    if (destination.size() > m_state->byte_size)
        return false;
    const auto* values = m_state->to ? static_cast<const std::byte*>(m_state->to->mapped_ptr)
                                     : static_cast<const std::byte*>(m_state->from->slot.mapped_ptr) + m_state->byte_offset;
    std::memcpy(destination.data(), values, destination.size());
    return true;
}

struct GpuResourceManager::SharedBuffers {
    std::map<std::pair<uint32_t, size_t>, std::shared_ptr<SharedCell>> cells;
};

//==============================================================================
// Lifecycle
//==============================================================================

GpuResourceManager::GpuResourceManager(bool compute_isolated)
    : m_compute_isolated(compute_isolated)
    , m_shared(std::make_unique<SharedBuffers>())
    , m_owner(std::make_shared<SharedOwnerToken>())
{
}

GpuResourceManager::~GpuResourceManager()
{
    cleanup();
}

GpuResourceManager::PipelineUnit& GpuResourceManager::unit_for(const std::string& key)
{
    auto it = m_units.find(key);
    if (it == m_units.end()) {
        error<std::runtime_error>(
            Journal::Component::Yantra,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "GpuResourceManager: no unit for key '{}' — call initialise() first", key);
    }
    return *it->second;
}

const GpuResourceManager::PipelineUnit* GpuResourceManager::find_unit(const std::string& key) const
{
    auto it = m_units.find(key);
    return it == m_units.end() ? nullptr : it->second.get();
}

bool GpuResourceManager::is_ready(const std::string& key) const
{
    const auto* unit = find_unit(key);
    return unit && unit->ready;
}

bool GpuResourceManager::initialise(const std::string& key,
    const GpuComputeConfig& config,
    const std::vector<GpuBufferBinding>& bindings)
{
    if (const auto* existing = find_unit(key); existing && existing->ready)
        return true;

    if (m_compute_isolated && std::ranges::any_of(bindings, [](const GpuBufferBinding& binding) {
            return binding.element_type == GpuBufferBinding::ElementType::IMAGE_STORAGE
                || binding.element_type == GpuBufferBinding::ElementType::IMAGE_SAMPLED;
        })) {
        error<std::invalid_argument>(
            Journal::Component::Yantra,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "GpuResourceManager: image bindings require compute_isolated=false until image transitions support the compute queue");
    }

    auto& foundry = Portal::Graphics::get_shader_foundry();
    auto& compute_press = Portal::Graphics::get_compute_press();

    auto unit = std::make_unique<PipelineUnit>();

    if (config.shader_id != Portal::Graphics::INVALID_SHADER) {
        unit->shader_id = config.shader_id;
        foundry.retain_shader(config.shader_id);
    } else {
        unit->shader_id = foundry.load_shader(config.shader_path, Portal::Graphics::ShaderStage::COMPUTE, config.entry_point);
    }

    if (unit->shader_id == Portal::Graphics::INVALID_SHADER) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::BufferProcessing,
            "GpuResourceManager: failed to load shader '{}' for key '{}'",
            config.shader_path.empty() ? "<generated>" : config.shader_path, key);
        return false;
    }

    unit->active_bindings.clear();
    for (const auto& used : foundry.get_active_descriptor_bindings(unit->shader_id)) {
        unit->active_bindings.emplace_back(used.set, used.binding);
        unit->reflected_types.push_back({ { used.set, used.binding }, used.type });
    }

    std::vector<GpuBufferBinding> held;
    held.reserve(bindings.size());
    for (const auto& b : bindings) {
        if (b.set == 0U || std::ranges::find(unit->active_bindings, std::pair { b.set, b.binding }) != unit->active_bindings.end())
            held.push_back(b);
    }

    std::map<uint32_t, std::vector<Portal::Graphics::DescriptorBindingInfo>> by_set;
    for (const auto& b : held) {
        const auto et = b.element_type;
        const bool is_image = et == GpuBufferBinding::ElementType::IMAGE_STORAGE
            || et == GpuBufferBinding::ElementType::IMAGE_SAMPLED;
        if (is_image) {
            auto type = element_type_to_vk(et);
            const auto reflected = std::ranges::find(unit->reflected_types, std::pair { b.set, b.binding },
                &std::pair<std::pair<uint32_t, uint32_t>, vk::DescriptorType>::first);
            if (reflected != unit->reflected_types.end()
                && (reflected->second == vk::DescriptorType::eStorageImage
                    || reflected->second == vk::DescriptorType::eCombinedImageSampler)) {
                type = reflected->second;
            }
            by_set[b.set].push_back({
                .set = b.set,
                .binding = b.binding,
                .type = type,
            });
        }
    }

    for (const auto& b : held) {
        const auto et = b.element_type;
        const bool is_image = et == GpuBufferBinding::ElementType::IMAGE_STORAGE
            || et == GpuBufferBinding::ElementType::IMAGE_SAMPLED;
        if (!is_image) {
            by_set[b.set].push_back({
                .set = b.set,
                .binding = b.binding,
                .type = vk::DescriptorType::eStorageBuffer,
            });
        }
    }

    std::vector<std::vector<Portal::Graphics::DescriptorBindingInfo>> descriptor_sets;
    if (!by_set.empty()) {
        descriptor_sets.resize(static_cast<size_t>(by_set.rbegin()->first) + 1U);
        for (auto& [set_idx, set_bindings] : by_set)
            descriptor_sets[set_idx] = std::move(set_bindings);
    }

    const bool push_set_zero = !descriptor_sets.empty();

    unit->pipeline_id = compute_press.create_pipeline(
        unit->shader_id, descriptor_sets, config.push_constant_size,
        push_set_zero ? std::optional<size_t> { 0 } : std::nullopt);

    if (unit->pipeline_id == Portal::Graphics::INVALID_COMPUTE_PIPELINE) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::BufferProcessing,
            "GpuResourceManager: failed to create pipeline for key '{}'", key);
        foundry.destroy_shader(unit->shader_id);
        return false;
    }

    unit->descriptor_set_ids = compute_press.allocate_pipeline_descriptors(unit->pipeline_id);
    const size_t allocated_sets = descriptor_sets.size() - (push_set_zero ? 1U : 0U);
    if (unit->descriptor_set_ids.size() != allocated_sets) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::BufferProcessing,
            "GpuResourceManager: failed to allocate descriptor sets for key '{}'", key);
        compute_press.destroy_pipeline(unit->pipeline_id);
        foundry.destroy_shader(unit->shader_id);
        return false;
    }

    unit->impl = std::make_unique<GpuResourceManagerImpl>();
    unit->impl->push_set_zero = push_set_zero;
    size_t max_binding = 0;
    for (const auto& b : held)
        max_binding = std::max(max_binding, static_cast<size_t>(b.binding));
    const size_t capacity = held.empty() ? 0 : max_binding + 1;
    unit->impl->buffers.resize(capacity);
    unit->buffer_slots.resize(capacity);
    unit->image_slots.resize(capacity);
    unit->ready = true;

    m_units[key] = std::move(unit);
    return true;
}

void GpuResourceManager::release(const std::string& key)
{
    auto it = m_units.find(key);
    if (it == m_units.end())
        return;

    auto& unit = *it->second;
    if (!unit.ready) {
        m_units.erase(it);
        return;
    }

    auto& foundry = Portal::Graphics::get_shader_foundry();
    auto& compute_press = Portal::Graphics::get_compute_press();

    if (unit.impl) {
        for (auto& slot : unit.impl->buffers)
            retire_slot(slot, { .recording = m_recording.get(), .piece = m_piece.get() });
    }
    unit.impl.reset();
    unit.buffer_slots.clear();
    unit.image_slots.clear();

    if (unit.pipeline_id != Portal::Graphics::INVALID_COMPUTE_PIPELINE) {
        release_after_use({ .recording = m_recording.get(), .piece = m_piece.get() }, [&compute_press, pipeline_id = unit.pipeline_id] {
            compute_press.destroy_pipeline(pipeline_id);
        });
    }

    if (unit.shader_id != Portal::Graphics::INVALID_SHADER)
        foundry.destroy_shader(unit.shader_id);

    m_units.erase(it);
}

void GpuResourceManager::cleanup()
{
    if (m_units.empty() && m_shared->cells.empty())
        return;

    auto& foundry = Portal::Graphics::get_shader_foundry();
    auto& relay = Portal::Graphics::get_command_relay();
    if (!foundry.is_initialized()) {
        m_units.clear();
        m_shared->cells.clear();
        return;
    }

    auto& compute_press = Portal::Graphics::get_compute_press();
    const auto device = relay.get_device();

    if (m_recording)
        m_recording->wait();
    relay.wait_submitted();

    for (auto& [key, unit] : m_units) {
        if (!unit->ready)
            continue;
        if (unit->impl) {
            for (auto& slot : unit->impl->buffers)
                free_slot(device, slot);
        }
        if (unit->pipeline_id != Portal::Graphics::INVALID_COMPUTE_PIPELINE)
            compute_press.destroy_pipeline(unit->pipeline_id);
        if (unit->shader_id != Portal::Graphics::INVALID_SHADER)
            foundry.destroy_shader(unit->shader_id);
    }
    m_units.clear();

    for (auto& [index, cell] : m_shared->cells) {
        if (cell.use_count() == 1 && cell->allocation && cell->allocation.use_count() == 1)
            free_slot(device, cell->allocation->slot);
    }
    m_shared->cells.clear();
}

//==============================================================================
// Buffer operations
//==============================================================================

void GpuResourceManager::ensure_buffer(const std::string& key, size_t index,
    size_t required_bytes, Portal::Graphics::BufferUsageHint usage_hint)
{
    auto& unit = unit_for(key);
    auto& vk_slot = unit.impl->buffers[index];
    if (vk_slot.allocated_bytes >= required_bytes) {
        return;
    }

    auto& relay = Portal::Graphics::get_command_relay();
    allocate_slot(relay.get_device(), relay.get_physical_device(),
        vk_slot, required_bytes, { .recording = m_recording.get(), .piece = m_piece.get() }, Portal::Graphics::to_buffer_usage_flags(usage_hint));

    unit.buffer_slots[index].allocated_bytes = required_bytes;
}

void GpuResourceManager::upload(const std::string& key, size_t index, const float* data, size_t byte_size)
{
    write_slot({ .recording = m_recording.get(), .piece = m_piece.get() }, unit_for(key).impl->buffers[index], data, byte_size);
}

void GpuResourceManager::upload_raw(const std::string& key, size_t index, const uint8_t* data, size_t byte_size)
{
    write_slot({ .recording = m_recording.get(), .piece = m_piece.get() }, unit_for(key).impl->buffers[index], data, byte_size);
}

void GpuResourceManager::download(const std::string& key, size_t index, float* dest, size_t byte_size)
{
    read_slot(m_recording.get(), unit_for(key).impl->buffers[index], m_compute_isolated, true, dest, byte_size);
}

void GpuResourceManager::bind_descriptors_batch(const std::string& key, const std::vector<GpuBufferBinding>& bindings)
{
    auto& unit = unit_for(key);
    auto& impl = *unit.impl;
    auto& foundry = Portal::Graphics::get_shader_foundry();
    auto& relay = Portal::Graphics::get_command_relay();

    std::vector<Portal::Graphics::DescriptorBufferWrite> writes;
    writes.reserve(bindings.size());
    bool rewrites_bound_set = false;

    for (const auto& b : bindings) {
        const auto et = b.element_type;
        if (et == GpuBufferBinding::ElementType::IMAGE_STORAGE
            || et == GpuBufferBinding::ElementType::IMAGE_SAMPLED) {
            continue;
        }

        if (!holds_binding(key, b.set, b.binding))
            continue;

        const auto shared = shared_allocation(b.set, static_cast<size_t>(b.binding));
        vk::Buffer buffer;
        size_t allocated_bytes = 0;
        if (shared) {
            buffer = shared->slot.buffer;
            allocated_bytes = shared->slot.allocated_bytes;
            if (const RecordingTarget target { .recording = m_recording.get(), .piece = m_piece.get() };
                target && shared_slot(b.set, b.binding).is_written_once()) {
                release_after_use(target, [held = shared] { });
            }
        } else {
            if (static_cast<size_t>(b.binding) >= impl.buffers.size()) {
                continue;
            }
            const auto& vk_slot = impl.buffers[b.binding];
            buffer = vk_slot.buffer;
            allocated_bytes = vk_slot.allocated_bytes;
        }

        if (!buffer)
            continue;

        if (impl.push_set_zero && b.set == 0) {
            set_push_write(impl, {
                                     .binding = b.binding,
                                     .type = vk::DescriptorType::eStorageBuffer,
                                     .buffer = vk::DescriptorBufferInfo { buffer, 0, allocated_bytes },
                                 });
            continue;
        }

        auto& last = impl.written[{ b.set, b.binding }];
        if (last.first == buffer && last.second == allocated_bytes)
            continue;
        rewrites_bound_set = rewrites_bound_set || last.first;
        last = { buffer, allocated_bytes };

        writes.push_back({
            .descriptor_set_id = unit.descriptor_set_ids[allocated_set_index(impl, b.set)],
            .binding = b.binding,
            .type = vk::DescriptorType::eStorageBuffer,
            .buffer = buffer,
            .offset = 0,
            .size = allocated_bytes,
        });
    }

    if (writes.empty())
        return;

    if (rewrites_bound_set) {
        if (m_recording)
            m_recording->wait();
        relay.wait_submitted();
    }
    foundry.update_descriptor_buffers(writes);
}

const std::vector<Portal::Graphics::PushDescriptorWrite>& GpuResourceManager::push_writes(const std::string& key)
{
    return unit_for(key).impl->push_writes;
}

size_t GpuResourceManager::buffer_allocated_bytes(const std::string& key, size_t index) const
{
    return find_unit(key)->buffer_slots[index].allocated_bytes;
}

void GpuResourceManager::ensure_shared_buffer(uint32_t set, size_t binding_index, size_t element_count,
    GpuBufferBinding::ElementType element_type,
    Portal::Graphics::BufferUsageHint usage_hint)
{
    const size_t width = Portal::Graphics::element_type_bytes(element_type);
    if (width == 0) {
        error<std::runtime_error>(
            Journal::Component::Yantra,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "GpuResourceManager: ensure_shared_buffer requires a sized element_type");
    }

    auto& entry = m_shared->cells[{ set, binding_index }];
    if (!entry) {
        entry = std::make_shared<SharedCell>();
        entry->owner = m_owner;
    }
    auto& cell = *entry;
    const size_t required_bytes = element_count * width;
    const size_t held_bytes = cell.allocation ? cell.allocation->slot.allocated_bytes : 0;

    if (cell.owner.lock() != m_owner) {
        if (held_bytes < required_bytes) {
            error<std::invalid_argument>(
                Journal::Component::Yantra,
                Journal::Context::BufferProcessing,
                std::source_location::current(),
                "GpuResourceManager: the shared buffer at ({}, {}) is imported and holds {} bytes, {} are required; only its owner can grow it",
                set, binding_index, held_bytes, required_bytes);
        }
        return;
    }

    cell.element_type = element_type;
    cell.recording = m_recording;
    if (held_bytes >= required_bytes) {
        if (cell.allocation)
            cell.allocation->handed_over.store(false, std::memory_order_release);
        return;
    }

    auto& relay = Portal::Graphics::get_command_relay();
    const bool gpu_resident = usage_hint == Portal::Graphics::BufferUsageHint::DEVICE
        || usage_hint == Portal::Graphics::BufferUsageHint::COMPUTE;
    auto next = std::make_shared<SharedAllocation>();
    next->recording = m_recording;
    next->compute_isolated = m_compute_isolated;
    allocate_slot(relay.get_device(), relay.get_physical_device(),
        next->slot, required_bytes, { .recording = m_recording.get(), .piece = m_piece.get() }, Portal::Graphics::to_buffer_usage_flags(usage_hint), gpu_resident);
    cell.allocation = std::move(next);
    ++cell.generation;
}

void GpuResourceManager::renew_shared_buffer(uint32_t set, size_t binding_index, size_t element_count,
    GpuBufferBinding::ElementType element_type,
    Portal::Graphics::BufferUsageHint usage_hint)
{
    constexpr std::ptrdiff_t k_kept_free = 2;

    const auto it = m_shared->cells.find({ set, binding_index });
    if (it != m_shared->cells.end() && it->second->allocation && it->second->owner.lock() == m_owner) {
        auto& cell = *it->second;
        const size_t required_bytes = element_count * Portal::Graphics::element_type_bytes(element_type);
        const auto held = [](const std::shared_ptr<SharedAllocation>& memory) { return memory.use_count() > 1; };
        const auto fits = [required_bytes](const std::shared_ptr<SharedAllocation>& memory) { return memory->slot.allocated_bytes >= required_bytes; };

        std::ptrdiff_t free_kept = 0;
        std::erase_if(cell.aside, [&](const auto& memory) { return !held(memory) && (!fits(memory) || ++free_kept > k_kept_free); });

        const auto next = std::ranges::find_if(cell.aside, [&](const auto& memory) { return !held(memory) && fits(memory); });
        if (next != cell.aside.end()) {
            std::atomic_thread_fence(std::memory_order_acquire);
            std::swap(*next, cell.allocation);
            ++cell.generation;
        } else {
            cell.aside.push_back(std::exchange(cell.allocation, nullptr));
        }
    }
    ensure_shared_buffer(set, binding_index, element_count, element_type, usage_hint);
}

std::shared_ptr<SharedAllocation> GpuResourceManager::shared_allocation(uint32_t set, size_t binding_index) const
{
    const auto it = m_shared->cells.find({ set, binding_index });
    if (it == m_shared->cells.end())
        return nullptr;
    return it->second->allocation;
}

std::shared_ptr<SharedAllocation> GpuResourceManager::require_shared_allocation(uint32_t set, size_t binding_index) const
{
    auto allocation = shared_allocation(set, binding_index);
    if (!allocation) {
        error<std::out_of_range>(
            Journal::Component::Yantra,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "GpuResourceManager: no shared buffer at ({}, {})", set, binding_index);
    }
    return allocation;
}

std::optional<SharedBufferInfo> GpuResourceManager::shared_buffer_info(uint32_t set, size_t binding_index) const
{
    return shared_slot(set, binding_index).info();
}

SharedSlot GpuResourceManager::shared_slot(uint32_t set, size_t binding_index) const
{
    const auto it = m_shared->cells.find({ set, binding_index });
    return it == m_shared->cells.end() ? SharedSlot {} : SharedSlot { it->second };
}

void GpuResourceManager::import_shared(uint32_t set, size_t binding_index, const GpuResourceManager& source,
    uint32_t source_set, size_t source_binding_index, GpuBufferBinding::ElementType element_type)
{
    const auto slot = source.shared_slot(source_set, source_binding_index);
    if (!slot) {
        error<std::invalid_argument>(
            Journal::Component::Yantra,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "GpuResourceManager: cannot import ({}, {}) as ({}, {}): the source holds no shared buffer there",
            source_set, source_binding_index, set, binding_index);
    }
    import_shared(set, binding_index, slot, element_type);
}

void GpuResourceManager::import_shared(uint32_t set, size_t binding_index, const SharedSlot& source,
    GpuBufferBinding::ElementType element_type)
{
    const auto fail = [&](std::string_view reason) {
        error<std::invalid_argument>(
            Journal::Component::Yantra,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "GpuResourceManager: cannot import a shared buffer as ({}, {}): {}",
            set, binding_index, reason);
    };

    if (!source) {
        fail("the slot holds no shared buffer");
    }
    const auto& cell = source.m_cell;
    if (!cell->written_once && (!m_recording || m_recording != cell->recording)) {
        fail("both managers must append to the same recording");
    }
    if (Portal::Graphics::element_type_bytes(element_type) != Portal::Graphics::element_type_bytes(cell->element_type)) {
        fail("the element widths differ");
    }

    auto& entry = m_shared->cells[{ set, binding_index }];
    if (entry && entry != cell && !entry->written_once) {
        fail("the binding already holds a different buffer");
    }
    entry = cell;
}

Portal::Graphics::GpuBufferHandle GpuResourceManager::shared_buffer_handle(uint32_t set, size_t binding_index) const
{
    return shared_slot(set, binding_index).handle();
}

uint64_t GpuResourceManager::shared_buffer_address(uint32_t set, size_t binding_index) const
{
    const auto allocation = shared_allocation(set, binding_index);
    return allocation ? allocation->slot.address : 0U;
}

std::shared_ptr<const void> GpuResourceManager::shared_hold(uint32_t set, size_t binding_index) const
{
    return shared_allocation(set, binding_index);
}

void GpuResourceManager::download_shared(uint32_t set, size_t binding_index, void* dest, size_t byte_size)
{
    const auto allocation = require_shared_allocation(set, binding_index);
    read_slot(m_recording.get(), allocation->slot, allocation->compute_isolated, !allocation->handed_over.load(std::memory_order_acquire), dest, byte_size);
}

void GpuResourceManager::upload_shared_raw(uint32_t set, size_t binding_index, const uint8_t* data, size_t byte_size)
{
    write_slot({ .recording = m_recording.get(), .piece = m_piece.get() }, require_shared_allocation(set, binding_index)->slot, data, byte_size);
}

void GpuResourceManager::upload_shared_part(uint32_t set, size_t binding_index, size_t byte_offset, std::span<const std::byte> bytes)
{
    const auto& slot = require_shared_allocation(set, binding_index)->slot;
    if (byte_offset % 4 != 0) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::BufferProcessing, std::source_location::current(),
            "GpuResourceManager: an upload into ({}, {}) starts at byte {}, which is not a multiple of four", set, binding_index, byte_offset);
    }
    if (byte_offset > slot.allocated_bytes || bytes.size() > slot.allocated_bytes - byte_offset) {
        error<std::out_of_range>(Journal::Component::Yantra, Journal::Context::BufferProcessing, std::source_location::current(),
            "GpuResourceManager: {} bytes from byte {} on do not fit the {} bytes of the shared buffer at ({}, {})",
            bytes.size(), byte_offset, slot.allocated_bytes, set, binding_index);
    }
    write_slot({ .recording = m_recording.get(), .piece = m_piece.get() }, slot, bytes.data(), bytes.size(), byte_offset);
}

void GpuResourceManager::fill_shared(uint32_t set, size_t binding_index, uint32_t value)
{
    fill_slot({ .recording = m_recording.get(), .piece = m_piece.get() }, require_shared_allocation(set, binding_index)->slot, value);
}

void GpuResourceManager::hand_over_shared(uint32_t set, size_t binding_index, GpuDispatchRecorder& next)
{
    if (!m_recording) {
        error<std::logic_error>(
            Journal::Component::Yantra,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "GpuResourceManager: a buffer is handed over from a recording, and none is set");
    }

    const auto allocation = require_shared_allocation(set, binding_index);
    const vk::Buffer buffer = allocation->slot.buffer;
    auto& relay = Portal::Graphics::get_command_relay();
    const auto from = m_recording->command();
    const auto to = next.command();
    const uint32_t from_family = relay.queue_family(from);
    const uint32_t to_family = relay.queue_family(to);

    relay.buffer_barrier(from, buffer,
        vk::AccessFlagBits2::eShaderWrite, vk::AccessFlagBits2::eNone,
        vk::PipelineStageFlagBits2::eComputeShader, vk::PipelineStageFlagBits2::eNone,
        from_family, to_family);

    relay.wait_on(to, m_recording->submit(), vk::PipelineStageFlagBits2::eComputeShader);

    relay.buffer_barrier(to, buffer,
        vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eShaderRead,
        vk::PipelineStageFlagBits2::eComputeShader, vk::PipelineStageFlagBits2::eComputeShader,
        from_family, to_family);
    allocation->handed_over.store(from_family != to_family, std::memory_order_release);
}

void GpuResourceManager::set_recording(std::shared_ptr<GpuDispatchRecorder> recording)
{
    if (recording && recording->compute_isolated() != m_compute_isolated) {
        error<std::invalid_argument>(
            Journal::Component::Yantra,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "GpuResourceManager: recording and context must agree on compute isolation");
    }
    m_recording = std::move(recording);
    for (auto& [index, cell] : m_shared->cells) {
        if (cell && cell->owner.lock() == m_owner)
            cell->recording = m_recording;
    }
}

void GpuResourceManager::move_to_recording(std::shared_ptr<GpuDispatchRecorder> recording)
{
    set_recording(std::move(recording));
    for (auto& [index, cell] : m_shared->cells) {
        if (!cell || cell->owner.lock() != m_owner)
            continue;
        if (cell->allocation)
            cell->allocation->recording = m_recording;
        for (const auto& memory : cell->aside)
            memory->recording = m_recording;
    }
}

void GpuResourceManager::bind_images_batch(const std::string& key, const std::vector<ImageBind>& images)
{
    auto& unit = unit_for(key);
    auto& impl = *unit.impl;
    auto& foundry = Portal::Graphics::get_shader_foundry();

    std::vector<Portal::Graphics::DescriptorImageWrite> writes;
    writes.reserve(images.size());

    for (const auto& entry : images) {
        if (!holds_binding(key, entry.spec.set, entry.spec.binding))
            continue;

        if (entry.index >= unit.image_slots.size())
            unit.image_slots.resize(entry.index + 1);
        unit.image_slots[entry.index] = entry.image;

        const bool is_storage = entry.spec.element_type == GpuBufferBinding::ElementType::IMAGE_STORAGE;
        const auto type = is_storage ? vk::DescriptorType::eStorageImage : vk::DescriptorType::eCombinedImageSampler;
        const auto layout = is_storage ? vk::ImageLayout::eGeneral : vk::ImageLayout::eShaderReadOnlyOptimal;

        if (impl.push_set_zero && entry.spec.set == 0) {
            set_push_write(impl, {
                                     .binding = entry.spec.binding,
                                     .type = type,
                                     .image = vk::DescriptorImageInfo { entry.sampler, entry.image->get_image_view(), layout },
                                 });
            continue;
        }

        writes.push_back({
            .descriptor_set_id = unit.descriptor_set_ids[allocated_set_index(impl, entry.spec.set)],
            .binding = entry.spec.binding,
            .type = type,
            .image_view = entry.image->get_image_view(),
            .sampler = entry.sampler,
            .layout = layout,
        });
    }

    if (!writes.empty())
        foundry.update_descriptor_images(writes);
}

void GpuResourceManager::transition_image(
    const std::shared_ptr<Core::VKImage>& image,
    vk::ImageLayout new_layout)
{
    if (m_compute_isolated) {
        error<std::invalid_argument>(
            Journal::Component::Yantra,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "GpuResourceManager: image transitions require compute_isolated=false until they support the compute queue");
    }

    if (!m_recording) {
        Portal::Graphics::get_texture_manager().transition_layout(image, new_layout);
        return;
    }

    const auto old_layout = image->get_current_layout();
    if (old_layout == new_layout)
        return;

    auto& relay = Portal::Graphics::get_command_relay();
    const auto cmd_id = open_commands();
    const auto cmd = relay.get_command_buffer(cmd_id);
    relay.hold_image(cmd_id, image);

    vk::ImageMemoryBarrier2 barrier {};
    barrier.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands;
    barrier.srcAccessMask = vk::AccessFlagBits2::eMemoryWrite;
    barrier.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
    barrier.dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = vk::QueueFamilyIgnored;
    barrier.dstQueueFamilyIndex = vk::QueueFamilyIgnored;
    barrier.image = image->get_image();
    barrier.subresourceRange = vk::ImageSubresourceRange {
        image->get_aspect_flags(), 0, image->get_mip_levels(), 0, image->get_array_layers()
    };

    vk::DependencyInfo dependency {};
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    cmd.pipelineBarrier2(dependency);

    image->set_current_layout(new_layout);
}

//==============================================================================
// Dispatch
//==============================================================================

Portal::Graphics::CommandBufferID GpuResourceManager::open_commands()
{
    if (m_piece)
        return m_piece->command();
    return m_recording ? m_recording->command() : Portal::Graphics::get_command_relay().begin_compute_commands(m_compute_isolated);
}

void GpuResourceManager::record_unit(Portal::Graphics::CommandBufferID cmd_id, const PipelineUnit& unit,
    const std::array<uint32_t, 3>& groups,
    const uint8_t* push_constant_data,
    size_t push_constant_size,
    const Portal::Graphics::IndirectDispatch& indirect,
    bool more_beside)
{
    auto& relay = Portal::Graphics::get_command_relay();
    for (const auto& image : unit.image_slots) {
        relay.hold_image(cmd_id, image);
    }

    Portal::Graphics::ComputeStage stage {
        .pipeline_id = unit.pipeline_id,
        .descriptor_set_ids = unit.descriptor_set_ids,
        .groups = groups,
        .push_constant_data = push_constant_data
            ? std::vector<uint8_t>(push_constant_data, push_constant_data + push_constant_size)
            : std::vector<uint8_t> {},
        .push_writes = unit.impl ? unit.impl->push_writes : std::vector<Portal::Graphics::PushDescriptorWrite> {},
        .indirect = indirect,
    };
    Portal::Graphics::get_compute_press().record_sequence(cmd_id, { stage }, more_beside);
}

void GpuResourceManager::finish_commands(Portal::Graphics::CommandBufferID cmd_id)
{
    if (m_piece)
        return;
    if (m_recording) {
        m_recording->wait();
        return;
    }

    GpuDispatchRecorder::record_closing_barrier(cmd_id);
    Portal::Graphics::get_command_relay().submit_and_wait(cmd_id);
}

void GpuResourceManager::dispatch(const std::string& key,
    const std::array<uint32_t, 3>& groups,
    const uint8_t* push_constant_data,
    size_t push_constant_size)
{
    auto& unit = unit_for(key);
    const auto cmd_id = open_commands();
    record_unit(cmd_id, unit, groups, push_constant_data, push_constant_size);
    finish_commands(cmd_id);
}

bool GpuResourceManager::holds_binding(const std::string& key, uint32_t set, uint32_t binding) const
{
    const auto* unit = find_unit(key);
    if (!unit || !unit->ready || set == 0U)
        return true;
    return uses_binding(key, set, binding);
}

std::optional<vk::DescriptorType> GpuResourceManager::reflected_descriptor_type(
    const std::string& key, uint32_t set, uint32_t binding) const
{
    const auto* unit = find_unit(key);
    if (!unit)
        return std::nullopt;
    const auto found = std::ranges::find(unit->reflected_types, std::pair { set, binding },
        &std::pair<std::pair<uint32_t, uint32_t>, vk::DescriptorType>::first);
    if (found == unit->reflected_types.end())
        return std::nullopt;
    return found->second;
}

bool GpuResourceManager::uses_binding(const std::string& key, uint32_t set, uint32_t binding) const
{
    const auto* unit = find_unit(key);
    if (!unit)
        return false;
    return std::ranges::any_of(unit->active_bindings,
        [set, binding](const auto& used) { return used.first == set && used.second == binding; });
}

void GpuResourceManager::record_stage(const std::string& key,
    const std::array<uint32_t, 3>& groups,
    const std::vector<uint8_t>& push_constants,
    const Portal::Graphics::IndirectDispatch& indirect,
    bool more_beside)
{
    auto& unit = unit_for(key);
    const auto cmd_id = open_commands();
    record_unit(cmd_id, unit, groups,
        push_constants.empty() ? nullptr : push_constants.data(), push_constants.size(), indirect, more_beside);

    if (!m_recording)
        finish_commands(cmd_id);
}

void GpuResourceManager::dispatch_batched(const std::string& key,
    const std::array<uint32_t, 3>& groups,
    size_t push_constant_size,
    const ExecutionContext& ctx)
{
    const auto& params = safe_variant_get_or_throw<ChainedParams>(ctx.parameters,
        "GpuResourceManager: dispatch_batched requires ChainedParams");

    auto& unit = unit_for(key);

    const uint32_t workgroups_per_pass = groups[0] * groups[1] * groups[2];
    const uint32_t default_passes = std::max(1U, 65536U / std::max(1U, workgroups_per_pass));
    const uint32_t effective_passes_per_batch = params.passes_per_batch.value_or(default_passes);

    std::vector<uint8_t> pc_data(push_constant_size);
    for (uint32_t base = 0; base < params.pass_count; base += effective_passes_per_batch) {
        const uint32_t batch_end = std::min(base + effective_passes_per_batch, params.pass_count);
        const auto cmd_id = open_commands();

        for (uint32_t pass = base; pass < batch_end; ++pass) {
            params.pc_updater(pass, pc_data.data());
            record_unit(cmd_id, unit, groups, pc_data.data(), push_constant_size);
        }

        if (!m_recording)
            finish_commands(cmd_id);
    }
}

void GpuResourceManager::dispatch_batched_indirect(const std::string& key,
    uint32_t indirect_set, size_t indirect_binding,
    const std::array<uint32_t, 3>& groups,
    size_t push_constant_size,
    const ExecutionContext& ctx)
{
    const auto& params = safe_variant_get_or_throw<ChainedIndirectParams>(ctx.parameters,
        "GpuResourceManager: dispatch_batched_indirect requires ChainedIndirectParams");

    auto& unit = unit_for(key);

    const auto indirect_allocation = require_shared_allocation(indirect_set, indirect_binding);
    auto& indirect_slot = indirect_allocation->slot;
    const Portal::Graphics::IndirectDispatch indirect { .buffer = indirect_slot.buffer };
    const uint32_t init_cmd[3] = { groups[0], groups[1], groups[2] };
    write_slot({ .recording = m_recording.get(), .piece = m_piece.get() }, indirect_slot, init_cmd, sizeof(init_cmd));

    const uint32_t default_passes = std::max(1U, 65536U / std::max(1U, groups[0] * groups[1] * groups[2]));
    const uint32_t effective_passes_per_batch = params.passes_per_batch.value_or(default_passes);

    std::vector<uint8_t> pc_data(push_constant_size);
    for (uint32_t base = 0; base < params.pass_count; base += effective_passes_per_batch) {
        const uint32_t batch_end = std::min(base + effective_passes_per_batch, params.pass_count);
        const auto cmd_id = open_commands();

        for (uint32_t pass = base; pass < batch_end; ++pass) {
            params.pc_updater(pass, 1, pc_data.data());
            record_unit(cmd_id, unit, groups, pc_data.data(), push_constant_size, indirect);
        }

        if (!m_recording)
            finish_commands(cmd_id);
    }
}

Core::TimelinePoint GpuResourceManager::dispatch_async(const std::string& key,
    const std::array<uint32_t, 3>& groups,
    const uint8_t* push_constant_data,
    size_t push_constant_size)
{
    auto& unit = unit_for(key);
    const auto cmd_id = open_commands();
    record_unit(cmd_id, unit, groups, push_constant_data, push_constant_size);

    if (m_recording)
        return {};

    GpuDispatchRecorder::record_closing_barrier(cmd_id);
    return Portal::Graphics::get_command_relay().submit_async(cmd_id);
}

} // namespace MayaFlux::Yantra
