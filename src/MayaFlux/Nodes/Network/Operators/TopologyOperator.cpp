#include "TopologyOperator.hpp"
#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Nodes::Network {

//-----------------------------------------------------------------------------
// Construction
//-----------------------------------------------------------------------------

TopologyOperator::TopologyOperator(Kinesis::ProximityMode mode)
    : m_controls(declare_controls<TopologyControls>())
    , m_default_mode(mode)
{
    MF_DEBUG(Journal::Component::Nodes, Journal::Context::NodeProcessing,
        "TopologyOperator created with mode {}", static_cast<int>(mode));
}

//-----------------------------------------------------------------------------
// GraphicsOperator Interface (Simple Initialization)
//-----------------------------------------------------------------------------

void TopologyOperator::initialize(const std::vector<LineVertex>& vertices)
{
    if (vertices.empty()) {
        MF_WARN(Journal::Component::Nodes, Journal::Context::NodeProcessing,
            "Cannot initialize topology with zero vertices");
        return;
    }

    m_topologies.clear();
    add_topology(vertices, m_default_mode);

    MF_DEBUG(Journal::Component::Nodes, Journal::Context::NodeProcessing,
        "TopologyOperator initialized with {} points in 1 topology",
        vertices.size());
}

//-----------------------------------------------------------------------------
// Advanced Initialization (Multiple Topologies)
//-----------------------------------------------------------------------------

void TopologyOperator::initialize_topologies(
    const std::vector<std::vector<LineVertex>>& topologies,
    Kinesis::ProximityMode mode)
{
    for (const auto& topo : topologies) {
        add_topology(topo, mode);
    }

    MF_DEBUG(Journal::Component::Nodes, Journal::Context::NodeProcessing,
        "TopologyOperator initialized with {} topologies",
        topologies.size());
}

void TopologyOperator::add_topology(
    const std::vector<LineVertex>& vertices,
    Kinesis::ProximityMode mode)
{
    if (vertices.empty()) {
        MF_WARN(Journal::Component::Nodes, Journal::Context::NodeProcessing,
            "Cannot add topology with zero vertices");
        return;
    }

    auto topology = std::make_shared<GpuSync::TopologyGeneratorNode>(mode, true, 1024);

    topology->set_points(vertices);
    topology->compute_frame();

    uint32_t expected = 0;
    while (!m_access_token.compare_exchange_weak(expected, 1,
        std::memory_order_acquire, std::memory_order_relaxed)) {
        if (m_shutdown.load(std::memory_order_relaxed))
            return;
        expected = 0;
    }

    m_topologies.push_back(std::move(topology));

    m_access_token.store(0, std::memory_order_release);

    MF_DEBUG(Journal::Component::Nodes, Journal::Context::NodeProcessing,
        "Added topology #{} with {} points, {} connections",
        m_topologies.size(), vertices.size(),
        m_topologies.back()->get_connection_count());
}

//-----------------------------------------------------------------------------
// Processing
//-----------------------------------------------------------------------------

void TopologyOperator::apply_controls()
{
    if (const auto radius = m_controls.connection_radius.pending()) {
        for (auto& topology : m_topologies) {
            topology->set_connection_radius(static_cast<float>(*radius));
        }
    }
    if (const auto neighbors = m_controls.k_neighbors.pending()) {
        for (auto& topology : m_topologies) {
            topology->set_k_neighbors(static_cast<size_t>(*neighbors));
        }
    }
    if (const auto thickness = m_controls.line_thickness.pending()) {
        for (auto& topology : m_topologies) {
            topology->set_line_thickness(static_cast<float>(*thickness));
        }
    }
    if (const auto samples = m_controls.samples_per_segment.pending()) {
        for (auto& topology : m_topologies) {
            topology->set_samples_per_segment(static_cast<size_t>(*samples));
        }
    }
    if (const auto color = m_controls.line_color.pending<glm::vec4>()) {
        for (auto& topology : m_topologies) {
            topology->set_line_color(*color);
        }
    }
}

void TopologyOperator::process(float /*dt*/)
{
    uint32_t expected = 0;
    while (!m_access_token.compare_exchange_weak(expected, 1,
        std::memory_order_acquire, std::memory_order_relaxed)) {
        if (m_shutdown.load(std::memory_order_relaxed))
            return;
        expected = 0;
    }

    refresh_controls();
    apply_controls();

    for (auto& topology : m_topologies) {
        topology->compute_frame();
    }

    m_access_token.store(0, std::memory_order_release);
}

//-----------------------------------------------------------------------------
// GraphicsOperator Interface (Data Extraction)
//-----------------------------------------------------------------------------

std::vector<LineVertex> TopologyOperator::extract_vertices() const
{
    std::vector<LineVertex> positions;

    for (const auto& topology : m_topologies) {
        const auto points = topology->get_points();
        positions.insert(positions.end(), points.rbegin(), points.rend());
    }

    return positions;
}

std::span<const uint8_t> TopologyOperator::get_vertex_data_for_collection(uint32_t idx) const
{
    if (m_topologies.empty() || idx >= m_topologies.size()) {
        return {};
    }
    return m_topologies[idx]->get_vertex_data();
}

std::span<const uint8_t> TopologyOperator::get_vertex_data() const
{
    m_vertex_data_aggregate.clear();
    for (const auto& group : m_topologies) {
        auto span = group->get_vertex_data();
        m_vertex_data_aggregate.insert(
            m_vertex_data_aggregate.end(),
            span.begin(), span.end());
    }
    return { m_vertex_data_aggregate.data(), m_vertex_data_aggregate.size() };
}

Kakshya::VertexLayout TopologyOperator::get_vertex_layout() const
{
    if (m_topologies.empty()) {
        return {};
    }

    auto layout_opt = m_topologies[0]->get_vertex_layout();
    if (!layout_opt) {
        return {};
    }

    auto layout = *layout_opt;
    layout.vertex_count = static_cast<uint32_t>(get_vertex_count());
    return layout;
}

std::optional<Portal::Graphics::PrimitiveTopology> TopologyOperator::declared_topology() const
{
    if (m_topologies.empty()) {
        return std::nullopt;
    }
    return m_topologies[0]->get_primitive_topology();
}

size_t TopologyOperator::get_vertex_count() const
{
    size_t total = 0;
    for (const auto& topology : m_topologies) {
        total += topology->get_vertex_count();
    }
    return total;
}

bool TopologyOperator::is_vertex_data_dirty() const
{
    return std::ranges::any_of(
        m_topologies,
        [](const auto& group) { return group->needs_gpu_update(); });
}

void TopologyOperator::mark_vertex_data_clean()
{
    for (auto& topology : m_topologies) {
        topology->clear_gpu_update_flag();
    }
}

std::vector<GraphicsOperator::DirtyVertexRange> TopologyOperator::dirty_vertex_ranges() const
{
    std::vector<DirtyVertexRange> ranges;

    uint32_t offset = 0;
    uint32_t index = 0;
    for (const auto& topology : m_topologies) {
        const auto count = static_cast<uint32_t>(topology->get_vertex_count());
        if (topology->needs_gpu_update()) {
            ranges.push_back(DirtyVertexRange {
                .group_index = index,
                .vertex_offset = offset,
                .vertex_count = count });
        }
        offset += count;
        ++index;
    }

    return ranges;
}

std::vector<DrawRun> TopologyOperator::topology_runs() const
{
    std::vector<DrawRun> runs;
    uint32_t offset = 0;

    for (const auto& tp : m_topologies) {
        const auto count = static_cast<uint32_t>(tp->get_vertex_count());
        const auto topo = tp->get_primitive_topology();

        if (!runs.empty() && runs.back().topology == topo && is_concatenable_topology(topo)) {
            runs.back().vertex_count += count;
        } else {
            runs.push_back(DrawRun { .topology = topo, .vertex_offset = offset, .vertex_count = count });
        }

        offset += count;
    }

    return runs;
}

size_t TopologyOperator::get_point_count() const
{
    size_t total = 0;
    for (const auto& topology : m_topologies) {
        total += topology->get_point_count();
    }
    return total;
}

std::vector<uint32_t> TopologyOperator::build_cluster_ids() const
{
    std::vector<uint32_t> ids(get_vertex_count(), 0U);

    if (m_topologies.size() <= 1) {
        return ids;
    }

    size_t offset = 0;
    uint32_t cluster = 0;
    for (const auto& topology : m_topologies) {
        const size_t count = topology->get_vertex_count();
        for (size_t i = 0; i < count && offset + i < ids.size(); ++i) {
            ids[offset + i] = cluster;
        }
        offset += count;
        ++cluster;
    }

    return ids;
}

//-----------------------------------------------------------------------------
// Parameter Control
//-----------------------------------------------------------------------------

void TopologyOperator::set_parameter(std::string_view param, double value)
{
    settle_named_control(param);
    if (param == "connection_radius") {
        for (auto& topology : m_topologies) {
            topology->set_connection_radius(static_cast<float>(value));
        }
    } else if (param == "k_neighbors") {
        for (auto& topology : m_topologies) {
            topology->set_k_neighbors(static_cast<size_t>(value));
        }
    } else if (param == "line_thickness") {
        for (auto& topology : m_topologies) {
            topology->set_line_thickness(static_cast<float>(value));
        }
    }
}

std::optional<double> TopologyOperator::query_state(std::string_view query) const
{
    if (query == "point_count") {
        return static_cast<double>(get_point_count());
    }

    if (query == "connection_count") {
        size_t total_connections = 0;
        for (const auto& topology : m_topologies) {
            total_connections += topology->get_connection_count();
        }
        return static_cast<double>(total_connections);
    }

    if (query == "topology_count") {
        return static_cast<double>(m_topologies.size());
    }
    return std::nullopt;
}

//-----------------------------------------------------------------------------
// Topology Configuration
//-----------------------------------------------------------------------------

void TopologyOperator::set_vertices(const std::vector<LineVertex>& vertices)
{
    if (m_topologies.empty() || vertices.size() != get_point_count()) {
        initialize(vertices);
        return;
    }

    uint32_t expected = 0;
    while (!m_access_token.compare_exchange_weak(expected, 1,
        std::memory_order_acquire, std::memory_order_relaxed)) {
        if (m_shutdown.load(std::memory_order_relaxed))
            return;
        expected = 0;
    }

    auto first = vertices.begin();
    for (auto& topology : m_topologies) {
        const auto count = static_cast<std::ptrdiff_t>(topology->get_point_count());
        topology->set_points(std::vector<LineVertex>(first, first + count));
        topology->compute_frame();
        first += count;
    }

    m_access_token.store(0, std::memory_order_release);
}

void* TopologyOperator::get_data_at(size_t /*global_index*/)
{
    return nullptr;
}

void TopologyOperator::read_controls(TopologyControls& controls) const
{
    observe_shared(controls.connection_radius, m_topologies, [](const auto& one) { return static_cast<double>(one->get_connection_radius()); });
    observe_shared(controls.k_neighbors, m_topologies, [](const auto& one) { return static_cast<double>(one->get_k_neighbors()); });
    observe_shared(controls.line_thickness, m_topologies, [](const auto& one) { return static_cast<double>(one->get_line_thickness()); });
    observe_shared(controls.samples_per_segment, m_topologies, [](const auto& one) { return static_cast<double>(one->get_samples_per_segment()); });
    observe_shared(controls.line_color, m_topologies, [](const auto& one) { return one->get_line_color(); });
}

} // namespace MayaFlux::Nodes::Network
