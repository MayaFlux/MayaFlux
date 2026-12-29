#include "NetworkGeometryBuffer.hpp"

#include "GeometryRenderSetup.hpp"

#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"

#include "MayaFlux/Buffers/BufferProcessingChain.hpp"
#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Nodes/Network/Operators/GraphicsOperator.hpp"
#include "MayaFlux/Nodes/Network/PointCloudNetwork.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Registry/BackendRegistry.hpp"
#include "MayaFlux/Registry/Service/BufferService.hpp"
#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"

namespace MayaFlux::Buffers {

NetworkGeometryBuffer::NetworkGeometryBuffer(
    std::shared_ptr<Nodes::Network::NodeNetwork> network,
    const std::string& binding_name,
    float over_allocate_factor)
    : StateFieldBuffer(
          calculate_buffer_size(network, over_allocate_factor),
          Usage::VERTEX,
          Kakshya::DataModality::VERTEX_POSITIONS_3D)
    , m_network(std::move(network))
    , m_binding_name(binding_name)
{
    if (!m_network) {
        error<std::invalid_argument>(
            Journal::Component::Buffers,
            Journal::Context::Init,
            std::source_location::current(),
            "Cannot create NetworkGeometryBuffer with null NodeNetwork");
    }

    MF_INFO(Journal::Component::Buffers, Journal::Context::Init,
        "Created NetworkGeometryBuffer '{}' for {} nodes ({} bytes estimated)",
        m_binding_name,
        m_network->get_node_count(),
        get_size_bytes());
}

void NetworkGeometryBuffer::setup_processors(ProcessingToken token)
{
    auto self = std::dynamic_pointer_cast<NetworkGeometryBuffer>(shared_from_this());

    m_processor = std::make_shared<NetworkGeometryProcessor>();
    m_processor->set_processing_token(token);
    m_processor->bind_network(
        m_binding_name,
        m_network,
        self);

    set_default_processor(m_processor);

    auto chain = get_processing_chain();
    if (!chain) {
        chain = std::make_shared<BufferProcessingChain>();
        set_processing_chain(chain);
    }
    chain->set_preferred_token(token);

    MF_DEBUG(Journal::Component::Buffers, Journal::Context::Init,
        "Setup NetworkGeometryProcessor for '{}' with token {}",
        m_binding_name, static_cast<int>(token));

    wire_field_operators();
}

void NetworkGeometryBuffer::setup_rendering(const RenderConfig& config)
{
    using Portal::Graphics::PrimitiveTopology;

    std::vector<Portal::Graphics::DrawRun> draw_runs;
    std::vector<PrimitiveTopology> run_topologies;
    if (auto* graphics_op = dynamic_cast<Nodes::Network::GraphicsOperator*>(
            m_network->get_operator())) {
        draw_runs = graphics_op->topology_runs();
        for (const auto& run : draw_runs)
            run_topologies.push_back(run.topology);
    }

    auto requested = config;
    if (const auto cloud = std::dynamic_pointer_cast<Nodes::Network::PointCloudNetwork>(m_network)) {
        requested.unit_extents = requested.unit_extents.value_or(cloud->has_unit_extents());
    }
    const auto resolved_config = resolve_geometry_render_config(requested, run_topologies);

    apply_render_config(resolved_config, ShaderConfig { resolved_config.vertex_shader });
    tune_mill(m_render_processor, resolved_config);

    get_processing_chain()->add_processor(m_render_processor, shared_from_this());

    set_default_render_config(resolved_config);
    m_applied_runs.clear();
    update_render_runs(std::move(draw_runs));
}

uint32_t NetworkGeometryBuffer::get_vertex_count() const
{
    if (!m_network) {
        return 0;
    }

    auto* operator_ptr = m_network->get_operator();
    if (operator_ptr) {
        auto* graphics_op = dynamic_cast<Nodes::Network::GraphicsOperator*>(operator_ptr);
        if (graphics_op) {
            return static_cast<uint32_t>(graphics_op->get_vertex_count());
        }
    }

    return static_cast<uint32_t>(m_network->get_node_count());
}

uint32_t NetworkGeometryBuffer::get_record_count() const
{
    const uint32_t vertices = get_vertex_count();
    const auto* graphics_op = m_network
        ? dynamic_cast<const Nodes::Network::GraphicsOperator*>(m_network->get_operator())
        : nullptr;
    const bool points = graphics_op
        && graphics_op->declared_topology().value_or(Portal::Graphics::PrimitiveTopology::POINT_LIST)
            == Portal::Graphics::PrimitiveTopology::POINT_LIST;
    return points && has_state("mutation_alive")
        ? std::max(vertices, static_cast<uint32_t>(get_state_bytes("mutation_alive") / sizeof(uint32_t)))
        : vertices;
}

namespace {

    /** @brief Whether two id lists agree when the shorter one is read as ending in zeros. */
    bool same_ids(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b)
    {
        const size_t common = std::min(a.size(), b.size());
        const auto zero = [](uint32_t id) { return id == 0U; };

        return std::equal(a.begin(), a.begin() + static_cast<std::ptrdiff_t>(common), b.begin())
            && std::all_of(a.begin() + static_cast<std::ptrdiff_t>(common), a.end(), zero)
            && std::all_of(b.begin() + static_cast<std::ptrdiff_t>(common), b.end(), zero);
    }

    /**
     * @brief Copy @p ids into a device local slot in queue order, without waiting.
     *
     * The copy follows earlier compute work and later dispatches see it.
     */
    void copy_in_queue_order(
        const VKBufferResources::GenerationSlot& slot,
        const std::vector<uint32_t>& ids,
        std::shared_ptr<VKBuffer>& staging)
    {
        auto* service = Registry::BackendRegistry::instance()
                            .get_service<Registry::Service::BufferService>();
        if (!service || !service->execute_async || !service->flush_range) {
            error<std::runtime_error>(
                Journal::Component::Buffers,
                Journal::Context::BufferProcessing,
                std::source_location::current(),
                "NetworkGeometryBuffer requires a valid buffer service");
        }

        const size_t bytes = ids.size() * sizeof(uint32_t);
        if (!staging || staging->get_size_bytes() < bytes) {
            staging = create_staging_buffer(bytes);
        }

        staging->await_use();
        std::memcpy(staging->get_mapped_ptr(), ids.data(), bytes);
        service->flush_range(staging->get_buffer_resources().memory, 0, bytes);

        const vk::Buffer source = staging->get_buffer();
        const vk::Buffer destination = slot.buffer;
        const auto [timeline, value] = service->execute_async(
            [source, destination, bytes](void* handle) {
                vk::CommandBuffer cmd(static_cast<VkCommandBuffer>(handle));
                const vk::BufferCopy region { 0, 0, static_cast<vk::DeviceSize>(bytes) };
                cmd.copyBuffer(source, destination, 1, &region);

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
            },
            { staging });
        staging->note_use(timeline, value);
    }

} // namespace

size_t NetworkGeometryBuffer::calculate_buffer_size(
    const std::shared_ptr<Nodes::Network::NodeNetwork>& network,
    float over_allocate_factor)
{
    if (!network) {
        return 0;
    }

    size_t node_count = network->get_node_count();
    if (node_count == 0) {
        MF_WARN(Journal::Component::Buffers, Journal::Context::BufferManagement,
            "NodeNetwork has zero nodes. Buffer will be created with minimum size.");
        return 4096;
    }

    size_t base_size = 0;

    if (auto* operator_ptr = network->get_operator()) {
        if (auto graphics_op = dynamic_cast<Nodes::Network::GraphicsOperator*>(operator_ptr)) {
            size_t vertex_count = graphics_op->get_vertex_count();
            auto layout = graphics_op->get_vertex_layout();

            if (vertex_count > 0 && layout.stride_bytes > 0) {
                base_size = vertex_count * layout.stride_bytes;

                MF_DEBUG(Journal::Component::Buffers, Journal::Context::BufferManagement,
                    "Network geometry buffer sizing: {} vertices × {} bytes = {} bytes (operator: {})",
                    vertex_count, layout.stride_bytes, base_size, operator_ptr->get_type_name());
            }
        }
    }

    if (base_size == 0) {
        size_t vertex_size = sizeof(Kakshya::PointVertex);
        base_size = node_count * vertex_size;

        MF_DEBUG(Journal::Component::Buffers, Journal::Context::BufferManagement,
            "Network geometry buffer fallback sizing: {} nodes × {} bytes = {} bytes",
            node_count, vertex_size, base_size);
    }

    auto allocated_size = static_cast<size_t>(
        static_cast<float>(base_size) * over_allocate_factor);

    if (over_allocate_factor > 1.0F) {
        MF_DEBUG(Journal::Component::Buffers, Journal::Context::BufferManagement,
            "Over-allocated by {}x: {} → {} bytes",
            over_allocate_factor, base_size, allocated_size);
    }

    return allocated_size;
}

void NetworkGeometryBuffer::add_chain_operator_rendering(const RenderConfig& config)
{
    const auto resolved_config = resolve_geometry_render_config(config, {});
    auto self = std::dynamic_pointer_cast<VKBuffer>(shared_from_this());

    std::shared_ptr<RenderProcessor> render;
    apply_render_config(render, resolved_config, ShaderConfig { resolved_config.vertex_shader });
    tune_mill(render, resolved_config);

    get_processing_chain()->add_processor(render, shared_from_this());
    render->set_buffer_vertex_layout(self, Kakshya::VertexLayout::for_lines());
    render->set_vertex_range(0, 0);

    m_chain_render_processors.push_back({ .render_processor = render });

    MF_DEBUG(Journal::Component::Buffers, Journal::Context::Init,
        "Added chain render processor #{} to NetworkGeometryBuffer",
        m_chain_render_processors.size());
}

std::shared_ptr<RenderProcessor> NetworkGeometryBuffer::get_chain_render_processor(size_t index) const
{
    if (index >= m_chain_render_processors.size())
        return nullptr;
    return m_chain_render_processors[index].render_processor;
}

void NetworkGeometryBuffer::update_chain_render_range(
    size_t index,
    uint32_t vertex_offset,
    uint32_t vertex_count,
    const std::optional<Kakshya::VertexLayout>& layout,
    std::vector<Portal::Graphics::DrawRun> runs)
{
    if (index == 0) {
        if (m_render_processor) {
            m_render_processor->set_vertex_range(vertex_offset, vertex_count);
            update_render_runs(std::move(runs));
        }
        return;
    }

    const size_t ci = index - 1;
    if (ci >= m_chain_render_processors.size())
        return;

    auto& entry = m_chain_render_processors[ci];
    entry.vertex_offset = vertex_offset;
    entry.vertex_count = vertex_count;
    entry.render_processor->set_vertex_range(vertex_offset, vertex_count);
    entry.render_processor->set_runs(std::move(runs));

    if (layout) {
        auto self = std::dynamic_pointer_cast<VKBuffer>(shared_from_this());
        entry.render_processor->set_buffer_vertex_layout(self, *layout);
    }
}

void NetworkGeometryBuffer::update_render_runs(std::vector<Portal::Graphics::DrawRun> runs)
{
    apply_draw_runs(m_render_processor, get_render_config(), m_applied_runs, std::move(runs));
}

//-----------------------------------------------------------------------------
// Auxiliary state
//-----------------------------------------------------------------------------

bool NetworkGeometryBuffer::ensure_cluster_ids()
{
    auto* graphics_op = m_network
        ? dynamic_cast<Nodes::Network::GraphicsOperator*>(m_network->get_operator())
        : nullptr;
    if (!graphics_op) {
        return has_state("hash_cluster_id");
    }

    const size_t vertex_count = graphics_op->get_vertex_count();
    const bool declared = has_state("hash_cluster_id");
    if (declared && !m_cluster_ids) {
        return true;
    }
    if (!declared && vertex_count == 0) {
        return false;
    }

    auto cluster_ids = graphics_op->build_cluster_ids();
    if (cluster_ids.size() != vertex_count) {
        cluster_ids.assign(vertex_count, 0U);
    }

    bool fresh = false;
    if (!declared) {
        if (!declare_state("hash_cluster_id", vertex_count, sizeof(uint32_t), false)) {
            return false;
        }
        fresh = true;
    } else if (vertex_count > get_state_bytes("hash_cluster_id") / sizeof(uint32_t)) {
        const size_t stride = graphics_op->get_vertex_layout().stride_bytes;
        const size_t room = std::max<size_t>(vertex_count, stride > 0 ? get_size_bytes() / stride : 0);
        fresh = grow_state("hash_cluster_id", room);
    }

    if (!fresh && same_ids(cluster_ids, *m_cluster_ids)) {
        m_cluster_ids = std::move(cluster_ids);
        return true;
    }

    const size_t entries = get_state_bytes("hash_cluster_id") / sizeof(uint32_t);
    const size_t written = fresh
        ? entries
        : std::min(entries, std::max(cluster_ids.size(), m_cluster_ids->size()));
    m_cluster_ids = std::move(cluster_ids);

    std::vector<uint32_t> upload = *m_cluster_ids;
    upload.resize(written, 0U);
    copy_in_queue_order(write_state_slot("hash_cluster_id"), upload, m_cluster_staging);

    return true;
}

} // namespace MayaFlux::Buffers
