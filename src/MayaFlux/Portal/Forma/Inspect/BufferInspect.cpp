#include "BufferInspect.hpp"

#include "Rows.hpp"

#include "MayaFlux/Buffers/BufferProcessingChain.hpp"
#include "MayaFlux/Buffers/Geometry/CompositeGeometryBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/ComputeMeshBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/GeometryBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/MeshBuffer.hpp"
#include "MayaFlux/Buffers/Network/AssembledGeometryBuffer.hpp"
#include "MayaFlux/Buffers/Network/InstanceNetworkBuffer.hpp"
#include "MayaFlux/Buffers/Network/MeshNetworkBuffer.hpp"
#include "MayaFlux/Buffers/Network/NetworkGeometryBuffer.hpp"
#include "MayaFlux/Buffers/Root/RootAudioBuffer.hpp"
#include "MayaFlux/Buffers/Root/RootGraphicsBuffer.hpp"
#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Buffers/Shaders/SDFMeshProcessor.hpp"
#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Buffers/State/VolumeGridBuffer.hpp"
#include "MayaFlux/Buffers/Textures/NodeTextureBuffer.hpp"
#include "MayaFlux/Core/Backends/Windowing/Window.hpp"
#include "MayaFlux/Kakshya/NDData/VertexAccess.hpp"
#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Nodes/Graphics/MeshWriterNode.hpp"
#include "MayaFlux/Nodes/Network/AssemblyNetwork.hpp"
#include "MayaFlux/Nodes/Network/InstanceNetwork.hpp"
#include "MayaFlux/Nodes/Network/MeshNetwork.hpp"
#include "MayaFlux/Portal/Graphics/ImageTarget.hpp"
#include "MayaFlux/Registry/BackendRegistry.hpp"
#include "MayaFlux/Registry/Service/BufferService.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    /** What runs on a buffer, as BufferManager::process_channel() and GraphicsBatchProcessor do it. */
    std::vector<std::shared_ptr<Buffers::BufferProcessor>> processors_of(const std::shared_ptr<Buffers::Buffer>& buffer)
    {
        std::vector<std::shared_ptr<Buffers::BufferProcessor>> out;
        const auto add = [&out](std::shared_ptr<Buffers::BufferProcessor> processor) {
            if (processor)
                out.push_back(std::move(processor));
        };
        add(buffer->get_default_processor());
        if (const auto chain = buffer->get_processing_chain()) {
            const bool root = std::dynamic_pointer_cast<Buffers::RootAudioBuffer>(buffer) || std::dynamic_pointer_cast<Buffers::RootGraphicsBuffer>(buffer);
            if (!root)
                add(chain->get_preprocessor(buffer));
            for (const auto& processor : chain->get_processors(buffer))
                add(processor);
            if (!root)
                add(chain->get_postprocessor(buffer));
            add(chain->get_final_processor(buffer));
        }
        return out;
    }

    // -------------------------------------------------------------------------
    // Graphics buffers
    // -------------------------------------------------------------------------

    using BufferPtr = std::shared_ptr<Buffers::VKBuffer>;
    using Filling = std::variant<std::shared_ptr<Nodes::Node>, std::shared_ptr<Nodes::Network::NodeNetwork>>;

    /** The nodes or networks whose data the default processor of a buffer uploads. */
    std::vector<Filling> filled_by(const BufferPtr& buffer)
    {
        std::vector<Filling> out;
        const auto add = [&out](const auto& source) {
            if (!source)
                return;
            if constexpr (std::derived_from<typename std::remove_cvref_t<decltype(source)>::element_type, Nodes::Node>) {
                out.emplace_back(std::shared_ptr<Nodes::Node>(source));
            } else {
                out.emplace_back(std::shared_ptr<Nodes::Network::NodeNetwork>(source));
            }
        };
        if (const auto geometry = std::dynamic_pointer_cast<Buffers::GeometryBuffer>(buffer)) {
            add(geometry->get_geometry_node());
        } else if (const auto mesh = std::dynamic_pointer_cast<Buffers::MeshBuffer>(buffer)) {
            add(mesh->get_node());
        } else if (const auto texture = std::dynamic_pointer_cast<Buffers::NodeTextureBuffer>(buffer)) {
            add(texture->get_texture_node());
        } else if (const auto points = std::dynamic_pointer_cast<Buffers::NetworkGeometryBuffer>(buffer)) {
            add(points->get_network());
        } else if (const auto meshes = std::dynamic_pointer_cast<Buffers::MeshNetworkBuffer>(buffer)) {
            add(meshes->get_network());
        } else if (const auto instances = std::dynamic_pointer_cast<Buffers::InstanceNetworkBuffer>(buffer)) {
            add(instances->get_network());
        } else if (const auto assembled = std::dynamic_pointer_cast<Buffers::AssembledGeometryBuffer>(buffer)) {
            add(assembled->get_network());
        } else if (const auto composite = std::dynamic_pointer_cast<Buffers::CompositeGeometryBuffer>(buffer)) {
            if (const auto processor = composite->get_composite_processor()) {
                for (const auto& collection : processor->get_collections())
                    add(collection.node);
            }
        }
        return out;
    }

    /** Whether the vertices of a buffer are to be read from it, since nothing that fills it has them as they are. */
    bool has_vertices_of_its_own(const BufferPtr& buffer, const std::vector<Filling>& filling)
    {
        if (std::dynamic_pointer_cast<Buffers::RootGraphicsBuffer>(buffer))
            return false;
        return filling.empty()
            || std::dynamic_pointer_cast<Buffers::MeshNetworkBuffer>(buffer)
            || std::dynamic_pointer_cast<Buffers::InstanceNetworkBuffer>(buffer)
            || std::ranges::any_of(processors_of(buffer), [](const auto& processor) {
                   return std::dynamic_pointer_cast<Buffers::ComputeProcessor>(processor) != nullptr;
               });
    }

    /** The layout with as many vertices as are in use, where the buffer has room for more. */
    std::optional<Kakshya::VertexLayout> layout_of(const BufferPtr& buffer)
    {
        auto layout = buffer->get_vertex_layout();
        if (!layout || layout->stride_bytes == 0)
            return std::nullopt;
        if (const auto extracted = std::dynamic_pointer_cast<Buffers::ComputeMeshBuffer>(buffer)) {
            layout->vertex_count = extracted->get_extracted_vertex_count().value_or(0);
        } else if (const auto volume = std::dynamic_pointer_cast<Buffers::VolumeGridBuffer>(buffer)) {
            const auto surface = volume->mesh_processor();
            layout->vertex_count = surface ? surface->extracted_vertex_count().value_or(0) : 0;
        }
        layout->vertex_count = static_cast<uint32_t>(std::min<size_t>(layout->vertex_count, buffer->get_size() / layout->stride_bytes));
        return layout;
    }

    /** Whether each record begins with a Kakshya::Vertex. */
    bool begins_with_vertex(const Kakshya::VertexLayout& layout)
    {
        using Kakshya::Vertex;
        constexpr std::array offsets { offsetof(Vertex, position), offsetof(Vertex, color), offsetof(Vertex, scalar),
            offsetof(Vertex, uv), offsetof(Vertex, normal), offsetof(Vertex, tangent), offsetof(Vertex, group) };
        return layout.stride_bytes >= sizeof(Vertex) && std::ranges::all_of(layout.attributes, [&offsets](const auto& attribute) {
            return attribute.offset_in_vertex >= sizeof(Vertex) || std::ranges::contains(offsets, attribute.offset_in_vertex);
        });
    }

    /** Vertices of a buffer copied from the device. What was asked for is given once its copy is done, and nothing is waited for. */
    class DeviceVertices {
    public:
        explicit DeviceVertices(const BufferPtr& buffer)
            : m_buffer(buffer)
        {
        }

        DeviceVertices(const DeviceVertices&) = delete;
        DeviceVertices& operator=(const DeviceVertices&) = delete;
        DeviceVertices(DeviceVertices&&) = delete;
        DeviceVertices& operator=(DeviceVertices&&) = delete;

        ~DeviceVertices()
        {
            Buffers::resolve_transfer(m_transfer);
            retire_staging();
        }

        std::optional<Kakshya::VertexAccess> read(size_t first, size_t count)
        {
            const auto buffer = m_buffer.lock();
            auto layout = buffer ? layout_of(buffer) : std::nullopt;
            if (!layout || !begins_with_vertex(*layout))
                return std::nullopt;

            const size_t stride = layout->stride_bytes;
            const size_t from = std::min<size_t>(first, layout->vertex_count);
            const size_t wanted = std::min(count, layout->vertex_count - from);
            layout->stride_bytes = sizeof(Kakshya::Vertex);
            Kakshya::VertexAccess out { .layout = std::move(*layout), .conversion_buffer = {} };
            if (wanted == 0)
                return out;

            take();
            const bool here = from >= m_first && from + wanted <= m_first + m_held.size();
            if (!m_transfer && (!here || ++m_reads >= k_reads_a_copy))
                start(buffer, from, wanted, stride);
            if (!here)
                return out;

            const auto bytes = std::as_bytes(std::span(m_held).subspan(from - m_first, wanted));
            out.conversion_buffer.assign(bytes.begin(), bytes.end());
            out.data_ptr = out.conversion_buffer.data();
            out.byte_count = out.conversion_buffer.size();
            return out;
        }

    private:
        static constexpr uint32_t k_reads_a_copy = 10;

        static Registry::Service::BufferService* service()
        {
            return Registry::BackendRegistry::instance().get_service<Registry::Service::BufferService>();
        }

        void retire_staging()
        {
            if (auto* buffers = service(); buffers && m_staging)
                buffers->retire_buffer(m_staging);
            m_staging.reset();
        }

        void start(const BufferPtr& buffer, size_t first, size_t count, size_t stride)
        {
            auto* buffers = service();
            if (!buffers || !buffer->is_initialized() || !Buffers::is_transfer_source(buffer))
                return;
            const size_t bytes = count * stride;
            if (!m_staging || m_staging->get_size() < bytes) {
                retire_staging();
                m_staging = Buffers::create_staging_buffer(bytes);
            }
            m_transfer = buffers->copy_buffer_fenced(static_cast<void*>(buffer->get_buffer()),
                static_cast<void*>(m_staging->get_buffer()), bytes, first * stride, 0);
            m_copying = { .first = first, .count = count, .stride = stride };
            m_reads = 0;
        }

        /** Keep what a finished copy brought, each record cut to its Vertex. */
        void take()
        {
            if (!m_transfer || !Buffers::transfer_complete(m_transfer))
                return;
            std::vector<std::byte> records(m_copying.count * m_copying.stride);
            Buffers::resolve_back_buffer_read(m_transfer, {}, records.data(), records.size(), m_staging);
            m_first = m_copying.first;
            m_held.resize(m_copying.count);
            for (size_t i = 0; i < m_held.size(); ++i)
                std::memcpy(&m_held[i], records.data() + i * m_copying.stride, sizeof(Kakshya::Vertex));
        }

        struct Stretch {
            size_t first {};
            size_t count {};
            size_t stride {};
        };

        std::weak_ptr<Buffers::VKBuffer> m_buffer;
        std::shared_ptr<Buffers::VKBuffer> m_staging;
        Buffers::TransferHandle m_transfer;
        Stretch m_copying;
        std::vector<Kakshya::Vertex> m_held;
        size_t m_first {};
        uint32_t m_reads {};
    };

    /** Say where there is no value that there is none. */
    void say_unset(AccessorTree& tree)
    {
        for (auto& value : tree.values) {
            value.set_codec(
                [held = value] {
                    const std::string text = held.text();
                    return text.empty() ? std::string("not set") : text;
                },
                {});
        }
    }

    // -------------------------------------------------------------------------
    // How it is drawn
    // -------------------------------------------------------------------------

    using Graphics::RenderConfig;

    /** Whether the buffer was set up from a configuration. One drawn by a processor of the program's own has none. */
    bool has_config(const BufferPtr& buffer) { return !buffer->get_render_config().vertex_shader.empty(); }

    /** A member of the configuration, as it is or as @p say puts it. */
    template <auto Member, typename Say = std::identity>
    void add_config(AccessorTree& tree, const BufferPtr& buffer, std::string label, Say say = {})
    {
        internal::add_row<Buffers::VKBuffer>(tree, buffer, std::move(label), [say](const Buffers::VKBuffer& of) {
            const RenderConfig config = of.get_render_config();
            return std::remove_cvref_t<decltype(say(config.*Member))>(say(config.*Member));
        });
        tree.values.back().key = FacetMember<Member>::id();
    }

    AccessorTree config_tree(const BufferPtr& buffer)
    {
        AccessorTree tree { .name = std::string(Reflect::short_type_name<RenderConfig>()) };
        add_config<&RenderConfig::target_window>(tree, buffer, "window", [](const std::shared_ptr<Core::Window>& window) {
            return window ? std::format("{} x {}", window->get_create_info().width, window->get_create_info().height) : std::string {};
        });
        add_config<&RenderConfig::target_images>(tree, buffer, "images", [](const std::vector<std::shared_ptr<Graphics::ImageTarget>>& images) {
            std::string out;
            for (const auto& image : images) {
                if (image)
                    out += std::format("{}{} x {}", out.empty() ? "" : ", ", image->width(), image->height());
            }
            return out;
        });
        add_config<&RenderConfig::vertex_shader>(tree, buffer, "vertex shader");
        add_config<&RenderConfig::fragment_shader>(tree, buffer, "fragment shader");
        add_config<&RenderConfig::geometry_shader>(tree, buffer, "geometry shader");
        add_config<&RenderConfig::topology>(tree, buffer, "topology");
        add_config<&RenderConfig::polygon_mode>(tree, buffer, "polygon mode");
        add_config<&RenderConfig::cull_mode>(tree, buffer, "cull mode");
        add_config<&RenderConfig::triangulate>(tree, buffer, "triangulate");
        add_config<&RenderConfig::unit_extents>(tree, buffer, "unit extents");
        add_config<&RenderConfig::depth_test>(tree, buffer, "depth test");
        add_config<&RenderConfig::depth_write>(tree, buffer, "depth write");
        add_config<&RenderConfig::draw_band>(tree, buffer, "draw band");
        add_config<&RenderConfig::draw_priority>(tree, buffer, "draw priority");
        add_config<&RenderConfig::view_pinned>(tree, buffer, "view pinned");
        add_config<&RenderConfig::scissor>(tree, buffer, "scissor", [](const std::optional<Kinesis::Scissor>& scissor) {
            return scissor ? std::format("{} to {}", value_text(scissor->bounds.min), value_text(scissor->bounds.max)) : std::string {};
        });
        add_config<&RenderConfig::default_texture_binding>(tree, buffer, "texture binding");
        add_config<&RenderConfig::default_sampler>(tree, buffer, "sampler", [](const std::optional<Graphics::SamplerConfig>& sampler) {
            if (!sampler)
                return std::string {};
            return std::format("mag {}, min {}, mip {}, address {} {} {}, border {}, anisotropy {}, mipmaps {}, lod {} to {} bias {}",
                value_text(sampler->mag_filter), value_text(sampler->min_filter), value_text(sampler->mip_filter.value_or(sampler->min_filter)),
                value_text(sampler->address_mode_u), value_text(sampler->address_mode_v), value_text(sampler->address_mode_w),
                value_text(sampler->border_color), sampler->max_anisotropy, sampler->enable_mipmaps, sampler->min_lod, sampler->max_lod, sampler->lod_bias);
        });
        add_config<&RenderConfig::additional_textures>(tree, buffer, "more textures", [](const std::vector<Graphics::SampledTexture>& textures) {
            std::string out;
            for (const auto& texture : textures)
                out += (out.empty() ? "" : ", ") + texture.name;
            return out;
        });
        add_config<&RenderConfig::extra_string_params>(tree, buffer, "extra", [](const std::unordered_map<std::string, std::string>& extra) {
            std::string out;
            for (const auto& [name, value] : std::map(extra.begin(), extra.end()))
                out += std::format("{}{} {}", out.empty() ? "" : ", ", name, value);
            return out;
        });
        say_unset(tree);
        return tree;
    }

    // -------------------------------------------------------------------------
    // The shaders that run on it
    // -------------------------------------------------------------------------

    std::string bindings_said(const Buffers::ShaderConfig& config)
    {
        std::vector<std::string> all;
        for (const auto& [name, binding] : config.bindings)
            all.push_back(std::format("{} {}:{}", name, binding.set, binding.binding));
        std::ranges::sort(all);
        std::string out;
        for (const auto& one : all)
            out += (out.empty() ? "" : ", ") + one;
        return out;
    }

    std::string push_constants_said(const Buffers::ShaderConfig& config)
    {
        std::string out;
        for (const auto& field : config.pc_fields)
            out += std::format("{}{} {}", out.empty() ? "" : ", ", field.name, value_text(field.format));
        if (out.empty() && config.push_constant_size > 0)
            out = std::format("{} bytes", config.push_constant_size);
        return out;
    }

    /** What a processor runs, as its ShaderConfig says, and what one that draws has beside the RenderConfig. Its shader is the vertex shader. */
    AccessorTree shader_tree(const BufferPtr& buffer, const std::shared_ptr<Buffers::ShaderProcessor>& processor)
    {
        using Buffers::RenderProcessor;
        using Buffers::ShaderProcessor;
        AccessorTree tree { .name = Reflect::short_dynamic_type_name(*processor, '<'), .key = processor.get() };
        internal::add_row<ShaderProcessor>(tree, processor, "shader", [](const ShaderProcessor& of) {
            const auto& config = of.get_config();
            return config.shader_path.empty() && config.shader_id != Graphics::INVALID_SHADER ? std::string("generated") : config.shader_path;
        });
        internal::add_row<ShaderProcessor>(tree, processor, "bindings", [](const ShaderProcessor& of) { return bindings_said(of.get_config()); });
        internal::add_row<ShaderProcessor>(tree, processor, "push constants", [](const ShaderProcessor& of) { return push_constants_said(of.get_config()); });
        internal::add_row<RenderProcessor>(tree, processor, "visible", [weak = std::weak_ptr<Buffers::VKBuffer>(buffer)](const RenderProcessor& of) {
            const auto held = weak.lock();
            return held ? std::optional(of.is_visible(held)) : std::nullopt;
        });
        internal::add_row<RenderProcessor>(tree, processor, "destinations", [](const RenderProcessor& of) { return of.destination_count(); });
        internal::add_row<RenderProcessor>(tree, processor, "instances", [](const RenderProcessor& of) { return of.get_instance_count(); });
        internal::add_row<RenderProcessor>(tree, processor, "draw runs", [](const RenderProcessor& of) { return of.get_runs().size(); });
        internal::add_row<RenderProcessor>(tree, processor, "milled vertices", [](const RenderProcessor& of) {
            return of.is_triangulate() ? std::optional(of.milled_vertex_count()) : std::nullopt;
        });
        internal::add_row<RenderProcessor>(tree, processor, "alpha blending", [](const RenderProcessor& of) { return of.is_alpha_blending_enabled(); });
        internal::add_row<RenderProcessor>(tree, processor, "transparent", [](const RenderProcessor& of) { return of.transparent(); });
        internal::add_row<RenderProcessor>(tree, processor, "depth stamp", [](const RenderProcessor& of) { return of.depth_stamp(); });
        internal::add_row<RenderProcessor>(tree, processor, "depth bounded", [](const RenderProcessor& of) { return of.depth_bounded(); });
        say_unset(tree);
        return tree;
    }

    /** The shaders in the order they run, and the render processor of the buffer also while it is on no chain. */
    std::vector<std::shared_ptr<Buffers::ShaderProcessor>> shaders_on(const BufferPtr& buffer)
    {
        std::vector<std::shared_ptr<Buffers::ShaderProcessor>> out;
        for (const auto& processor : processors_of(buffer)) {
            if (auto shader = std::dynamic_pointer_cast<Buffers::ShaderProcessor>(processor))
                out.push_back(std::move(shader));
        }
        if (auto render = buffer->get_render_processor(); render && !std::ranges::contains(out, render))
            out.push_back(std::move(render));
        return out;
    }

    // -------------------------------------------------------------------------
    // What it holds
    // -------------------------------------------------------------------------

    void add_contents(AccessorTree& tree, const BufferPtr& buffer)
    {
        using Buffers::VKBuffer;
        using Kakshya::VertexLayout;
        internal::add_row<VKBuffer>(tree, buffer, "usage", [](const VKBuffer& of) { return of.get_usage(); });
        internal::add_row<VKBuffer>(tree, buffer, "bytes", [](const VKBuffer& of) { return of.get_size(); });
        if (buffer->has_index_buffer())
            internal::add_row<VKBuffer>(tree, buffer, "indices", [](const VKBuffer& of) { return of.get_index_buffer_size() / sizeof(uint32_t); });
        if (!buffer->get_vertex_layout())
            return;

        const auto add = [&tree, weak = std::weak_ptr<VKBuffer>(buffer)]<auto Member>(std::integral_constant<decltype(Member), Member>, std::string label) {
            tree.add(accessor<uint32_t>(
                         [weak]() -> std::optional<uint32_t> {
                             const auto held = weak.lock();
                             const auto layout = held ? layout_of(held) : std::nullopt;
                             return layout ? std::optional((*layout).*Member) : std::nullopt;
                         },
                         {}, std::move(label)))
                .key
                = FacetMember<Member>::id();
        };
        add(std::integral_constant<uint32_t VertexLayout::*, &VertexLayout::vertex_count> {}, "vertices");
        add(std::integral_constant<uint32_t VertexLayout::*, &VertexLayout::stride_bytes> {}, "vertex bytes");
        internal::add_row<VKBuffer>(tree, buffer, "vertex holds", [](const VKBuffer& of) {
            std::string out;
            if (const auto layout = of.get_vertex_layout()) {
                for (const auto& attribute : layout->attributes)
                    out += (out.empty() ? "" : ", ") + attribute.name;
            }
            return out;
        });
    }

    /** Everything a change of which makes another tree of the buffer. */
    std::vector<std::pair<const void*, size_t>> shape_of(const BufferPtr& buffer)
    {
        const auto filling = filled_by(buffer);
        std::vector<std::pair<const void*, size_t>> out {
            { nullptr, static_cast<size_t>(has_vertices_of_its_own(buffer, filling)) },
            { nullptr, static_cast<size_t>(buffer->has_vertex_layout()) },
            { nullptr, static_cast<size_t>(buffer->has_index_buffer()) },
            { nullptr, static_cast<size_t>(has_config(buffer)) },
        };
        for (const auto& source : filling)
            out.emplace_back(std::visit([](const auto& held) -> const void* { return held.get(); }, source), 0);
        for (const auto& shader : shaders_on(buffer))
            out.emplace_back(shader.get(), 1);
        return out;
    }

}

Diagram buffer_diagram(const std::shared_ptr<Buffers::AudioBuffer>& buffer)
{
    Diagram diagram { .down = true };
    if (!buffer)
        return diagram;

    std::optional<size_t> before;
    const auto next = [&](Diagram::Box made) {
        const size_t box = diagram.box(std::move(made));
        if (before)
            diagram.join(*before, box);
        before = box;
    };
    const auto processors = processors_of(buffer);
    for (size_t i = 0; i < processors.size(); ++i)
        next({ .of = processors[i].get(), .at = i, .name = Reflect::short_dynamic_type_name(*processors[i], '<') });
    next({ .of = buffer.get(), .name = Reflect::short_dynamic_type_name(*buffer) });
    return diagram;
}

AccessorTree buffer_tree(const std::shared_ptr<Buffers::AudioBuffer>& buffer)
{
    if (!buffer)
        return {};

    const std::weak_ptr<Buffers::AudioBuffer> weak = buffer;
    AccessorTree tree { .name = Reflect::short_dynamic_type_name(*buffer) };
    auto& block = tree.add(accessor<std::vector<double>>(
        [weak]() -> std::optional<std::vector<double>> {
            const std::shared_ptr<const Buffers::AudioBuffer> held = weak.lock();
            return held ? std::optional(held->get_data()) : std::nullopt;
        },
        {}, "block"));
    block.facets.set(Live {});
    block.facets.set(ControlRange { .low = -1.0, .high = 1.0 });
    tree.add(accessor<Diagram>(
        [weak]() -> std::optional<Diagram> {
            const auto held = weak.lock();
            return held ? std::optional(buffer_diagram(held)) : std::nullopt;
        },
        {}, "chain"));
    return tree;
}

Diagram buffer_diagram(const std::shared_ptr<Buffers::VKBuffer>& buffer)
{
    Diagram diagram { .down = true };
    if (!buffer)
        return diagram;

    std::vector<size_t> before;
    for (const auto& source : filled_by(buffer)) {
        before.push_back(std::visit([&diagram](const auto& held) {
            return diagram.box({ .of = held.get(), .name = Reflect::short_dynamic_type_name(*held) });
        },
            source));
    }
    const auto next = [&](Diagram::Box made) {
        const size_t box = diagram.box(std::move(made));
        for (const size_t from : before)
            diagram.join(from, box);
        before = { box };
        return box;
    };
    std::map<const Buffers::BufferProcessor*, size_t> placed;
    const auto processors = processors_of(buffer);
    for (size_t i = 0; i < processors.size(); ++i)
        placed.emplace(processors[i].get(), next({ .of = processors[i].get(), .at = i, .name = Reflect::short_dynamic_type_name(*processors[i], '<') }));
    const size_t whole = next({ .of = buffer.get(), .name = Reflect::short_dynamic_type_name(*buffer) });

    const auto draw = [&](Buffers::RenderPipelineID id, const void* into, std::string name) {
        const auto by = placed.find(buffer->get_render_processor(id).get());
        diagram.join(by == placed.end() ? whole : by->second, diagram.box({ .of = into, .name = std::move(name) }));
    };
    const auto windows = buffer->get_render_pipelines();
    for (const auto& [id, window] : std::map(windows.begin(), windows.end())) {
        if (window)
            draw(id, window.get(), Reflect::short_dynamic_type_name(*window));
    }
    const auto images = buffer->get_image_pipelines();
    for (const auto& [id, image] : std::map(images.begin(), images.end())) {
        if (image)
            draw(id, image.get(), std::string(Reflect::short_type_name<Graphics::ImageTarget>()));
    }
    return diagram;
}

AccessorTree buffer_tree(const std::shared_ptr<Buffers::VKBuffer>& buffer)
{
    if (!buffer)
        return {};

    const std::weak_ptr<Buffers::VKBuffer> weak = buffer;
    AccessorTree tree { .name = Reflect::short_dynamic_type_name(*buffer) };
    add_contents(tree, buffer);
    tree.add(accessor<Diagram>(
        [weak]() -> std::optional<Diagram> {
            const auto held = weak.lock();
            return held ? std::optional(buffer_diagram(held)) : std::nullopt;
        },
        {}, "chain"));

    const auto filling = filled_by(buffer);
    for (const auto& source : filling) {
        std::visit([&tree](const auto& held) {
            AccessorTree one { .name = Reflect::short_dynamic_type_name(*held), .key = held.get() };
            one.add(internal::opening(held));
            tree.trees.push_back(std::move(one));
        },
            source);
    }
    if (has_config(buffer))
        tree.trees.push_back(config_tree(buffer));
    AccessorTree chain { .name = std::string(Reflect::short_type_name<Buffers::BufferProcessingChain>()) };
    for (const auto& shader : shaders_on(buffer))
        chain.trees.push_back(shader_tree(buffer, shader));
    if (!chain.trees.empty())
        tree.trees.push_back(std::move(chain));
    if (buffer->has_vertex_layout() && has_vertices_of_its_own(buffer, filling)) {
        tree.trees.push_back(vertex_members(
            [device = std::make_shared<DeviceVertices>(buffer)](size_t first, size_t count) { return device->read(first, count); }));
    }

    tree.stale = [weak, made_of = shape_of(buffer)] {
        const auto held = weak.lock();
        return held && shape_of(held) != made_of;
    };
    tree.remake = [weak] { return buffer_tree(weak.lock()); };
    return tree;
}

} // namespace MayaFlux::Portal::Forma
