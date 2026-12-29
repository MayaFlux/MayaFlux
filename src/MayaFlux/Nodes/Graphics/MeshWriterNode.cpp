#include "MeshWriterNode.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/NDData/MeshInsertion.hpp"

namespace MayaFlux::Nodes::GpuSync {

MeshWriterNode::MeshWriterNode(size_t initial_vertex_capacity)
    : GeometryWriterNode(static_cast<uint32_t>(initial_vertex_capacity))
{
    m_vertices.reserve(initial_vertex_capacity);
    set_vertex_stride(sizeof(MeshVertex));

    auto layout = Kakshya::VertexLayout::for_meshes(sizeof(MeshVertex));
    layout.vertex_count = 0;
    set_vertex_layout(layout);

    MF_DEBUG(Journal::Component::Nodes, Journal::Context::NodeProcessing,
        "Created MeshWriterNode with capacity for {} vertices", initial_vertex_capacity);
}

void MeshWriterNode::set_mesh(const Kakshya::MeshData& data)
{
    if (!data.is_valid()) {
        MF_ERROR(Journal::Component::Nodes, Journal::Context::NodeProcessing,
            "MeshWriterNode::set_mesh: invalid MeshData");
        return;
    }

    const auto& vb = std::get<std::vector<uint8_t>>(data.vertex_variant);
    const auto& ib = std::get<std::vector<uint32_t>>(data.index_variant);

    const auto n = vb.size() / data.layout.stride_bytes;
    set_mesh(
        std::span { reinterpret_cast<const MeshVertex*>(vb.data()), n },
        std::span { ib.data(), ib.size() });

    m_submeshes = data.submeshes;
    m_faces = data.faces;
    mark_mesh_changed();
}

std::optional<Kakshya::MeshData> MeshWriterNode::get_mesh_data() const
{
    if (m_vertices.empty() || m_indices.empty()) {
        return std::nullopt;
    }

    auto mesh_data = Kakshya::MeshData::empty();
    Kakshya::MeshInsertion ins(mesh_data.vertex_variant, mesh_data.index_variant);
    ins.insert_flat(
        std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(m_vertices.data()),
            m_vertices.size() * sizeof(MeshVertex)),
        std::span<const uint32_t>(m_indices),
        Kakshya::VertexLayout::for_meshes(sizeof(MeshVertex)));

    const auto access = ins.build();
    if (!access) {
        return std::nullopt;
    }
    mesh_data.layout = access->layout;
    mesh_data.submeshes = m_submeshes;
    mesh_data.faces = m_faces;

    return mesh_data;
}

void MeshWriterNode::set_mesh(
    std::span<const MeshVertex> vertices,
    std::span<const uint32_t> indices)
{
    m_vertices.assign(vertices.begin(), vertices.end());
    m_indices.assign(indices.begin(), indices.end());
    m_submeshes.reset();
    m_faces.reset();
    m_needs_layout_update = true;
    mark_mesh_changed();
}

void MeshWriterNode::set_mesh_vertices(std::span<const MeshVertex> vertices)
{
    if (vertices.size() != m_vertices.size()) {
        m_submeshes.reset();
        m_faces.reset();
    }
    m_vertices.assign(vertices.begin(), vertices.end());
    m_needs_layout_update = true;
    mark_mesh_changed();
}

void MeshWriterNode::set_mesh_indices(std::span<const uint32_t> indices)
{
    m_indices.assign(indices.begin(), indices.end());
    m_submeshes.reset();
    m_faces.reset();
    mark_mesh_changed();
}

void MeshWriterNode::clear_mesh()
{
    m_vertices.clear();
    m_indices.clear();
    m_submeshes.reset();
    m_faces.reset();
    m_needs_layout_update = true;
    mark_mesh_changed();
}

void MeshWriterNode::mark_mesh_changed()
{
    m_mesh_dirty = true;
    m_vertex_data_dirty = true;
    m_mesh_revision.fetch_add(1, std::memory_order_acq_rel);
}

Portal::Graphics::PrimitiveTopology MeshWriterNode::get_primitive_topology() const
{
    return Portal::Graphics::PrimitiveTopology::TRIANGLE_LIST;
}

void MeshWriterNode::compute_frame()
{
    if (!m_mesh_dirty) {
        return;
    }

    if (m_vertices.empty()) {
        resize_vertex_buffer(0, false);
        set_indices(std::span<const uint32_t> {});
    } else {
        set_vertices<MeshVertex>(std::span { m_vertices.data(), m_vertices.size() });
        set_indices(std::span { m_indices.data(), m_indices.size() });
    }

    auto layout = Kakshya::VertexLayout::for_meshes(sizeof(MeshVertex));
    layout.vertex_count = static_cast<uint32_t>(m_vertices.size());
    set_vertex_layout(layout);

    m_mesh_dirty = false;

    MF_TRACE(Journal::Component::Nodes, Journal::Context::NodeProcessing,
        "MeshWriterNode: uploaded {} vertices, {} indices ({} faces)",
        m_vertices.size(), m_indices.size(), m_indices.size() / 3);
}

} // namespace MayaFlux::Nodes::GpuSync
