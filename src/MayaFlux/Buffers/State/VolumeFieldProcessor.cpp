#include "VolumeFieldProcessor.hpp"
#include "VolumeGridBuffer.hpp"

#include "MayaFlux/Portal/Graphics/ShaderFoundry.hpp"

namespace MayaFlux::Buffers {

namespace {
    constexpr uint32_t k_workgroup_x = 8;
    constexpr uint32_t k_workgroup_y = 8;
    constexpr uint32_t k_workgroup_z = 4;

    /**
     * @struct LatticePrefix
     * @brief Byte layout of the parameter block's leading eight words.
     */
    struct LatticePrefix {
        uint32_t width;
        uint32_t height;
        uint32_t depth;
        uint32_t word3;
        float cell_size_x;
        float cell_size_y;
        float cell_size_z;
        float word7;
    };

    constexpr size_t k_word3_offset = offsetof(LatticePrefix, word3);
    constexpr size_t k_word7_offset = offsetof(LatticePrefix, word7);
    constexpr size_t k_prefix_size = sizeof(LatticePrefix);
}

void barrier_before_volume_stage(Portal::Graphics::CommandBufferID cmd_id)
{
    Portal::Graphics::get_shader_foundry().memory_barrier(
        cmd_id,
        vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eTransferWrite,
        vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
        vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eAllTransfer,
        vk::PipelineStageFlagBits2::eComputeShader);
}

VolumeFieldProcessor::VolumeFieldProcessor(
    std::vector<FieldBinding> bindings, const std::string& shader_path)
    : ComputeProcessor(shader_path, k_workgroup_x)
    , m_bindings(std::move(bindings))
{
    register_bindings();
}

VolumeFieldProcessor::VolumeFieldProcessor(
    std::vector<FieldBinding> bindings, const Portal::Graphics::ShaderSpec& spec)
    : ComputeProcessor(spec)
    , m_bindings(std::move(bindings))
{
    register_bindings();
}

void VolumeFieldProcessor::register_bindings()
{
    for (const auto& entry : m_bindings) {
        m_config.bindings[entry.name]
            = ShaderBinding(0, entry.binding, vk::DescriptorType::eStorageBuffer);
    }
}

void VolumeFieldProcessor::bind_solid(std::string field)
{
    m_config.bindings["solid_in"]
        = ShaderBinding(0, k_solid_binding, vk::DescriptorType::eStorageBuffer);
    m_bindings.push_back(
        { .name = "solid_in", .binding = k_solid_binding, .field = std::move(field), .access = FieldAccess::READ });
}

void VolumeFieldProcessor::on_commands_begin(
    Portal::Graphics::CommandBufferID cmd_id, const std::shared_ptr<VKBuffer>& /*buffer*/)
{
    barrier_before_volume_stage(cmd_id);
}

void VolumeFieldProcessor::add_swap_field(std::string field)
{
    m_swap_fields.push_back(std::move(field));
}

void VolumeFieldProcessor::reserve_param_size(size_t size)
{
    if (m_config.push_constant_size < size) {
        set_push_constant_size(size);
    }
}

bool VolumeFieldProcessor::validate_fields()
{
    for (const auto& entry : m_bindings) {
        if (!m_volume->has_field(entry.field)) {
            MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
                "VolumeFieldProcessor: volume has no field '{}' for binding '{}'",
                entry.field, entry.name);
            return false;
        }
    }

    for (const auto& entry : m_bindings) {
        if (entry.access != FieldAccess::WRITE) {
            continue;
        }

        const bool also_read = std::ranges::any_of(m_bindings, [&](const FieldBinding& other) {
            return other.access == FieldAccess::READ && other.field == entry.field;
        });

        if (!also_read) {
            continue;
        }

        if (m_volume->read_handle(entry.field) == m_volume->write_handle(entry.field)) {
            MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
                "VolumeFieldProcessor: field '{}' is bound for both read and write "
                "but is not double-buffered",
                entry.field);
            return false;
        }
    }

    return true;
}

void VolumeFieldProcessor::size_dispatch()
{
    const glm::uvec3 res = m_volume->get_lattice().resolution;

    set_workgroup_size(k_workgroup_x, k_workgroup_y, k_workgroup_z);
    set_dispatch_mode(ShaderDispatchConfig::DispatchMode::MANUAL);
    set_manual_dispatch(
        (res.x + k_workgroup_x - 1) / k_workgroup_x,
        (res.y + k_workgroup_y - 1) / k_workgroup_y,
        (res.z + k_workgroup_z - 1) / k_workgroup_z);
}

void VolumeFieldProcessor::on_attach(const std::shared_ptr<Buffer>& buffer)
{
    ComputeProcessor::on_attach(buffer);

    m_volume = std::dynamic_pointer_cast<VolumeGridBuffer>(buffer);
    if (!m_volume) {
        return;
    }

    if (!validate_fields()) {
        m_volume.reset();
        return;
    }

    size_dispatch();
    reserve_param_size(k_prefix_size);
    write_lattice_params();

    on_volume_ready();
}

void VolumeFieldProcessor::write_lattice_params()
{
    if (!m_volume) {
        return;
    }

    auto& data = get_push_constant_data();
    if (data.size() < m_config.push_constant_size) {
        data.resize(m_config.push_constant_size);
    }

    const Kinesis::Lattice3D& lattice = m_volume->get_lattice();
    const glm::vec3 cell = lattice.cell_size();

    uint32_t preserved_3 = 0;
    float preserved_7 = 0.0F;
    std::memcpy(&preserved_3, data.data() + k_word3_offset, sizeof(uint32_t));
    std::memcpy(&preserved_7, data.data() + k_word7_offset, sizeof(float));

    const LatticePrefix prefix {
        .width = lattice.resolution.x,
        .height = lattice.resolution.y,
        .depth = lattice.resolution.z,
        .word3 = preserved_3,
        .cell_size_x = cell.x,
        .cell_size_y = cell.y,
        .cell_size_z = cell.z,
        .word7 = preserved_7,
    };

    std::memcpy(data.data(), &prefix, k_prefix_size);
}

void VolumeFieldProcessor::write_lattice_word3(uint32_t value)
{
    auto& data = get_push_constant_data();
    if (data.size() < k_prefix_size) {
        return;
    }

    std::memcpy(data.data() + k_word3_offset, &value, sizeof(uint32_t));
}

void VolumeFieldProcessor::write_lattice_word7(float value)
{
    auto& data = get_push_constant_data();
    if (data.size() < k_prefix_size) {
        return;
    }

    std::memcpy(data.data() + k_word7_offset, &value, sizeof(float));
}

void VolumeFieldProcessor::write_param_tail(size_t offset, const void* data_in, size_t size)
{
    if (offset < k_prefix_size) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "VolumeFieldProcessor: parameter offset {} overlaps the prefix", offset);
        return;
    }

    auto& data = get_push_constant_data();
    if (data.size() < offset + size) {
        data.resize(offset + size);
    }

    std::memcpy(data.data() + offset, data_in, size);
}

void VolumeFieldProcessor::collect_push_writes(
    const std::shared_ptr<VKBuffer>& buffer,
    std::vector<Portal::Graphics::PushDescriptorWrite>& writes)
{
    ComputeProcessor::collect_push_writes(buffer, writes);

    if (!m_volume) {
        return;
    }

    for (const auto& entry : m_bindings) {
        writes.push_back({
            .binding = entry.binding,
            .type = Portal::Graphics::to_vk_descriptor_type(Portal::Graphics::DescriptorRole::STORAGE),
            .buffer = vk::DescriptorBufferInfo(
                entry.access == FieldAccess::READ
                    ? m_volume->read_handle(entry.field)
                    : m_volume->write_handle(entry.field),
                0, m_volume->get_field_bytes(entry.field)),
        });
    }
}

void VolumeFieldProcessor::processing_function(const std::shared_ptr<Buffer>& buffer)
{
    ComputeProcessor::processing_function(buffer);

    if (!m_volume || !wants_swap()) {
        return;
    }

    for (const auto& field : m_swap_fields) {
        m_volume->swap_field(field);
    }
}

bool VolumeFieldProcessor::on_before_execute(
    Portal::Graphics::CommandBufferID /*cmd_id*/,
    const std::shared_ptr<VKBuffer>& buffer)
{
    return m_volume && std::dynamic_pointer_cast<VolumeGridBuffer>(buffer) != nullptr;
}

} // namespace MayaFlux::Buffers
