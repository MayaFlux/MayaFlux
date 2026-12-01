#include "RefineProcessor.hpp"

#include "SkinProcessor.hpp"

#include "MayaFlux/Buffers/State/StateFieldBuffer.hpp"
#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"

namespace MayaFlux::Buffers {

namespace {

    constexpr uint32_t k_mesh_vertex_words = sizeof(Kakshya::MeshVertex) / sizeof(float);

    constexpr std::array<std::string_view, 5> k_names { "source", "ranges", "sources", "weights", "vertices" };

    constexpr std::array<std::string_view, 3> k_normal_names { "ranges", "ring", "vertices" };

    Portal::Graphics::ShaderSpec normal_spec()
    {
        using Portal::Graphics::BindingDirection;
        using Kakshya::GpuDataFormat;

        return Portal::Graphics::ShaderSpec::Assemble {}
            .tmpl(Portal::Graphics::KernelTemplate::CornerNormals)
            .ssbo("ranges", BindingDirection::Input, GpuDataFormat::UINT32)
            .ssbo("ring", BindingDirection::Input, GpuDataFormat::UINT32)
            .ssbo("vertices", BindingDirection::InOut, GpuDataFormat::FLOAT32)
            .pc("first_vertex", GpuDataFormat::UINT32)
            .pc("vertex_count", GpuDataFormat::UINT32)
            .pc("stride_words", GpuDataFormat::UINT32)
            .workgroup(256)
            .build();
    }

    Portal::Graphics::ShaderSpec refine_spec()
    {
        using Portal::Graphics::BindingDirection;
        using Kakshya::GpuDataFormat;

        return Portal::Graphics::ShaderSpec::Assemble {}
            .tmpl(Portal::Graphics::KernelTemplate::WeightedRecords)
            .ssbo("source", BindingDirection::Input, GpuDataFormat::FLOAT32)
            .ssbo("ranges", BindingDirection::Input, GpuDataFormat::UINT32)
            .ssbo("sources", BindingDirection::Input, GpuDataFormat::UINT32)
            .ssbo("weights", BindingDirection::Input, GpuDataFormat::FLOAT32)
            .ssbo("vertices", BindingDirection::InOut, GpuDataFormat::FLOAT32)
            .pc("first_vertex", GpuDataFormat::UINT32)
            .pc("vertex_count", GpuDataFormat::UINT32)
            .pc("stride_words", GpuDataFormat::UINT32)
            .pc("source_stride_words", GpuDataFormat::UINT32)
            .workgroup(256)
            .build();
    }

}

RefineProcessor::RefineProcessor(
    std::shared_ptr<SkinProcessor> deformer,
    std::string field,
    const Kinesis::VertexWeights& weights)
    : ComputeProcessor(refine_spec())
    , m_deformer(std::move(deformer))
    , m_field(std::move(field))
    , m_weights(weights)
{
    if (!m_deformer || m_weights.size() == 0 || m_weights.sources.empty()) {
        error<std::invalid_argument>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "RefineProcessor: it needs the pass that deforms the coarse mesh and weights over it");
    }

    m_processing_token = ProcessingToken::GRAPHICS_BACKEND;
    m_params.vertex_count = static_cast<uint32_t>(m_weights.size());
    m_params.stride_words = k_mesh_vertex_words;
    m_params.source_stride_words = k_mesh_vertex_words;

    const auto spec = refine_spec();
    for (size_t i = 0; i < k_names.size(); ++i) {
        m_binding_index[i] = spec.bindings[i].binding_index;
        add_binding(std::string(k_names[i]),
            ShaderBinding(0, m_binding_index[i], Portal::Graphics::DescriptorRole::STORAGE));
    }

    set_push_constant_data(m_params);
}

std::string RefineProcessor::field_name(std::string_view role) const
{
    return "refine_" + m_field + "_" + std::string(role);
}

void RefineProcessor::set_first_vertex_source(std::function<uint32_t()> source)
{
    m_first_source = std::move(source);
}

void RefineProcessor::on_attach(const std::shared_ptr<Buffer>& buffer)
{
    m_state_buffer = std::dynamic_pointer_cast<StateFieldBuffer>(buffer);
    if (!m_state_buffer) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "RefineProcessor requires a StateFieldBuffer, which keeps its weights as state fields");
        return;
    }

    const size_t terms = m_weights.sources.size();
    const bool declared
        = m_state_buffer->declare_state(field_name("ranges"), m_weights.offsets.size(), sizeof(uint32_t), false)
        && m_state_buffer->declare_state(field_name("sources"), terms, sizeof(uint32_t), false)
        && m_state_buffer->declare_state(field_name("weights"), terms, sizeof(float), false);
    if (!declared) {
        m_state_buffer.reset();
        return;
    }
    m_declared = true;

    upload_back_buffer(m_state_buffer->write_state_slot(field_name("ranges")),
        m_weights.offsets.data(), m_weights.offsets.size() * sizeof(uint32_t), m_staging);
    upload_back_buffer(m_state_buffer->write_state_slot(field_name("sources")),
        m_weights.sources.data(), terms * sizeof(uint32_t), m_staging);
    upload_back_buffer(m_state_buffer->write_state_slot(field_name("weights")),
        m_weights.weights.data(), terms * sizeof(float), m_staging);

    if (const auto vk_buffer = std::dynamic_pointer_cast<VKBuffer>(buffer)) {
        bind_buffer("vertices", vk_buffer);
    }

    ComputeProcessor::on_attach(buffer);
}

bool RefineProcessor::on_before_execute(
    Portal::Graphics::CommandBufferID /*cmd_id*/,
    const std::shared_ptr<VKBuffer>& buffer)
{
    if (!buffer || !m_declared || !m_deformer->is_active() || !m_state_buffer->has_state(m_field)) {
        return false;
    }

    if (const auto layout = buffer->get_vertex_layout(); layout && layout->stride_bytes >= sizeof(Kakshya::MeshVertex)) {
        m_params.stride_words = layout->stride_bytes / sizeof(float);
    } else {
        m_params.stride_words = k_mesh_vertex_words;
    }
    m_params.first_vertex = m_first_source ? m_first_source() : 0;

    const size_t capacity = buffer->get_size_bytes() / (static_cast<size_t>(m_params.stride_words) * sizeof(float));
    if (static_cast<size_t>(m_params.first_vertex) + m_params.vertex_count > capacity) {
        MF_RT_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "RefineProcessor: the pass covers records [{}, {}) but the buffer holds {}. Dispatch suppressed.",
            m_params.first_vertex, m_params.first_vertex + m_params.vertex_count, capacity);
        return false;
    }

    set_push_constant_data(m_params);
    return true;
}

std::array<uint32_t, 3> RefineProcessor::calculate_dispatch_size(const std::shared_ptr<VKBuffer>& /*buffer*/)
{
    const uint32_t local = std::max(1U, get_dispatch_config().workgroup_x);
    return { std::max(1U, (m_params.vertex_count + local - 1) / local), 1U, 1U };
}

void RefineProcessor::collect_push_writes(
    const std::shared_ptr<VKBuffer>& buffer,
    std::vector<Portal::Graphics::PushDescriptorWrite>& writes)
{
    ComputeProcessor::collect_push_writes(buffer, writes);

    if (!m_declared || !m_state_buffer) {
        return;
    }

    for (size_t i = 0; i < k_names.size(); ++i) {
        if (k_names[i] == "vertices") {
            continue;
        }
        const std::string name = k_names[i] == "source" ? m_field : field_name(k_names[i]);
        writes.push_back({
            .binding = m_binding_index[i],
            .type = Portal::Graphics::to_vk_descriptor_type(Portal::Graphics::DescriptorRole::STORAGE),
            .buffer = vk::DescriptorBufferInfo(
                m_state_buffer->read_state_handle(name), 0, m_state_buffer->get_state_bytes(name)),
        });
    }
}

SurfaceNormalProcessor::SurfaceNormalProcessor(
    std::shared_ptr<SkinProcessor> deformer,
    std::string tag,
    const Kinesis::CornerPairs& pairs)
    : ComputeProcessor(normal_spec())
    , m_deformer(std::move(deformer))
    , m_tag(std::move(tag))
    , m_pairs(pairs)
{
    if (!m_deformer || m_pairs.size() == 0 || m_pairs.neighbours.empty()) {
        error<std::invalid_argument>(
            Journal::Component::Buffers,
            Journal::Context::BufferProcessing,
            std::source_location::current(),
            "SurfaceNormalProcessor: it needs the pass that deforms the mesh and the corners of its vertices");
    }

    m_processing_token = ProcessingToken::GRAPHICS_BACKEND;
    m_params.vertex_count = static_cast<uint32_t>(m_pairs.size());
    m_params.stride_words = k_mesh_vertex_words;

    const auto spec = normal_spec();
    for (size_t i = 0; i < k_normal_names.size(); ++i) {
        m_binding_index[i] = spec.bindings[i].binding_index;
        add_binding(std::string(k_normal_names[i]),
            ShaderBinding(0, m_binding_index[i], Portal::Graphics::DescriptorRole::STORAGE));
    }

    set_push_constant_data(m_params);
}

std::string SurfaceNormalProcessor::field_name(std::string_view role) const
{
    return "normals_" + m_tag + "_" + std::string(role);
}

void SurfaceNormalProcessor::set_first_vertex_source(std::function<uint32_t()> source)
{
    m_first_source = std::move(source);
}

void SurfaceNormalProcessor::on_attach(const std::shared_ptr<Buffer>& buffer)
{
    m_state_buffer = std::dynamic_pointer_cast<StateFieldBuffer>(buffer);
    if (!m_state_buffer) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "SurfaceNormalProcessor requires a StateFieldBuffer, which keeps its corners as state fields");
        return;
    }

    const size_t terms = m_pairs.neighbours.size();
    if (!m_state_buffer->declare_state(field_name("ranges"), m_pairs.offsets.size(), sizeof(uint32_t), false)
        || !m_state_buffer->declare_state(field_name("ring"), terms, sizeof(uint32_t), false)) {
        m_state_buffer.reset();
        return;
    }
    m_declared = true;

    upload_back_buffer(m_state_buffer->write_state_slot(field_name("ranges")),
        m_pairs.offsets.data(), m_pairs.offsets.size() * sizeof(uint32_t), m_staging);
    upload_back_buffer(m_state_buffer->write_state_slot(field_name("ring")),
        m_pairs.neighbours.data(), terms * sizeof(uint32_t), m_staging);

    if (const auto vk_buffer = std::dynamic_pointer_cast<VKBuffer>(buffer)) {
        bind_buffer("vertices", vk_buffer);
    }

    ComputeProcessor::on_attach(buffer);
}

bool SurfaceNormalProcessor::on_before_execute(
    Portal::Graphics::CommandBufferID /*cmd_id*/,
    const std::shared_ptr<VKBuffer>& buffer)
{
    if (!buffer || !m_declared || !m_deformer->is_active()) {
        return false;
    }

    if (const auto layout = buffer->get_vertex_layout(); layout && layout->stride_bytes >= sizeof(Kakshya::MeshVertex)) {
        m_params.stride_words = layout->stride_bytes / sizeof(float);
    } else {
        m_params.stride_words = k_mesh_vertex_words;
    }
    m_params.first_vertex = m_first_source ? m_first_source() : 0;

    const size_t capacity = buffer->get_size_bytes() / (static_cast<size_t>(m_params.stride_words) * sizeof(float));
    if (static_cast<size_t>(m_params.first_vertex) + m_params.vertex_count > capacity) {
        MF_RT_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "SurfaceNormalProcessor: the pass covers records [{}, {}) but the buffer holds {}. Dispatch suppressed.",
            m_params.first_vertex, m_params.first_vertex + m_params.vertex_count, capacity);
        return false;
    }

    set_push_constant_data(m_params);
    return true;
}

std::array<uint32_t, 3> SurfaceNormalProcessor::calculate_dispatch_size(const std::shared_ptr<VKBuffer>& /*buffer*/)
{
    const uint32_t local = std::max(1U, get_dispatch_config().workgroup_x);
    return { std::max(1U, (m_params.vertex_count + local - 1) / local), 1U, 1U };
}

void SurfaceNormalProcessor::collect_push_writes(
    const std::shared_ptr<VKBuffer>& buffer,
    std::vector<Portal::Graphics::PushDescriptorWrite>& writes)
{
    ComputeProcessor::collect_push_writes(buffer, writes);

    if (!m_declared || !m_state_buffer) {
        return;
    }

    for (size_t i = 0; i < k_normal_names.size(); ++i) {
        if (k_normal_names[i] == "vertices") {
            continue;
        }
        const std::string name = field_name(k_normal_names[i]);
        writes.push_back({
            .binding = m_binding_index[i],
            .type = Portal::Graphics::to_vk_descriptor_type(Portal::Graphics::DescriptorRole::STORAGE),
            .buffer = vk::DescriptorBufferInfo(
                m_state_buffer->read_state_handle(name), 0, m_state_buffer->get_state_bytes(name)),
        });
    }
}

} // namespace MayaFlux::Buffers
