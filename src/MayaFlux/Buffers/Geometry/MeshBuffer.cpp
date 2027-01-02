#include "MeshBuffer.hpp"

#include "MeshProcessor.hpp"

#include "MayaFlux/Kakshya/NDData/MeshInsertion.hpp"
#include "MayaFlux/Nodes/Graphics/MeshWriterNode.hpp"

#include "MayaFlux/Buffers/BufferProcessingChain.hpp"
#include "MayaFlux/Buffers/Network/SpatialFieldWiring.hpp"
#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Buffers/Shaders/SkinProcessor.hpp"
#include "MayaFlux/Buffers/Textures/LayerTable.hpp"
#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"
#include "MayaFlux/Registry/BackendRegistry.hpp"
#include "MayaFlux/Registry/Service/BufferService.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Nodes/Network/Operators/GpuFieldOperator.hpp"
#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"
#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"

namespace MayaFlux::Buffers {

namespace {

    /** The specialization constant of the alpha below which the textured mesh shaders discard. */
    constexpr uint32_t k_alpha_cutoff_constant = 15;


    Portal::Graphics::ShaderFile layered_mesh_fragment(const Portal::Graphics::ShaderFile& named)
    {
        if (named.empty() || named == "triangle.frag.spv" || named == "mesh_textured.frag.spv") {
            return "mesh_layered.frag.spv";
        }
        if (named == "triangle_lit.frag.spv" || named == "mesh_textured_lit.frag.spv") {
            return "mesh_layered_lit.frag.spv";
        }
        return named;
    }

    size_t initial_vertex_bytes(size_t bytes)
    {
        return std::max(bytes, sizeof(Kakshya::MeshVertex));
    }

}

// =============================================================================
// Construction
// =============================================================================

MeshBuffer::MeshBuffer(Kakshya::MeshData data)
    : StateFieldBuffer(
          [&data]() -> size_t {
              const auto* vb = std::get_if<std::vector<uint8_t>>(
                  &data.vertex_variant);
              return initial_vertex_bytes(vb ? vb->size() : 0);
          }(),
          Usage::VERTEX,
          Kakshya::DataModality::VERTEX_POSITIONS_3D)
    , m_mesh_data(std::move(data))
{
    if (!m_mesh_data.is_valid()) {
        MF_DEBUG(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer constructed without geometry; nothing is drawn until a frame or mesh arrives");
    }

    RenderConfig defaults;
    defaults.vertex_shader = "triangle.vert.spv";
    defaults.topology = Portal::Graphics::PrimitiveTopology::TRIANGLE_LIST;
    set_default_render_config(defaults);

    MF_INFO(Journal::Component::Buffers, Journal::Context::Init,
        "MeshBuffer: {} vertices, {} indices ({} faces), stride {} bytes",
        m_mesh_data.vertex_count(),
        get_index_count(),
        m_mesh_data.face_count(),
        m_mesh_data.layout.stride_bytes);
}

MeshBuffer::MeshBuffer(std::shared_ptr<Nodes::GpuSync::MeshWriterNode> node)
    : StateFieldBuffer(
          initial_vertex_bytes(node ? node->get_mesh_vertex_count() * sizeof(Kakshya::MeshVertex) : 0),
          Usage::VERTEX,
          Kakshya::DataModality::VERTEX_POSITIONS_3D)
    , m_node(std::move(node))
{
    if (m_node) {
        auto data = Kakshya::MeshData::empty();
        const auto verts = m_node->get_mesh_vertices();
        const auto indices = m_node->get_mesh_indices();

        Kakshya::MeshInsertion ins(data.vertex_variant, data.index_variant);
        ins.insert_flat(
            std::span<const uint8_t>(
                reinterpret_cast<const uint8_t*>(verts.data()),
                verts.size() * sizeof(Kakshya::MeshVertex)),
            std::span<const uint32_t>(indices),
            Kakshya::VertexLayout::for_meshes(sizeof(Kakshya::MeshVertex)));
        data.layout = Kakshya::VertexLayout::for_meshes(sizeof(Kakshya::MeshVertex));
        data.layout.vertex_count = static_cast<uint32_t>(verts.size());
        m_mesh_data = std::move(data);
    }

    RenderConfig defaults;
    defaults.vertex_shader = "triangle.vert.spv";
    defaults.topology = Portal::Graphics::PrimitiveTopology::TRIANGLE_LIST;
    set_default_render_config(defaults);
}

// =============================================================================
// setup_processors
// =============================================================================

void MeshBuffer::setup_processors(ProcessingToken token)
{
    m_mesh_processor = std::make_shared<MeshProcessor>();
    m_mesh_processor->set_processing_token(token);
    set_default_processor(m_mesh_processor);

    auto chain = get_processing_chain();
    if (!chain) {
        chain = std::make_shared<BufferProcessingChain>();
        set_processing_chain(chain);
    }
    chain->set_preferred_token(token);

    MF_DEBUG(Journal::Component::Buffers, Journal::Context::Init,
        "MeshBuffer::setup_processors with token {}",
        static_cast<int>(token));
}

// =============================================================================
// setup_rendering
// =============================================================================

void MeshBuffer::setup_rendering(const RenderConfig& config)
{
    if (!config.vertex_shader.empty()) {
        m_render_config.vertex_shader = config.vertex_shader;
    }
    if (!config.fragment_shader.empty()) {
        m_render_config.fragment_shader = config.fragment_shader;
    }
    if (!config.default_texture_binding.empty()) {
        m_render_config.default_texture_binding = config.default_texture_binding;
    }

    if (!m_render_config.default_texture_binding.empty()
        && m_diffuse_binding != m_render_config.default_texture_binding) {
        m_diffuse_binding = m_render_config.default_texture_binding;
    }

    m_render_config.default_sampler = config.default_sampler;
    m_render_config.target_window = config.target_window;
    m_render_config.target_images = config.target_images;
    m_render_config.depth_test = config.depth_test;
    m_render_config.depth_write = config.depth_write;
    m_render_config.view_pinned = config.view_pinned;
    m_render_config.draw_band = config.draw_band;
    m_render_config.cull_mode = config.cull_mode;
    m_render_config.scissor = config.scissor;
    m_render_config.draw_priority = config.draw_priority;
    m_render_config.topology = Portal::Graphics::PrimitiveTopology::TRIANGLE_LIST;
    m_render_config.polygon_mode = config.polygon_mode;
    m_render_config.triangulate = config.triangulate;
    m_render_config.triangulate |= Portal::Graphics::needs_triangulation(
        m_render_config.topology, m_render_config.polygon_mode);

    if (!config.additional_textures.empty()) {
        for (const auto& entry : config.additional_textures) {
            m_render_config.additional_textures.push_back(entry);
        }
    }

    adopt_default_table();

    const bool layered = m_layer_table != nullptr;
    const bool textured = !layered
        && (m_diffuse_texture != nullptr
            || !m_render_config.default_texture_binding.empty());

    if (textured && m_render_config.default_texture_binding.empty()) {
        m_render_config.default_texture_binding = m_diffuse_binding;
    }

    if (layered && m_render_config.vertex_shader == "triangle.vert.spv") {
        m_render_config.vertex_shader = "mesh_layered.vert.spv";
    }

    if (layered) {
        m_render_config.fragment_shader = layered_mesh_fragment(m_render_config.fragment_shader);
    } else if (m_render_config.fragment_shader.empty()) {
        m_render_config.fragment_shader = textured
            ? "mesh_textured.frag.spv"
            : "triangle.frag.spv";
    }

    ShaderConfig sc { m_render_config.vertex_shader };

    if (textured && !m_render_config.default_texture_binding.empty()) {
        sc.bindings[m_render_config.default_texture_binding] = ShaderBinding(
            0, 1, vk::DescriptorType::eCombinedImageSampler);
    }

    const uint32_t additional_start = textured ? 2 : 1;
    uint32_t binding_index = additional_start;
    for (const auto& entry : m_render_config.additional_textures) {
        sc.bindings[entry.name] = ShaderBinding(
            0, binding_index++, vk::DescriptorType::eCombinedImageSampler);
    }

    if (layered) {
        m_layer_table->declare_bindings(sc);
        sc.bindings["slotEntries"] = ShaderBinding(
            0, LayerTable::k_entries_binding, vk::DescriptorType::eStorageBuffer);
    }

    wire_skin_pass();
    wire_field_pass();

    const bool transparent = layered ? m_layer_table->blends() : m_diffuse_blends;
    if (transparent && textured) {
        sc.specialization_constants[k_alpha_cutoff_constant] = std::bit_cast<uint32_t>(0.0F);
    }

    apply_render_config(m_render_config, sc);
    m_render_processor->set_transparent(transparent);
    m_render_processor->set_transmitting(layered && m_layer_table->transmits());
    if (!m_render_config.depth_test) {
        m_render_processor->enable_depth_test(Portal::Graphics::CompareOp::LESS_OR_EQUAL);
    }

    if (layered && m_render_config.triangulate) {
        auto mill_spec = m_render_processor->get_mill_spec();
        mill_spec.record_sources = true;
        m_render_processor->set_mill_spec(mill_spec);
    }

    if (m_render_config.triangulate
        && m_render_config.polygon_mode == Portal::Graphics::PolygonMode::POINT) {
        auto mill_spec = m_render_processor->get_mill_spec();
        mill_spec.use_vertex_extent = false;
        m_render_processor->set_mill_spec(mill_spec);
    }

    if (layered) {
        bind_layer_table();
    } else if (m_diffuse_texture && !m_render_config.default_texture_binding.empty()) {
        m_render_processor->bind_texture({ .name = m_render_config.default_texture_binding,
            .image = m_diffuse_texture,
            .sampler = m_render_config.default_sampler ? m_render_config.default_sampler : m_diffuse_sampler });
    }

    for (const auto& entry : m_render_config.additional_textures) {
        m_render_processor->bind_texture(entry);
    }

    get_processing_chain()->add_final_processor(
        m_render_processor,
        shared_from_this());

    MF_INFO(Journal::Component::Buffers, Journal::Context::Init,
        "MeshBuffer::setup_rendering: vert={} frag={} textured={}",
        m_render_config.vertex_shader,
        m_render_config.fragment_shader,
        textured);
}

MeshBuffer::~MeshBuffer()
{
    Portal::Graphics::get_texture_manager().release_image(m_diffuse_texture);
    for (auto& slot : get_buffer_resources().back_buffers) {
        retire_slot(slot);
    }

    if (m_layer_entry_buffer && m_layer_entry_buffer->is_initialized()) {
        if (const auto service = Registry::BackendRegistry::instance().get_service<Registry::Service::BufferService>()) {
            service->retire_buffer(m_layer_entry_buffer);
        }
    }
}

// =============================================================================
// Layer table
// =============================================================================

void MeshBuffer::set_layer_table(const std::shared_ptr<LayerTable>& table, uint32_t entry)
{
    if (m_render_processor) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer::set_layer_table: rendering is already set up, so the table is not taken");
        return;
    }
    m_layer_table = table;
    m_layer_entry.store(entry, std::memory_order_relaxed);
}

void MeshBuffer::set_default_layer_table(const std::shared_ptr<LayerTable>& table, uint32_t entry)
{
    if (m_render_processor) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer::set_default_layer_table: rendering is already set up, so the table is not taken");
        return;
    }
    m_default_table = table;
    m_layer_entry.store(entry, std::memory_order_relaxed);
}

void MeshBuffer::adopt_default_table()
{
    const auto table = std::exchange(m_default_table, nullptr);
    if (!table || m_layer_table || m_diffuse_texture) {
        return;
    }

    const auto& vertex = m_render_config.vertex_shader;
    const auto& fragment = m_render_config.fragment_shader;
    const bool own_vertex = !vertex.empty() && vertex != "triangle.vert.spv" && vertex != "mesh_layered.vert.spv";
    const bool own_fragment = !fragment.empty()
        && layered_mesh_fragment(fragment) == fragment
        && fragment != "mesh_layered.frag.spv" && fragment != "mesh_layered_lit.frag.spv";

    if (!own_vertex && !own_fragment && m_render_config.default_texture_binding.empty()) {
        m_layer_table = table;
        return;
    }

    m_diffuse_blends = table->blends(m_layer_entry.load(std::memory_order_relaxed));
    m_diffuse_sampler = table->sampler_of(m_layer_entry.load(std::memory_order_relaxed), 0);
    if (const auto colour = table->copy_image(m_layer_entry.load(std::memory_order_relaxed), 0)) {
        const auto binding = m_diffuse_binding;
        bind_diffuse_texture(colour, binding);
        Portal::Graphics::get_texture_manager().release_image(colour);
    }
}

void MeshBuffer::set_layer_entry(uint32_t entry)
{
    m_layer_entry.store(entry, std::memory_order_relaxed);
    write_layer_entry();
    mark_content_dirty();
}

void MeshBuffer::write_layer_entry()
{
    if (!m_layer_entry_buffer) {
        return;
    }
    if (auto* mapped = m_layer_entry_buffer->get_mapped_ptr()) {
        const uint32_t entry = m_layer_entry.load(std::memory_order_relaxed);
        std::memcpy(mapped, &entry, sizeof(entry));
    }
}

void MeshBuffer::bind_layer_table()
{
    const auto service = Registry::BackendRegistry::instance().get_service<Registry::Service::BufferService>();
    if (!service) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer: no buffer service, so the layer table is not bound");
        return;
    }

    if (!m_layer_entry_buffer) {
        auto entry_buffer = std::make_shared<VKBuffer>(
            sizeof(glm::uvec4), VKBuffer::Usage::HOST_STORAGE, Kakshya::DataModality::UNKNOWN);
        service->initialize_buffer(entry_buffer);
        m_layer_entry_buffer = std::move(entry_buffer);
    }
    write_layer_entry();

    m_layer_table->bind_arrays(m_render_processor, m_render_config.default_sampler);

    const auto& bytes = std::get<std::vector<uint8_t>>(m_mesh_data.vertex_variant);
    const bool whole = m_mesh_data.layout.stride_bytes == sizeof(Kakshya::MeshVertex);
    const LayerTable::UvPart part {
        std::span(reinterpret_cast<const Kakshya::MeshVertex*>(bytes.data()),
            whole ? bytes.size() / sizeof(Kakshya::MeshVertex) : 0),
        m_vertex_sets.get()
    };
    LayerTable::upload_extra_uvs(std::dynamic_pointer_cast<VKBuffer>(shared_from_this()),
        LayerTable::pack_extra_uvs({ &part, 1 }));

    Portal::Graphics::DescriptorBindingInfo info;
    info.set = 0;
    info.binding = LayerTable::k_entries_binding;
    info.type = vk::DescriptorType::eStorageBuffer;
    info.buffer_info = vk::DescriptorBufferInfo {
        m_layer_entry_buffer->get_buffer(), 0, m_layer_entry_buffer->get_size_bytes()
    };

    auto& bindings = get_engine_context().ssbo_bindings;
    const auto held = std::ranges::find_if(bindings, [](const auto& binding) {
        return binding.set == 0 && binding.binding == LayerTable::k_entries_binding;
    });
    if (held != bindings.end()) {
        *held = info;
    } else {
        bindings.push_back(info);
    }
}

// =============================================================================
// bind_diffuse_texture
// =============================================================================

void MeshBuffer::bind_diffuse_texture(
    std::shared_ptr<Core::VKImage> image,
    std::string_view binding_name)
{
    auto& loom = Portal::Graphics::get_texture_manager();
    loom.retain_image(image);
    loom.release_image(m_diffuse_texture);
    m_diffuse_texture = std::move(image);
    m_diffuse_binding = std::string(binding_name);

    if (m_render_processor) {
        if (m_render_config.default_texture_binding == m_diffuse_binding) {
            m_render_processor->bind_texture({ .name = m_diffuse_binding, .image = m_diffuse_texture });
        } else {
            MF_WARN(Journal::Component::Buffers, Journal::Context::BufferProcessing,
                "MeshBuffer::bind_diffuse_texture: pipeline was created without "
                "binding '{}' — call before setup_rendering() for correct results",
                m_diffuse_binding);
        }
    }
}

// =============================================================================
// Mutation
// =============================================================================

void MeshBuffer::set_vertex_data(std::span<const uint8_t> bytes)
{
    if (m_mesh_data.layout.stride_bytes > 0
        && bytes.size() % m_mesh_data.layout.stride_bytes != 0) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "MeshBuffer::set_vertex_data: byte count {} not a multiple of stride {}",
            bytes.size(), m_mesh_data.layout.stride_bytes);
        return;
    }

    const uint32_t previous_count = m_mesh_data.vertex_count();
    m_mesh_data.vertex_variant = std::vector<uint8_t>(bytes.begin(), bytes.end());
    m_mesh_data.layout.vertex_count = m_mesh_data.layout.stride_bytes > 0
        ? static_cast<uint32_t>(bytes.size() / m_mesh_data.layout.stride_bytes)
        : 0;
    if (m_mesh_data.layout.vertex_count != previous_count) {
        m_mesh_data.faces.reset();
    }

    m_vertices_dirty.store(true, std::memory_order_release);
    m_rest_dirty.store(true, std::memory_order_release);
}

void MeshBuffer::set_index_data(std::span<const uint32_t> indices)
{
    if (indices.size() % 3 != 0) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "MeshBuffer::set_index_data: index count {} is not a multiple of 3",
            indices.size());
        return;
    }

    m_mesh_data.index_variant = std::vector<uint32_t>(indices.begin(), indices.end());
    m_mesh_data.faces.reset();
    m_indices_dirty.store(true, std::memory_order_release);
}

void MeshBuffer::update_skin_rest()
{
    if (!m_skin_processor) {
        return;
    }
    if (const auto* bytes = std::get_if<std::vector<uint8_t>>(&m_mesh_data.vertex_variant)) {
        m_skin_processor->set_rest(*bytes);
    }
}

void MeshBuffer::set_mesh_data(Kakshya::MeshData data)
{
    m_mesh_data = std::move(data);
    m_vertices_dirty.store(true, std::memory_order_release);
    m_indices_dirty.store(true, std::memory_order_release);
    m_rest_dirty.store(true, std::memory_order_release);
}

// =============================================================================
// Replay and field pass
// =============================================================================

void MeshBuffer::write_frame(std::shared_ptr<const Kakshya::MeshData> frame)
{
    m_pending.publish(std::move(frame));
}

std::shared_ptr<const Kakshya::MeshData> MeshBuffer::current_frame() const
{
    if (auto held = m_pending.read()) {
        return *held;
    }
    return nullptr;
}

void MeshBuffer::set_skin(std::shared_ptr<const Kakshya::MeshSkin> skin, std::vector<glm::mat4> palette)
{
    if (m_render_processor) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer::set_skin: rendering is already set up, the skin pass is wired there");
        return;
    }
    m_skin = std::move(skin);
    m_initial_palette = std::move(palette);
}

void MeshBuffer::set_vertex_sets(std::shared_ptr<const Kakshya::MeshAssemblyVertexSets> sets)
{
    if (m_render_processor) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer::set_vertex_sets: rendering is already set up, the sets are read there");
        return;
    }
    m_vertex_sets = std::move(sets);
}

void MeshBuffer::set_morphs(std::shared_ptr<const Kakshya::MeshMorphTargets> morphs)
{
    if (m_render_processor) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer::set_morphs: rendering is already set up, the morph pass is wired there");
        return;
    }
    m_morphs = std::move(morphs);
}

bool MeshBuffer::set_morph_weights(std::vector<float> weights)
{
    const auto processor = m_skin_processor;
    return processor && processor->set_morph_weights(std::move(weights));
}

bool MeshBuffer::set_palette(std::vector<glm::mat4> palette)
{
    const auto processor = m_skin_processor;
    return processor && processor->set_palette(std::move(palette));
}

std::vector<glm::mat4> MeshBuffer::get_palette() const
{
    return m_skin_processor ? m_skin_processor->get_palette() : m_initial_palette;
}

std::vector<float> MeshBuffer::get_morph_weights() const
{
    if (m_skin_processor) {
        return m_skin_processor->get_morph_weights();
    }

    std::vector<float> weights;
    if (m_morphs) {
        weights.reserve(m_morphs->size());
        for (const auto& [name, shape] : *m_morphs) {
            weights.push_back(shape.empty() ? 0.0F : shape.front().weight);
        }
    }
    return weights;
}

void MeshBuffer::wire_skin_pass()
{
    if (!m_skin && !m_morphs) {
        return;
    }

    const auto* bytes = std::get_if<std::vector<uint8_t>>(&m_mesh_data.vertex_variant);
    const size_t record_bytes = m_mesh_data.layout.stride_bytes > 0
        ? m_mesh_data.layout.stride_bytes
        : sizeof(Kakshya::MeshVertex);
    if (!bytes || record_bytes != sizeof(Kakshya::MeshVertex)) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer: the skin pass needs MeshVertex records as bytes, so no skin pass is wired");
        return;
    }

    try {
        m_skin_processor = std::make_shared<SkinProcessor>(m_skin, std::span<const uint8_t>(*bytes), std::string {}, m_morphs);
    } catch (const std::invalid_argument& e) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer: the skin or morph targets do not fit the mesh, so no skin pass is wired: {}", e.what());
        return;
    }

    if (!m_initial_palette.empty() && !m_skin_processor->set_palette(std::move(m_initial_palette))) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer: the starting palette does not have one matrix for each joint, so it is ignored");
    }

    get_processing_chain()->add_processor(m_skin_processor, shared_from_this());

    MF_INFO(Journal::Component::Buffers, Journal::Context::Init,
        "MeshBuffer: skin pass wired, {} joints, {} morph targets",
        m_skin ? m_skin->joint_count() : 0, m_morphs ? m_morphs->size() : 0);
}

void MeshBuffer::set_field_operator(std::shared_ptr<Nodes::Network::GpuFieldOperator> field_op)
{
    if (m_render_processor) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer::set_field_operator: rendering is already set up, the field pass is wired there");
        return;
    }
    m_field_op = std::move(field_op);
}

bool MeshBuffer::restores_vertices() const
{
    if (!m_field_wired || !m_field_op || !m_field_op->demands_full_vertex_restore()) {
        return false;
    }
    if (!m_skin_processor || !m_skin_processor->is_active()) {
        return true;
    }

    using Kinesis::FieldTarget;
    constexpr auto deformed = FieldTarget::POSITION | FieldTarget::NORMAL | FieldTarget::TANGENT;
    return any_flag(m_field_op->bound_targets() & ~deformed);
}

void MeshBuffer::wire_field_pass()
{
    if (!m_field_op) {
        return;
    }

    const size_t record_bytes = m_mesh_data.layout.stride_bytes > 0
        ? m_mesh_data.layout.stride_bytes
        : sizeof(Kakshya::MeshVertex);

    if (m_field_op->get_layout().stride_bytes != record_bytes) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer: the field operator's layout is {} bytes per vertex, the buffer's "
            "records are {}; no field pass is wired",
            m_field_op->get_layout().stride_bytes, record_bytes);
        return;
    }

    if (wants_spatial_stages(m_field_op->get_field_config())) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init,
            "MeshBuffer: the hash, claim, density and population stages are not wired for a "
            "MeshBuffer; only the field pass is");
    }

    wire_field_stages(
        std::dynamic_pointer_cast<StateFieldBuffer>(shared_from_this()),
        m_field_op, std::nullopt, {}, nullptr);
    m_field_wired = true;

    MF_INFO(Journal::Component::Buffers, Journal::Context::Init,
        "MeshBuffer: field pass wired, {} bound fields, {} bytes per vertex",
        m_field_op->binding_count(), record_bytes);
}

} // namespace MayaFlux::Buffers
