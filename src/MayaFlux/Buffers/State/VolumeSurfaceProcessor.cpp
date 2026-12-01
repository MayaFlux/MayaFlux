#include "VolumeSurfaceProcessor.hpp"
#include "VolumeFieldProcessor.hpp"
#include "VolumeGridBuffer.hpp"

#include "MayaFlux/Registry/BackendRegistry.hpp"
#include "MayaFlux/Registry/Service/BufferService.hpp"

namespace MayaFlux::Buffers {

namespace {
    constexpr uint32_t k_workgroup_x = 64;
}

VolumeSurfaceProcessor::VolumeSurfaceProcessor(
    std::shared_ptr<VolumeGridBuffer> volume,
    std::string field_name,
    Kinesis::Lattice3D lattice,
    float threshold,
    const std::string& shader_path)
    : ComputeProcessor(shader_path, k_workgroup_x)
    , m_volume(std::move(volume))
    , m_field_name(std::move(field_name))
    , m_lattice(std::move(lattice))
    , m_threshold(threshold)
{
    m_config.bindings["field_in"] = ShaderBinding(0, 0, vk::DescriptorType::eStorageBuffer);
    m_config.bindings["grid_out"] = ShaderBinding(0, 1, vk::DescriptorType::eStorageBuffer);

    m_config.push_constant_size = sizeof(SurfaceParams);

    set_dispatch_mode(ShaderDispatchConfig::DispatchMode::MANUAL);
    set_manual_dispatch((corner_count() + k_workgroup_x - 1) / k_workgroup_x, 1, 1);

    rebuild_grid_buffer();
}

void VolumeSurfaceProcessor::on_commands_begin(
    Portal::Graphics::CommandBufferID cmd_id, const std::shared_ptr<VKBuffer>& /*buffer*/)
{
    barrier_before_volume_stage(cmd_id);
}

void VolumeSurfaceProcessor::rebuild_grid_buffer()
{
    auto svc = Registry::BackendRegistry::instance()
                   .get_service<Registry::Service::BufferService>();

    m_grid_buf = std::make_shared<VKBuffer>(
        corner_count() * sizeof(float),
        VKBuffer::Usage::HOST_STORAGE,
        Kakshya::DataModality::UNKNOWN);

    svc->initialize_buffer(m_grid_buf);
}

void VolumeSurfaceProcessor::set_threshold(float threshold)
{
    m_threshold = threshold;
    if (m_volume) {
        write_params();
    }
}

void VolumeSurfaceProcessor::on_attach(const std::shared_ptr<Buffer>& buffer)
{
    ComputeProcessor::on_attach(buffer);

    bind_buffer("grid_out", m_grid_buf);

    write_params();
}

void VolumeSurfaceProcessor::write_params()
{
    auto& data = get_push_constant_data();
    if (data.size() < sizeof(SurfaceParams)) {
        data.resize(sizeof(SurfaceParams));
    }

    const SurfaceParams params {
        .width = m_volume->get_width(),
        .height = m_volume->get_height(),
        .depth = m_volume->get_depth(),
        .pad0 = 0,
        .res_x = m_lattice.resolution.x,
        .res_y = m_lattice.resolution.y,
        .res_z = m_lattice.resolution.z,
        .threshold = m_threshold,
    };

    std::memcpy(data.data(), &params, sizeof(SurfaceParams));
}

void VolumeSurfaceProcessor::collect_push_writes(
    const std::shared_ptr<VKBuffer>& buffer,
    std::vector<Portal::Graphics::PushDescriptorWrite>& writes)
{
    ComputeProcessor::collect_push_writes(buffer, writes);

    if (!m_volume) {
        return;
    }

    writes.push_back({
        .binding = 0,
        .type = Portal::Graphics::to_vk_descriptor_type(Portal::Graphics::DescriptorRole::STORAGE),
        .buffer = vk::DescriptorBufferInfo(
            m_volume->read_handle(m_field_name), 0, m_volume->get_field_bytes(m_field_name)),
    });
}

bool VolumeSurfaceProcessor::on_before_execute(
    Portal::Graphics::CommandBufferID /*cmd_id*/,
    const std::shared_ptr<VKBuffer>& /*buffer*/)
{
    // return m_volume && std::dynamic_pointer_cast<VolumeGridBuffer>(buffer) != nullptr;
    return m_volume != nullptr;
}

} // namespace MayaFlux::Buffers
