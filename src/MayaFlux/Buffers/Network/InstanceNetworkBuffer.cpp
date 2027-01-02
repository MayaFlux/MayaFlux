#include "InstanceNetworkBuffer.hpp"

#include "MayaFlux/Buffers/BufferProcessingChain.hpp"
#include "MayaFlux/Buffers/Shaders/RefineProcessor.hpp"
#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Buffers/Textures/LayerTable.hpp"
#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Nodes/Network/InstanceNetwork.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Semantic/MeshAssemblyParts.hpp"
#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"
#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"

namespace MayaFlux::Buffers {

namespace {

    Portal::Graphics::ShaderFile layered_instance_fragment(const Portal::Graphics::ShaderFile& named)
    {
        if (named.empty() || named == "triangle.frag.spv" || named == "instance_textured.frag.spv") {
            return "instance_layered.frag.spv";
        }
        if (named == "instance_lit.frag.spv" || named == "instance_textured_lit.frag.spv") {
            return "instance_layered_lit.frag.spv";
        }
        return named;
    }

}

// =============================================================================
// Construction
// =============================================================================

InstanceNetworkBuffer::InstanceNetworkBuffer(
    std::shared_ptr<Nodes::Network::InstanceNetwork> network,
    float over_allocate_factor)
    : StateFieldBuffer(
          estimate_vertex_bytes(network, over_allocate_factor),
          Usage::VERTEX,
          Kakshya::DataModality::VERTEX_POSITIONS_3D)
    , m_network(std::move(network))
{
    if (!m_network) {
        error<std::invalid_argument>(
            Journal::Component::Buffers, Journal::Context::Init,
            std::source_location::current(),
            "InstanceNetworkBuffer: null InstanceNetwork");
    }

    const auto& slots = m_network->slots();
    const Portal::Graphics::PrimitiveTopology topo
        = (!slots.empty() && slots[0].node)
        ? slots[0].node->get_primitive_topology()
        : Portal::Graphics::PrimitiveTopology::TRIANGLE_LIST;

    RenderConfig defaults;
    defaults.topology = topo;
    set_default_render_config(defaults);
    m_render_config = defaults;

    MF_INFO(Journal::Component::Buffers, Journal::Context::Init,
        "InstanceNetworkBuffer: {} slots, {} bytes estimated",
        m_network->slot_count(), get_size_bytes());
}

// =============================================================================
// setup_processors
// =============================================================================

void InstanceNetworkBuffer::setup_processors(ProcessingToken token)
{
    m_ssbo_processor = std::make_shared<InstanceSSBOProcessor>(m_network);
    m_ssbo_processor->set_processing_token(token);
    set_default_processor(m_ssbo_processor);

    auto chain = get_processing_chain();
    if (!chain) {
        chain = std::make_shared<BufferProcessingChain>();
        set_processing_chain(chain);
    }
    chain->set_preferred_token(token);

    MF_DEBUG(Journal::Component::Buffers, Journal::Context::Init,
        "InstanceNetworkBuffer::setup_processors with token {}",
        static_cast<int>(token));
}

// =============================================================================
// setup_rendering
// =============================================================================

void InstanceNetworkBuffer::setup_rendering(const RenderConfig& config)
{
    if (!config.vertex_shader.empty())
        m_render_config.vertex_shader = config.vertex_shader;
    if (!config.fragment_shader.empty())
        m_render_config.fragment_shader = config.fragment_shader;

    m_render_config.default_sampler = config.default_sampler;
    m_render_config.target_window = config.target_window;
    m_render_config.target_images = config.target_images;
    m_render_config.depth_test = config.depth_test;
    m_render_config.depth_write = config.depth_write;
    m_render_config.view_pinned = config.view_pinned;
    m_render_config.draw_band = config.draw_band;
    m_render_config.scissor = config.scissor;
    m_render_config.draw_priority = config.draw_priority;
    m_render_config.polygon_mode = config.polygon_mode;
    m_render_config.cull_mode = config.cull_mode;
    m_render_config.triangulate = config.triangulate;
    m_render_config.unit_extents = config.unit_extents.value_or(m_network->has_unit_extents());

    for (const auto& entry : config.additional_textures)
        m_render_config.additional_textures.push_back(entry);

    const auto topology_draws_triangles = m_render_config.topology != Portal::Graphics::PrimitiveTopology::POINT_LIST
        && m_render_config.topology != Portal::Graphics::PrimitiveTopology::LINE_LIST
        && m_render_config.topology != Portal::Graphics::PrimitiveTopology::LINE_STRIP;
    const bool layered = m_layer_table != nullptr;
    const bool layered_triangles = layered && topology_draws_triangles;
    const bool layered_sparse = layered && !topology_draws_triangles;
    const bool textured = !layered && !m_instance_textures.empty() && topology_draws_triangles;
    if (!m_instance_textures.empty() && !topology_draws_triangles) {
        MF_WARN(Journal::Component::Buffers, Journal::Context::Init,
            "InstanceNetworkBuffer::setup_rendering: instance textures are ignored for a point or line template");
    }

    const bool layered_lines = layered_sparse
        && m_render_config.topology != Portal::Graphics::PrimitiveTopology::POINT_LIST;
    m_render_config.triangulate |= layered_lines || m_render_config.unit_extents.value_or(false)
        || Portal::Graphics::needs_triangulation(m_render_config.topology, m_render_config.polygon_mode);
    if (m_render_config.triangulate)
        m_render_config.geometry_shader.clear();

    const auto& slots = m_network->slots();
    const bool deformed = !slots.empty() && (slots[0].skin || slots[0].morphs) && topology_draws_triangles;
    switch (m_render_config.topology) {
        case Portal::Graphics::PrimitiveTopology::POINT_LIST:
            if (m_render_config.vertex_shader.empty())
                m_render_config.vertex_shader = "instance_point.vert.spv";
            if (m_render_config.fragment_shader.empty())
                m_render_config.fragment_shader = "point.frag.spv";
            break;

        case Portal::Graphics::PrimitiveTopology::LINE_LIST:
        case Portal::Graphics::PrimitiveTopology::LINE_STRIP:
            if (m_render_config.vertex_shader.empty())
                m_render_config.vertex_shader = "instance_line.vert.spv";
            if (m_render_config.fragment_shader.empty())
                m_render_config.fragment_shader = "line.frag.spv";
            if (!m_render_config.triangulate && m_render_config.geometry_shader.empty())
                m_render_config.geometry_shader = "line.geom.spv";
            break;

        default:
            if (m_render_config.vertex_shader.empty())
                m_render_config.vertex_shader = deformed ? "instance_skinned.vert.spv" : "instance.vert.spv";
            if (layered_triangles) {
                m_render_config.fragment_shader = layered_instance_fragment(m_render_config.fragment_shader);
            } else if (m_render_config.fragment_shader.empty()) {
                m_render_config.fragment_shader = textured
                    ? "instance_textured.frag.spv" : "triangle.frag.spv";
            }
            break;
    }

    if (layered_sparse) {
        if (m_render_config.vertex_shader == "instance_point.vert.spv"
            || m_render_config.vertex_shader == "instance_line.vert.spv") {
            m_render_config.vertex_shader = "instance_point_line_layered.vert.spv";
        }
        if (m_render_config.fragment_shader == "point.frag.spv"
            || m_render_config.fragment_shader == "line.frag.spv") {
            m_render_config.fragment_shader = "instance_point_line_layered.frag.spv";
        }
    }

    if (layered_triangles) {
        if (m_render_config.vertex_shader == "instance.vert.spv") {
            m_render_config.vertex_shader = "instance_layered.vert.spv";
        } else if (m_render_config.vertex_shader == "instance_skinned.vert.spv") {
            m_render_config.vertex_shader = "instance_skinned_layered.vert.spv";
        }
    }

    ShaderConfig sc { m_render_config.vertex_shader };
    sc.bindings["instanceTransforms"] = ShaderBinding(
        0, InstanceSSBOProcessor::k_transform_ssbo_binding,
        vk::DescriptorType::eStorageBuffer);

    sc.bindings["instancePayload"] = ShaderBinding(
        0, InstanceSSBOProcessor::k_payload_ssbo_binding,
        vk::DescriptorType::eStorageBuffer);

    if (m_render_config.vertex_shader == "instance_skinned.vert.spv"
        || m_render_config.vertex_shader == "instance_skinned_layered.vert.spv") {
        sc.bindings["skinInfluences"] = ShaderBinding(0, InstanceSSBOProcessor::k_influence_ssbo_binding, vk::DescriptorType::eStorageBuffer);
        sc.bindings["morphDeltas"] = ShaderBinding(0, InstanceSSBOProcessor::k_delta_ssbo_binding, vk::DescriptorType::eStorageBuffer);
        sc.bindings["skinPalettes"] = ShaderBinding(0, InstanceSSBOProcessor::k_palette_ssbo_binding, vk::DescriptorType::eStorageBuffer);
        sc.bindings["morphWeights"] = ShaderBinding(0, InstanceSSBOProcessor::k_weight_ssbo_binding, vk::DescriptorType::eStorageBuffer);
        sc.bindings["millSources"] = ShaderBinding(
            0, Portal::Graphics::PrimitiveMill::k_source_binding, vk::DescriptorType::eStorageBuffer);
    }

    const auto texture_count = static_cast<uint32_t>(m_instance_textures.size());
    if (textured) {
        sc.bindings["diffuseTex"] = ShaderBinding(
            0, 2, vk::DescriptorType::eCombinedImageSampler, texture_count);
    }

    if (layered) {
        m_layer_table->declare_bindings(sc);
    }

    uint32_t binding_idx = textured ? texture_count : 0;
    for (const auto& entry : m_render_config.additional_textures)
        sc.bindings[entry.name] = ShaderBinding(0, 2 + binding_idx++, vk::DescriptorType::eCombinedImageSampler);

    apply_render_config(m_render_config, sc);
    m_render_processor->set_instance_count(static_cast<uint32_t>(m_network->slot_count()));
    m_render_processor->set_transparent(layered && m_layer_table->blends());
    m_render_processor->set_transmitting(layered_triangles && m_layer_table->transmits());
    if (!m_render_config.depth_test) {
        m_render_processor->enable_depth_test(Portal::Graphics::CompareOp::LESS_OR_EQUAL);
    }

    if (m_render_config.triangulate
        && m_render_config.polygon_mode == Portal::Graphics::PolygonMode::POINT) {
        auto mill_spec = m_render_processor->get_mill_spec();
        mill_spec.use_vertex_extent = false;
        m_render_processor->set_mill_spec(mill_spec);
    }

    if (m_render_config.triangulate) {
        auto mill_spec = m_render_processor->get_mill_spec();
        mill_spec.billboard_instances = true;
        mill_spec.record_sources = layered || deformed;
        if (m_render_config.unit_extents.value_or(false)
            && m_render_config.polygon_mode != Portal::Graphics::PolygonMode::POINT) {
            mill_spec.width_scale = 1.0F;
            mill_spec.point_scale = 1.0F;
        }
        m_render_processor->set_mill_spec(mill_spec);
    }

    if (textured) {
        for (uint32_t i = 0; i < texture_count; ++i)
            m_render_processor->bind_texture({ .image = m_instance_textures[i], .binding = 2 + i });
    }

    if (layered) {
        m_layer_table->bind_arrays(m_render_processor, m_render_config.default_sampler);
        m_ssbo_processor->enable_extra_uvs(
            std::dynamic_pointer_cast<VKBuffer>(shared_from_this()), layered_sparse);
    }

    for (const auto& entry : m_render_config.additional_textures)
        m_render_processor->bind_texture(entry);

    wire_displacement();
    get_processing_chain()->add_final_processor(m_render_processor, shared_from_this());

    MF_INFO(Journal::Component::Buffers, Journal::Context::Init,
        "InstanceNetworkBuffer::setup_rendering: vert={} frag={}",
        m_render_config.vertex_shader, m_render_config.fragment_shader);
}

void InstanceNetworkBuffer::wire_displacement()
{
    const auto& slots = m_network->slots();
    if (slots.empty() || !slots[0].node || !slots[0].refinement || !slots[0].refinement->displaced()
        || slots[0].skin || slots[0].morphs) {
        return;
    }

    const auto refinement = slots[0].refinement;
    const auto records = slots[0].node->get_vertex_data();
    std::shared_ptr<DisplaceProcessor> moved;
    try {
        moved = std::make_shared<DisplaceProcessor>(nullptr, "template", refinement->tables().around,
            refinement->tables().heights, records);
    } catch (const std::invalid_argument& e) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "InstanceNetworkBuffer: the displacement does not fit the template, so it is not displaced: {}", e.what());
        return;
    }
    auto normals = std::make_shared<SurfaceNormalProcessor>(moved, "template_displaced", refinement->normal_pairs());

    get_processing_chain()->add_processor(moved, shared_from_this());
    get_processing_chain()->add_processor(normals, shared_from_this());
    m_ssbo_processor->m_template_observer = [weak = std::weak_ptr<DisplaceProcessor>(moved)](std::span<const uint8_t> uploaded) {
        if (const auto held = weak.lock()) {
            held->set_rest(uploaded);
        }
    };
}

InstanceNetworkBuffer::~InstanceNetworkBuffer()
{
    auto& loom = Portal::Graphics::get_texture_manager();
    for (const auto& image : m_instance_textures) {
        loom.release_image(image);
    }
    for (auto& slot : get_buffer_resources().back_buffers) {
        retire_slot(slot);
    }
}

void InstanceNetworkBuffer::bind_instance_textures(std::vector<std::shared_ptr<Core::VKImage>> images)
{
    auto& loom = Portal::Graphics::get_texture_manager();
    for (const auto& image : images) {
        loom.retain_image(image);
    }
    for (const auto& image : m_instance_textures) {
        loom.release_image(image);
    }
    m_instance_textures = std::move(images);

    if (m_render_processor) {
        MF_WARN(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "InstanceNetworkBuffer::bind_instance_textures: the pipeline was compiled before the "
            "textures were given; call before setup_rendering()");
    }
}

void InstanceNetworkBuffer::set_layer_table(const std::shared_ptr<LayerTable>& table)
{
    if (m_render_processor) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "InstanceNetworkBuffer::set_layer_table: rendering is already set up, so the table is not taken");
        return;
    }
    m_layer_table = table;
}

// =============================================================================
// Private
// =============================================================================

size_t InstanceNetworkBuffer::estimate_vertex_bytes(
    const std::shared_ptr<Nodes::Network::InstanceNetwork>& network,
    float factor)
{
    constexpr size_t k_min = 64L * 1024;
    if (!network || network->slot_count() == 0)
        return k_min;

    const auto& slots = network->slots();
    if (!slots[0].node)
        return k_min;

    const size_t capacity = slots[0].node->get_vertex_buffer_size_bytes();
    if (capacity == 0)
        return k_min;

    return static_cast<size_t>(static_cast<float>(capacity) * factor);
}

} // namespace MayaFlux::Buffers
