#include "MeshNetworkProcessor.hpp"

#include "MayaFlux/Nodes/Network/MeshNetwork.hpp"
#include "MayaFlux/Nodes/Network/Operators/OperatorChain.hpp"

#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Buffers/Textures/LayerTable.hpp"
#include "MayaFlux/Registry/Service/BufferService.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Buffers {

namespace {

struct MilledMeshNetworkVertex {
    Kakshya::MeshVertex mesh;
    float slot_low;
    float slot_high;
};

static_assert(sizeof(MilledMeshNetworkVertex) == sizeof(Kakshya::MeshVertex) + 2 * sizeof(float));

Kakshya::VertexLayout milled_mesh_network_layout()
{
    auto layout = Kakshya::VertexLayout::for_meshes(sizeof(MilledMeshNetworkVertex));
    layout.attributes.push_back({
        .component_modality = Kakshya::DataModality::SCALAR_F32,
        .offset_in_vertex = static_cast<uint32_t>(sizeof(Kakshya::MeshVertex)),
        .name = "slot_index_low"
    });
    layout.attributes.push_back({
        .component_modality = Kakshya::DataModality::SCALAR_F32,
        .offset_in_vertex = static_cast<uint32_t>(sizeof(Kakshya::MeshVertex) + sizeof(float)),
        .name = "slot_index_high"
    });
    return layout;
}

} // namespace

MeshNetworkProcessor::MeshNetworkProcessor(
    std::shared_ptr<Nodes::Network::MeshNetwork> network)
    : m_network(std::move(network))
{
    m_processing_token = ProcessingToken::GRAPHICS_BACKEND;
    initialize_buffer_service();
}

void MeshNetworkProcessor::set_milling_slot_attribute(bool enabled)
{
    if (m_milling_slot_attribute == enabled)
        return;

    m_milling_slot_attribute = enabled;
    m_force_full_upload = true;
    for (auto& slot : m_network->slots())
        slot.dirty = true;
}

// =============================================================================
// on_attach
// =============================================================================

void MeshNetworkProcessor::on_attach(const std::shared_ptr<Buffer>& buffer)
{
    if (!m_network || m_network->slot_count() == 0) {
        MF_WARN(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "MeshNetworkProcessor attached to empty network");
        return;
    }

    auto vk_buf = std::dynamic_pointer_cast<VKBuffer>(buffer);
    if (!vk_buf) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "MeshNetworkProcessor: attached buffer is not a VKBuffer");
        return;
    }

    m_network->ensure_sorted();

    ensure_initialized(vk_buf);

    allocate_gpu_buffers(vk_buf);
    upload_combined(vk_buf);
    link_index_resources(vk_buf);
    if (!m_model_aggregate.empty() && !m_slot_index_aggregate.empty()) {
        allocate_ssbo_buffers();
        upload_ssbos();
        push_ssbo_bindings(vk_buf);
    }
    clear_slot_dirty_flags();
    m_force_full_upload = false;

    MF_INFO(Journal::Component::Buffers, Journal::Context::BufferProcessing,
        "MeshNetworkProcessor: initialised — {} slots, {} bytes vertex, {} indices",
        m_network->slot_count(),
        m_vertex_aggregate.size(),
        m_index_aggregate.size());
}

void MeshNetworkProcessor::on_detach(const std::shared_ptr<Buffer>& /*buffer*/)
{
    m_gpu_index_buffer.reset();
    m_vertex_staging.reset();
    m_index_staging.reset();
    if (m_model_arena) {
        m_model_arena->release();
    }
    if (m_slot_index_arena) {
        m_slot_index_arena->release();
    }
    m_model_arena.reset();
    m_slot_index_arena.reset();
    if (m_entry_arena) {
        m_entry_arena->release();
    }
    m_entry_arena.reset();
}

// =============================================================================
// processing_function
// =============================================================================

void MeshNetworkProcessor::processing_function(const std::shared_ptr<Buffer>& buffer)
{
    if (!m_network)
        return;

    m_network->ensure_sorted();

    auto vk_buf = std::dynamic_pointer_cast<VKBuffer>(buffer);
    if (!vk_buf)
        return;

    if (!any_slot_dirty() && !demands_vertex_restore())
        return;

    if (needs_full_upload()) {
        upload_combined(vk_buf);
        link_index_resources(vk_buf);
        clear_slot_dirty_flags();
        m_force_full_upload = false;

        if (!m_model_arena || !m_model_arena->is_initialized()
            || !m_slot_index_arena || !m_slot_index_arena->is_initialized())
            allocate_ssbo_buffers();

        upload_ssbos();
        push_ssbo_bindings(vk_buf);

        MF_RT_TRACE(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "MeshNetworkProcessor: re-uploaded {} bytes vertex, {} indices",
            m_vertex_aggregate.size(), m_index_aggregate.size());
        return;
    }

    collect_model_matrices(m_model_scratch);
    const bool reassigned = collect_slot_entries();
    clear_slot_dirty_flags();
    const bool moved = m_model_scratch != m_model_aggregate;
    if (!moved && !reassigned)
        return;

    if (moved) {
        m_model_aggregate = m_model_scratch;
        upload_model_matrices();
    }
    if (reassigned) {
        upload_slot_entries();
    }
    push_ssbo_bindings(vk_buf);
    vk_buf->mark_content_dirty();

    MF_RT_TRACE(Journal::Component::Buffers, Journal::Context::BufferProcessing,
        "MeshNetworkProcessor: re-uploaded the data of {} slots", m_model_aggregate.size());
}

void MeshNetworkProcessor::enable_extra_uvs(const std::shared_ptr<VKBuffer>& buffer)
{
    m_extra_uvs = true;
    m_uv_aggregate.clear();
    m_network->ensure_sorted();
    refresh_extra_uvs(buffer);
}

void MeshNetworkProcessor::refresh_extra_uvs(const std::shared_ptr<VKBuffer>& buffer)
{
    if (!m_extra_uvs)
        return;

    std::vector<LayerTable::UvPart> parts;
    for (const uint32_t index : m_network->sorted_indices()) {
        const auto& slot = m_network->slots()[index];
        if (slot.node)
            parts.emplace_back(slot.node->get_mesh_vertices(), slot.vertex_sets.get());
    }
    auto stream = LayerTable::pack_extra_uvs(parts);
    if (stream == m_uv_aggregate)
        return;

    m_uv_aggregate = std::move(stream);
    LayerTable::upload_extra_uvs(buffer, m_uv_aggregate);
}

void MeshNetworkProcessor::enable_slot_entries(const std::shared_ptr<VKBuffer>& buffer)
{
    m_slot_entries = true;
    m_network->ensure_sorted();
    collect_slot_entries();
    upload_slot_entries();
    push_ssbo_bindings(buffer);
}

bool MeshNetworkProcessor::collect_slot_entries()
{
    if (!m_slot_entries)
        return false;

    m_entry_scratch.clear();
    const auto& slots = m_network->slots();
    for (uint32_t idx : m_network->sorted_indices()) {
        if (slots[idx].node)
            m_entry_scratch.push_back(slots[idx].entry);
    }
    if (m_entry_scratch == m_entry_aggregate)
        return false;

    m_entry_aggregate = m_entry_scratch;
    return true;
}

void MeshNetworkProcessor::upload_slot_entries()
{
    if (m_entry_aggregate.empty())
        return;

    constexpr auto usage = Portal::Graphics::BufferUsageHint::HOST_STORAGE;
    const size_t bytes = m_entry_aggregate.size() * sizeof(uint32_t);

    if (!m_entry_arena) {
        m_entry_arena = std::make_shared<Portal::Graphics::SlotArena>();
        m_entry_arena->initialize(bytes, usage, 3);
    } else if (bytes > m_entry_arena->slot_bytes()) {
        m_entry_arena->initialize(bytes * 3 / 2, usage, 3);
    }
    if (!m_entry_arena->is_initialized())
        return;

    m_entry_slot = m_entry_arena->acquire();
    m_entry_arena->write(m_entry_slot, m_entry_aggregate.data(), bytes);
}

// =============================================================================
// Private helpers
// =============================================================================

void MeshNetworkProcessor::allocate_gpu_buffers(
    const std::shared_ptr<VKBuffer>& vertex_buf)
{
    const size_t v_bytes = total_vertex_bytes();
    const size_t i_bytes = total_index_count() * sizeof(uint32_t);

    if (v_bytes == 0 || i_bytes == 0) {
        MF_WARN(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "MeshNetworkProcessor::allocate_gpu_buffers: network has no geometry");
        return;
    }

    if (!vertex_buf->is_host_visible())
        m_vertex_staging = create_staging_buffer(v_bytes);

    m_gpu_index_buffer = std::make_shared<VKBuffer>(
        i_bytes, VKBuffer::Usage::INDEX, Kakshya::DataModality::UNKNOWN);
    m_buffer_service->initialize_buffer(m_gpu_index_buffer);
    m_index_staging = create_staging_buffer(i_bytes);

    MF_DEBUG(Journal::Component::Buffers, Journal::Context::BufferProcessing,
        "MeshNetworkProcessor: allocated vertex ({} bytes) + index ({} bytes)",
        v_bytes, i_bytes);
}

void MeshNetworkProcessor::upload_combined(
    const std::shared_ptr<VKBuffer>& vertex_buf)
{
    const auto& slots = m_network->slots();
    const auto& order = m_network->sorted_indices();

    m_vertex_aggregate.clear();
    m_index_aggregate.clear();
    m_model_aggregate.clear();
    m_slot_index_aggregate.clear();
    m_uploaded_nodes.clear();

    uint32_t running_vertex_count = 0;

    for (uint32_t idx : order) {
        const auto& slot = slots[idx];
        if (!slot.node)
            continue;

        m_uploaded_nodes.push_back(slot.node);

        const auto& verts = slot.node->get_mesh_vertices();
        const auto& indices = slot.node->get_mesh_indices();

        if (m_geometry_observer) {
            m_geometry_observer(idx, verts);
        }

        if (m_milling_slot_attribute) {
            const auto slot_id = static_cast<uint32_t>(m_model_aggregate.size());
            const float slot_low = static_cast<float>(slot_id & 0xFFFFU);
            const float slot_high = static_cast<float>(slot_id >> 16U);
            for (const auto& vertex : verts) {
                const MilledMeshNetworkVertex packed { vertex, slot_low, slot_high };
                const auto* bytes = reinterpret_cast<const uint8_t*>(&packed);
                m_vertex_aggregate.insert(
                    m_vertex_aggregate.end(), bytes, bytes + sizeof(packed));
            }
        } else {
            const size_t v_bytes = verts.size() * sizeof(Kakshya::MeshVertex);
            const auto* v_src = reinterpret_cast<const uint8_t*>(verts.data());
            m_vertex_aggregate.insert(m_vertex_aggregate.end(), v_src, v_src + v_bytes);
        }

        for (uint32_t i : indices)
            m_index_aggregate.push_back(i + running_vertex_count);

        m_model_aggregate.push_back(slot.visible ? slot.world_transform : glm::mat4(0.0F));

        const auto sorted_slot_pos = static_cast<uint32_t>(m_model_aggregate.size() - 1);
        m_slot_index_aggregate.insert(
            m_slot_index_aggregate.end(), verts.size(), sorted_slot_pos);

        running_vertex_count += static_cast<uint32_t>(verts.size());
    }

    if (m_vertex_aggregate.empty())
        return;

    refresh_extra_uvs(vertex_buf);

    const size_t v_required = m_vertex_aggregate.size();
    if (v_required > vertex_buf->get_size_bytes()) {
        const auto new_size = static_cast<size_t>(
            static_cast<float>(v_required) * 1.5F);
        vertex_buf->resize(new_size, false);
        if (m_vertex_staging)
            m_vertex_staging->resize(new_size, false);
    }
    if (m_vertex_staging && v_required > m_vertex_staging->get_size_bytes())
        m_vertex_staging->resize(v_required, false);

    upload_to_gpu(
        m_vertex_aggregate.data(),
        v_required,
        vertex_buf,
        vertex_buf->is_host_visible() ? nullptr : m_vertex_staging);

    const size_t i_required = m_index_aggregate.size() * sizeof(uint32_t);
    if (m_gpu_index_buffer && i_required > m_gpu_index_buffer->get_size_bytes()) {
        const auto new_size = static_cast<size_t>(
            static_cast<float>(i_required) * 1.5F);
        m_gpu_index_buffer->resize(new_size, false);
        if (m_index_staging)
            m_index_staging->resize(new_size, false);
    }

    if (m_gpu_index_buffer && !m_index_aggregate.empty()) {
        upload_to_gpu(
            m_index_aggregate.data(),
            i_required,
            m_gpu_index_buffer,
            m_index_staging);
    }

    if (m_milling_slot_attribute) {
        auto layout = milled_mesh_network_layout();
        layout.vertex_count = running_vertex_count;
        vertex_buf->set_vertex_layout(layout);
    } else for (uint32_t idx : order) {
        const auto& slot = slots[idx];
        if (slot.node && slot.node->get_mesh_vertex_count() > 0) {
            if (auto layout = slot.node->get_vertex_layout()) {
                layout->vertex_count = running_vertex_count;
                vertex_buf->set_vertex_layout(*layout);
            }
            break;
        }
    }
}

void MeshNetworkProcessor::link_index_resources(
    const std::shared_ptr<VKBuffer>& vertex_buf)
{
    if (!m_gpu_index_buffer)
        return;

    vertex_buf->set_index_resources(
        m_gpu_index_buffer->get_buffer(),
        m_gpu_index_buffer->get_buffer_resources().memory,
        m_index_aggregate.size() * sizeof(uint32_t));
}

bool MeshNetworkProcessor::any_slot_dirty() const
{
    return std::ranges::any_of(m_network->slots(), [](const auto& slot) {
        return slot.dirty || (slot.node && slot.node->needs_gpu_update());
    });
}

bool MeshNetworkProcessor::demands_vertex_restore() const
{
    if (const auto* primary = m_network->get_operator(); primary && primary->demands_full_vertex_restore())
        return true;

    const auto chain = m_network->get_operator_chain();
    return chain && std::ranges::any_of(chain->operators(), [](const auto& op) {
        return op && op->demands_full_vertex_restore();
    });
}

bool MeshNetworkProcessor::needs_full_upload() const
{
    if (m_force_full_upload || demands_vertex_restore())
        return true;

    const auto& slots = m_network->slots();
    size_t position = 0;
    for (uint32_t idx : m_network->sorted_indices()) {
        const auto& node = slots[idx].node;
        if (!node)
            continue;
        if (node->needs_gpu_update())
            return true;
        if (position >= m_uploaded_nodes.size() || m_uploaded_nodes[position] != node)
            return true;
        ++position;
    }
    return position != m_uploaded_nodes.size();
}

void MeshNetworkProcessor::collect_model_matrices(std::vector<glm::mat4>& out) const
{
    out.clear();
    const auto& slots = m_network->slots();
    for (uint32_t idx : m_network->sorted_indices()) {
        if (slots[idx].node)
            out.push_back(slots[idx].visible ? slots[idx].world_transform : glm::mat4(0.0F));
    }
}

void MeshNetworkProcessor::clear_slot_dirty_flags()
{
    for (auto& slot : m_network->slots()) {
        slot.dirty = false;
        if (slot.node)
            slot.node->clear_gpu_update_flag();
    }
}

size_t MeshNetworkProcessor::total_vertex_bytes() const
{
    size_t total = 0;
    for (const auto& slot : m_network->slots()) {
        if (slot.node) {
            const auto stride = sizeof(Kakshya::MeshVertex)
                + (m_milling_slot_attribute ? 2 * sizeof(float) : 0);
            total += slot.node->get_mesh_vertex_count() * stride;
        }
    }
    return total;
}

size_t MeshNetworkProcessor::total_index_count() const
{
    size_t total = 0;
    for (const auto& slot : m_network->slots()) {
        if (slot.node)
            total += slot.node->get_mesh_indices().size();
    }
    return total;
}

void MeshNetworkProcessor::allocate_ssbo_buffers()
{
    const size_t model_bytes = m_model_aggregate.size() * sizeof(glm::mat4);
    const size_t slot_index_bytes = m_slot_index_aggregate.size() * sizeof(uint32_t);

    if (model_bytes == 0 || slot_index_bytes == 0) {
        MF_WARN(Journal::Component::Buffers, Journal::Context::BufferProcessing, "MeshNetworkProcessor::allocate_ssbo_buffers: aggregates empty at alloc time");
        return;
    }

    constexpr auto usage = Portal::Graphics::BufferUsageHint::HOST_STORAGE;

    m_model_arena = std::make_shared<Portal::Graphics::SlotArena>();
    m_model_arena->initialize(model_bytes, usage, 3);

    m_slot_index_arena = std::make_shared<Portal::Graphics::SlotArena>();
    m_slot_index_arena->initialize(slot_index_bytes, usage, 3);
}

void MeshNetworkProcessor::upload_ssbos()
{
    if (m_model_aggregate.empty() || !m_model_arena || !m_model_arena->is_initialized()
        || !m_slot_index_arena || !m_slot_index_arena->is_initialized())
        return;

    constexpr auto usage = Portal::Graphics::BufferUsageHint::HOST_STORAGE;
    const size_t model_bytes = m_model_aggregate.size() * sizeof(glm::mat4);
    const size_t slot_index_bytes = m_slot_index_aggregate.size() * sizeof(uint32_t);

    if (model_bytes > m_model_arena->slot_bytes()) {
        m_model_arena->initialize(model_bytes * 3 / 2, usage, 3);
    }
    if (slot_index_bytes > m_slot_index_arena->slot_bytes()) {
        m_slot_index_arena->initialize(slot_index_bytes * 3 / 2, usage, 3);
    }

    m_model_slot = m_model_arena->acquire();
    m_model_arena->write(m_model_slot, m_model_aggregate.data(), model_bytes);

    m_slot_index_slot = m_slot_index_arena->acquire();
    m_slot_index_arena->write(m_slot_index_slot, m_slot_index_aggregate.data(), slot_index_bytes);

    collect_slot_entries();
    upload_slot_entries();
}

void MeshNetworkProcessor::upload_model_matrices()
{
    if (m_model_aggregate.empty() || !m_model_arena || !m_model_arena->is_initialized())
        return;

    const size_t model_bytes = m_model_aggregate.size() * sizeof(glm::mat4);
    if (model_bytes > m_model_arena->slot_bytes())
        return;

    m_model_slot = m_model_arena->acquire();
    m_model_arena->write(m_model_slot, m_model_aggregate.data(), model_bytes);
}

void MeshNetworkProcessor::push_ssbo_bindings(const std::shared_ptr<VKBuffer>& buffer)
{
    if (!m_model_arena || !m_model_arena->is_initialized())
        return;

    auto& bindings = buffer->get_engine_context().ssbo_bindings;

    auto push = [&](uint32_t binding_idx, const std::shared_ptr<Portal::Graphics::SlotArena>& arena, size_t slot) {
        Portal::Graphics::DescriptorBindingInfo info;
        info.set = 0;
        info.binding = binding_idx;
        info.type = vk::DescriptorType::eStorageBuffer;
        info.buffer_info = arena->info(slot);
        info.arena = arena;
        info.slot = slot;

        auto it = std::ranges::find_if(bindings, [&](const auto& b) {
            return b.set == info.set && b.binding == info.binding;
        });
        if (it != bindings.end()) {
            *it = info;
        } else {
            bindings.push_back(info);
        }
    };

    push(1, m_model_arena, m_model_slot);
    if (m_slot_index_arena && m_slot_index_arena->is_initialized()) {
        push(2, m_slot_index_arena, m_slot_index_slot);
    }
    if (m_entry_arena && m_entry_arena->is_initialized()) {
        push(LayerTable::k_entries_binding, m_entry_arena, m_entry_slot);
    }
}

} // namespace MayaFlux::Buffers
