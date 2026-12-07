#include "VKDescriptorManager.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Transitive/Memory/FlatMap.hpp"
#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"
#include "MayaFlux/Transitive/Memory/SweepList.hpp"

namespace MayaFlux::Core {

// ============================================================================
// Lifecycle
// ============================================================================

struct VKDescriptorManager::Store {
    /** @brief Pools no allocation holds that still have room. */
    Memory::SweepList<vk::DescriptorPool> idle;
    /** @brief Every pool made, for reset and cleanup. */
    Memory::SnapshotCell<std::vector<vk::DescriptorPool>> pools;
    /** @brief Layouts by configuration hash. */
    Memory::SnapshotCell<Memory::FlatMap<size_t, vk::DescriptorSetLayout>> layouts;
    std::atomic<uint32_t> allocated { 0 };
    std::atomic<uint32_t> capacity { 0 };
};

VKDescriptorManager::VKDescriptorManager()
    : m_store(std::make_unique<Store>())
{
}

VKDescriptorManager::~VKDescriptorManager()
{
    if (holds_resources()) {
        MF_WARN(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "VKDescriptorManager destroyed without cleanup() - potential leak");
    }
}

VKDescriptorManager::VKDescriptorManager(VKDescriptorManager&& other) noexcept
    : m_device(std::exchange(other.m_device, nullptr))
    , m_pool_size(other.m_pool_size)
    , m_store(std::move(other.m_store))
{
}

VKDescriptorManager& VKDescriptorManager::operator=(VKDescriptorManager&& other) noexcept
{
    if (this != &other) {
        if (holds_resources()) {
            MF_WARN(Journal::Component::Core, Journal::Context::GraphicsBackend,
                "VKDescriptorManager move-assigned without cleanup() - potential leak");
        }

        m_device = std::exchange(other.m_device, nullptr);
        m_pool_size = other.m_pool_size;
        m_store = std::move(other.m_store);
    }
    return *this;
}

bool VKDescriptorManager::holds_resources() const
{
    if (!m_store) {
        return false;
    }
    const auto pools = m_store->pools.read();
    const auto layouts = m_store->layouts.read();
    return (pools && !pools->empty()) || (layouts && !layouts->empty());
}

std::pair<uint32_t, uint32_t> VKDescriptorManager::get_pool_stats() const
{
    if (!m_store) {
        return { 0, 0 };
    }
    return { m_store->allocated.load(), m_store->capacity.load() };
}

bool VKDescriptorManager::initialize(vk::Device device, uint32_t initial_pool_size)
{
    if (!device) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot initialize descriptor manager with null device");
        return false;
    }

    if (!m_store) {
        m_store = std::make_unique<Store>();
    }

    m_device = device;
    m_pool_size = initial_pool_size;

    auto pool = create_pool(device, m_pool_size);
    if (!pool) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Failed to create initial descriptor pool");
        return false;
    }

    m_store->pools.update([pool](auto& pools) { pools.push_back(pool); });
    m_store->idle.push(pool);
    m_store->capacity.fetch_add(m_pool_size);

    MF_INFO(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Descriptor manager initialized (pool size: {} sets)", m_pool_size);

    return true;
}

void VKDescriptorManager::cleanup(vk::Device device)
{
    if (!device) {
        MF_WARN(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "cleanup() called with null device");
        return;
    }

    if (!m_store) {
        return;
    }

    if (const auto layouts = m_store->layouts.read()) {
        for (const auto& [hash, layout] : *layouts) {
            if (layout) {
                device.destroyDescriptorSetLayout(layout);
            }
        }
    }
    m_store->layouts.reset();

    m_store->idle.drain([](vk::DescriptorPool&) { });
    if (const auto pools = m_store->pools.read()) {
        for (auto pool : *pools) {
            if (pool) {
                device.destroyDescriptorPool(pool);
            }
        }
    }
    m_store->pools.reset();

    m_store->allocated.store(0);
    m_store->capacity.store(0);
    m_device = nullptr;

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Descriptor manager cleaned up");
}

// ============================================================================
// Descriptor Set Layout
// ============================================================================

vk::DescriptorSetLayout VKDescriptorManager::create_layout(
    vk::Device device,
    const DescriptorSetLayoutConfig& config)
{
    if (config.bindings.empty()) {
        MF_WARN(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Creating descriptor set layout with no bindings");
    }

    if (!m_store) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot create a descriptor set layout on a moved-from manager");
        return nullptr;
    }

    const size_t config_hash = hash_layout_config(config);
    if (const auto layouts = m_store->layouts.read()) {
        if (const auto it = layouts->find(config_hash); it != layouts->end()) {
            MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
                "Reusing cached descriptor set layout (hash: 0x{:X})", config_hash);
            return it->second;
        }
    }

    std::vector<vk::DescriptorSetLayoutBinding> vk_bindings;
    vk_bindings.reserve(config.bindings.size());

    for (const auto& binding : config.bindings) {
        vk::DescriptorSetLayoutBinding vk_binding;
        vk_binding.binding = binding.binding;
        vk_binding.descriptorType = binding.type;
        vk_binding.descriptorCount = binding.count;
        vk_binding.stageFlags = binding.stage_flags;
        vk_binding.pImmutableSamplers = nullptr;

        vk_bindings.push_back(vk_binding);
    }

    vk::DescriptorSetLayoutCreateInfo layout_info;
    layout_info.bindingCount = static_cast<uint32_t>(vk_bindings.size());
    layout_info.pBindings = vk_bindings.data();
    if (config.push_descriptor) {
        layout_info.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptor;
    }

    vk::DescriptorSetLayout layout;
    try {
        layout = device.createDescriptorSetLayout(layout_info);
    } catch (const vk::SystemError& e) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Failed to create descriptor set layout: {}", e.what());
        return nullptr;
    }

    vk::DescriptorSetLayout kept = layout;
    m_store->layouts.update([&kept, layout, config_hash](auto& layouts) {
        if (const auto it = layouts.find(config_hash); it != layouts.end()) {
            kept = it->second;
            return false;
        }
        kept = layout;
        layouts.insert_or_assign(config_hash, layout);
        return true;
    });

    if (kept != layout) {
        device.destroyDescriptorSetLayout(layout);
        MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Reusing descriptor set layout made meanwhile (hash: 0x{:X})", config_hash);
        return kept;
    }

    MF_INFO(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Created descriptor set layout ({} bindings, hash: 0x{:X})",
        config.bindings.size(), config_hash);

    return layout;
}

size_t VKDescriptorManager::hash_layout_config(const DescriptorSetLayoutConfig& config) const
{
    size_t hash = config.push_descriptor ? 1 : 0;

    auto hash_combine = [](size_t& seed, size_t value) {
        seed ^= value + 0x9e3779b9 + (seed << 6) + (seed >> 2);
    };

    for (const auto& binding : config.bindings) {
        hash_combine(hash, binding.binding);
        hash_combine(hash, static_cast<size_t>(binding.type));
        hash_combine(hash, binding.count);
        hash_combine(hash, static_cast<uint32_t>(binding.stage_flags));
    }

    return hash;
}

// ============================================================================
// Descriptor Pool Management
// ============================================================================

vk::DescriptorPool VKDescriptorManager::create_pool(vk::Device device, uint32_t max_sets)
{
    std::vector<vk::DescriptorPoolSize> pool_sizes = {
        { vk::DescriptorType::eStorageBuffer, max_sets * 4 },

        { vk::DescriptorType::eUniformBuffer, max_sets * 2 },

        { vk::DescriptorType::eStorageImage, max_sets * 2 },

        { vk::DescriptorType::eCombinedImageSampler, max_sets * 2 },

        { vk::DescriptorType::eSampler, max_sets },

        { vk::DescriptorType::eSampledImage, max_sets * 2 },

        { vk::DescriptorType::eInputAttachment, max_sets },
    };

    vk::DescriptorPoolCreateInfo pool_info;
    pool_info.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
    pool_info.maxSets = max_sets;
    pool_info.poolSizeCount = static_cast<uint32_t>(pool_sizes.size());
    pool_info.pPoolSizes = pool_sizes.data();

    vk::DescriptorPool pool;
    try {
        pool = device.createDescriptorPool(pool_info);
    } catch (const vk::SystemError& e) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Failed to create descriptor pool: {}", e.what());
        return nullptr;
    }

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Created descriptor pool (max sets: {})", max_sets);

    return pool;
}

vk::DescriptorPool VKDescriptorManager::grow_pools(vk::Device device)
{
    auto new_pool = create_pool(device, m_pool_size);
    if (!new_pool) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Failed to grow descriptor pool");
        return nullptr;
    }

    m_store->pools.update([new_pool](auto& pools) { pools.push_back(new_pool); });
    const uint32_t capacity = m_store->capacity.fetch_add(m_pool_size) + m_pool_size;

    MF_INFO(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Grew descriptor pools (new capacity: {} sets)", capacity);

    return new_pool;
}

std::vector<vk::DescriptorSet> VKDescriptorManager::allocate_leased(
    vk::Device device,
    std::span<const vk::DescriptorSetLayout> layouts)
{
    if (!m_store) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "No descriptor pools available - call initialize() first");
        return {};
    }

    if (const auto pools = m_store->pools.read(); !pools || pools->empty()) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "No descriptor pools available - call initialize() first");
        return {};
    }

    const auto count = static_cast<uint32_t>(layouts.size());
    if (count > m_pool_size) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot allocate {} descriptor sets at once from pools of {}", count, m_pool_size);
        return {};
    }

    vk::DescriptorSetAllocateInfo alloc_info;
    alloc_info.descriptorSetCount = count;
    alloc_info.pSetLayouts = layouts.data();

    for (;;) {
        vk::DescriptorPool pool = m_store->idle.try_take().value_or(vk::DescriptorPool {});
        const bool fresh = !pool;
        if (fresh) {
            pool = grow_pools(device);
            if (!pool) {
                return {};
            }
        }
        alloc_info.descriptorPool = pool;

        try {
            auto sets = device.allocateDescriptorSets(alloc_info);
            m_store->idle.push(pool);
            m_store->allocated.fetch_add(count);
            return sets;
        } catch (const vk::OutOfPoolMemoryError& e) {
            if (fresh) {
                m_store->idle.push(pool);
                MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
                    "Failed to allocate {} descriptor sets from a new pool: {}", count, e.what());
                return {};
            }
            MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
                "Descriptor pool exhausted, trying another");
        } catch (const vk::SystemError& e) {
            m_store->idle.push(pool);
            MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
                "Failed to allocate {} descriptor sets: {}", count, e.what());
            return {};
        }
    }
}

// ============================================================================
// Descriptor Set Allocation
// ============================================================================

vk::DescriptorSet VKDescriptorManager::allocate_set(
    vk::Device device,
    vk::DescriptorSetLayout layout)
{
    if (!layout) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot allocate descriptor set with null layout");
        return nullptr;
    }

    const auto sets = allocate_leased(device, std::span { &layout, 1 });
    if (sets.empty()) {
        return nullptr;
    }

    const auto [allocated, capacity] = get_pool_stats();
    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Allocated descriptor set (total: {}/{})", allocated, capacity);

    return sets.front();
}

// ============================================================================
// Descriptor Set Updates
// ============================================================================

void VKDescriptorManager::update_buffer(
    vk::Device device,
    vk::DescriptorSet set,
    uint32_t binding,
    vk::Buffer buffer,
    vk::DeviceSize offset,
    vk::DeviceSize range)
{
    if (!set) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot update null descriptor set");
        return;
    }

    if (!buffer) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot bind null buffer to descriptor set");
        return;
    }

    vk::DescriptorBufferInfo buffer_info;
    buffer_info.buffer = buffer;
    buffer_info.offset = offset;
    buffer_info.range = range;

    vk::WriteDescriptorSet write;
    write.dstSet = set;
    write.dstBinding = binding;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    // Note: type is inferred from layout, but we assume storage buffer
    // For flexibility, could add type parameter if needed
    write.descriptorType = vk::DescriptorType::eStorageBuffer;
    write.pBufferInfo = &buffer_info;

    device.updateDescriptorSets(1, &write, 0, nullptr);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Updated descriptor set binding {} with buffer (offset: {}, range: {})",
        binding, offset, range);
}

void VKDescriptorManager::update_image(
    vk::Device device,
    vk::DescriptorSet set,
    uint32_t binding,
    vk::ImageView image_view,
    vk::Sampler sampler,
    vk::ImageLayout layout)
{
    if (!set) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot update null descriptor set");
        return;
    }

    if (!image_view) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot bind null image view to descriptor set");
        return;
    }

    vk::DescriptorImageInfo image_info;
    image_info.imageView = image_view;
    image_info.sampler = sampler;
    image_info.imageLayout = layout;

    vk::WriteDescriptorSet write;
    write.dstSet = set;
    write.dstBinding = binding;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    write.descriptorType = sampler ? vk::DescriptorType::eCombinedImageSampler : vk::DescriptorType::eStorageImage;
    write.pImageInfo = &image_info;

    device.updateDescriptorSets(1, &write, 0, nullptr);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Updated descriptor set binding {} with image (layout: {})",
        binding, vk::to_string(layout));
}

void VKDescriptorManager::update_sampler(
    vk::Device device,
    vk::DescriptorSet set,
    uint32_t binding,
    vk::Sampler sampler)
{
    if (!set) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot update null descriptor set");
        return;
    }

    if (!sampler) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot bind null sampler to descriptor set");
        return;
    }

    vk::DescriptorImageInfo image_info;
    image_info.sampler = sampler;
    image_info.imageView = nullptr;
    image_info.imageLayout = vk::ImageLayout::eUndefined;

    vk::WriteDescriptorSet write;
    write.dstSet = set;
    write.dstBinding = binding;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    write.descriptorType = vk::DescriptorType::eSampler;
    write.pImageInfo = &image_info;

    device.updateDescriptorSets(1, &write, 0, nullptr);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Updated descriptor set binding {} with sampler", binding);
}

void VKDescriptorManager::update_combined_image_sampler(
    vk::Device device,
    vk::DescriptorSet set,
    uint32_t binding,
    vk::ImageView image_view,
    vk::Sampler sampler,
    vk::ImageLayout layout)
{
    if (!set) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot update null descriptor set");
        return;
    }

    if (!image_view || !sampler) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot bind null image view or sampler");
        return;
    }

    vk::DescriptorImageInfo image_info;
    image_info.imageView = image_view;
    image_info.sampler = sampler;
    image_info.imageLayout = layout;

    vk::WriteDescriptorSet write;
    write.dstSet = set;
    write.dstBinding = binding;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    write.descriptorType = vk::DescriptorType::eCombinedImageSampler;
    write.pImageInfo = &image_info;

    device.updateDescriptorSets(1, &write, 0, nullptr);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Updated descriptor set binding {} with combined image sampler", binding);
}

void VKDescriptorManager::update_input_attachment(
    vk::Device device,
    vk::DescriptorSet set,
    uint32_t binding,
    vk::ImageView image_view,
    vk::ImageLayout layout)
{
    if (!set) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot update null descriptor set");
        return;
    }

    if (!image_view) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot bind null image view to input attachment");
        return;
    }

    vk::DescriptorImageInfo image_info;
    image_info.imageView = image_view;
    image_info.sampler = nullptr;
    image_info.imageLayout = layout;

    vk::WriteDescriptorSet write;
    write.dstSet = set;
    write.dstBinding = binding;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    write.descriptorType = vk::DescriptorType::eInputAttachment;
    write.pImageInfo = &image_info;

    device.updateDescriptorSets(1, &write, 0, nullptr);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Updated descriptor set binding {} with input attachment", binding);
}

void VKDescriptorManager::copy_descriptor_set(
    vk::Device device,
    vk::DescriptorSet src,
    vk::DescriptorSet dst,
    uint32_t copy_count)
{
    if (!src || !dst) {
        MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Cannot copy null descriptor sets");
        return;
    }

    vk::CopyDescriptorSet copy;
    copy.srcSet = src;
    copy.srcBinding = 0;
    copy.srcArrayElement = 0;
    copy.dstSet = dst;
    copy.dstBinding = 0;
    copy.dstArrayElement = 0;
    copy.descriptorCount = copy_count;

    device.updateDescriptorSets(0, nullptr, 1, &copy);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Copied descriptor set ({} descriptors)", copy_count);
}

std::vector<vk::DescriptorSet> VKDescriptorManager::allocate_sets(
    vk::Device device,
    const std::vector<vk::DescriptorSetLayout>& layouts)
{
    if (layouts.empty()) {
        MF_WARN(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Allocating zero descriptor sets");
        return {};
    }

    auto sets = allocate_leased(device, layouts);
    if (sets.empty()) {
        return {};
    }

    const auto [allocated, capacity] = get_pool_stats();
    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Allocated {} descriptor sets (total: {}/{})",
        layouts.size(), allocated, capacity);

    return sets;
}

void VKDescriptorManager::batch_update(
    vk::Device device,
    const std::vector<vk::WriteDescriptorSet>& writes)
{
    if (writes.empty()) {
        MF_WARN(Journal::Component::Core, Journal::Context::GraphicsBackend,
            "Batch update called with no writes");
        return;
    }

    device.updateDescriptorSets(
        static_cast<uint32_t>(writes.size()),
        writes.data(),
        0, nullptr);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Batch updated {} descriptor bindings", writes.size());
}

void VKDescriptorManager::reset_pools(vk::Device device)
{
    if (!m_store) {
        return;
    }

    const auto pools = m_store->pools.read();
    if (!pools || pools->empty()) {
        return;
    }

    m_store->idle.drain([](vk::DescriptorPool&) { });

    for (auto pool : *pools) {
        if (pool) {
            try {
                device.resetDescriptorPool(pool);
            } catch (const vk::SystemError& e) {
                MF_ERROR(Journal::Component::Core, Journal::Context::GraphicsBackend,
                    "Failed to reset descriptor pool: {}", e.what());
            }
            m_store->idle.push(pool);
        }
    }

    m_store->allocated.store(0);

    MF_DEBUG(Journal::Component::Core, Journal::Context::GraphicsBackend,
        "Reset all descriptor pools");
}

// ============================================================================
// DescriptorUpdateBatch Implementation
// ============================================================================

DescriptorUpdateBatch::DescriptorUpdateBatch(vk::Device device, vk::DescriptorSet set)
    : m_device(device)
    , m_set(set)
{
}

DescriptorUpdateBatch& DescriptorUpdateBatch::buffer(
    uint32_t binding,
    vk::Buffer buffer,
    vk::DeviceSize offset,
    vk::DeviceSize range)
{
    vk::DescriptorBufferInfo buffer_info;
    buffer_info.buffer = buffer;
    buffer_info.offset = offset;
    buffer_info.range = range;
    m_buffer_infos.push_back(buffer_info);

    vk::WriteDescriptorSet write;
    write.dstSet = m_set;
    write.dstBinding = binding;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    write.descriptorType = vk::DescriptorType::eStorageBuffer;
    write.pBufferInfo = &m_buffer_infos.back();
    m_writes.push_back(write);

    return *this;
}

DescriptorUpdateBatch& DescriptorUpdateBatch::storage_image(
    uint32_t binding,
    vk::ImageView image_view,
    vk::ImageLayout layout)
{
    vk::DescriptorImageInfo image_info;
    image_info.imageView = image_view;
    image_info.sampler = nullptr;
    image_info.imageLayout = layout;
    m_image_infos.push_back(image_info);

    vk::WriteDescriptorSet write;
    write.dstSet = m_set;
    write.dstBinding = binding;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    write.descriptorType = vk::DescriptorType::eStorageImage;
    write.pImageInfo = &m_image_infos.back();
    m_writes.push_back(write);

    return *this;
}

DescriptorUpdateBatch& DescriptorUpdateBatch::combined_image_sampler(
    uint32_t binding,
    vk::ImageView image_view,
    vk::Sampler sampler,
    vk::ImageLayout layout)
{
    vk::DescriptorImageInfo image_info;
    image_info.imageView = image_view;
    image_info.sampler = sampler;
    image_info.imageLayout = layout;
    m_image_infos.push_back(image_info);

    vk::WriteDescriptorSet write;
    write.dstSet = m_set;
    write.dstBinding = binding;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    write.descriptorType = vk::DescriptorType::eCombinedImageSampler;
    write.pImageInfo = &m_image_infos.back();
    m_writes.push_back(write);

    return *this;
}

DescriptorUpdateBatch& DescriptorUpdateBatch::sampler(
    uint32_t binding,
    vk::Sampler sampler)
{
    vk::DescriptorImageInfo image_info;
    image_info.sampler = sampler;
    image_info.imageView = nullptr;
    image_info.imageLayout = vk::ImageLayout::eUndefined;
    m_image_infos.push_back(image_info);

    vk::WriteDescriptorSet write;
    write.dstSet = m_set;
    write.dstBinding = binding;
    write.dstArrayElement = 0;
    write.descriptorCount = 1;
    write.descriptorType = vk::DescriptorType::eSampler;
    write.pImageInfo = &m_image_infos.back();
    m_writes.push_back(write);

    return *this;
}

void DescriptorUpdateBatch::submit()
{
    if (m_writes.empty()) {
        return;
    }

    size_t buffer_index = 0;
    size_t image_index = 0;
    for (auto& write : m_writes) {
        if (write.descriptorType == vk::DescriptorType::eStorageBuffer) {
            write.pBufferInfo = &m_buffer_infos[buffer_index++];
        } else {
            write.pImageInfo = &m_image_infos[image_index++];
        }
    }

    m_device.updateDescriptorSets(
        static_cast<uint32_t>(m_writes.size()),
        m_writes.data(),
        0, nullptr);
}

} // namespace MayaFlux::Core
