#include "BufferInspect.hpp"

#include "Listed.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Buffers/BufferProcessingChain.hpp"
#include "MayaFlux/Buffers/Container/StreamSliceProcessor.hpp"
#include "MayaFlux/Buffers/Forma/FormaBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/CompositeGeometryBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/ComputeMeshBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/GeometryBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/MeshBuffer.hpp"
#include "MayaFlux/Buffers/Network/AssembledGeometryBuffer.hpp"
#include "MayaFlux/Buffers/Input/InputAudioBuffer.hpp"
#include "MayaFlux/Buffers/Network/InstanceNetworkBuffer.hpp"
#include "MayaFlux/Buffers/Network/MeshNetworkBuffer.hpp"
#include "MayaFlux/Buffers/Network/NetworkAudioBuffer.hpp"
#include "MayaFlux/Buffers/Network/NetworkGeometryBuffer.hpp"
#include "MayaFlux/Buffers/Node/NodeBuffer.hpp"
#include "MayaFlux/Buffers/Root/MixProcessor.hpp"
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
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    using Buffers::BufferManager;
    using Buffers::ProcessingToken;
    using internal::weight_said;
    using AudioPtr = std::shared_ptr<Buffers::AudioBuffer>;
    using ManagerPtr = std::shared_ptr<BufferManager>;

    std::vector<ProcessingToken> tokens_of(const BufferManager& manager)
    {
        auto tokens = manager.get_active_tokens();
        std::ranges::sort(tokens);
        return tokens;
    }

    bool sounds(ProcessingToken token) { return token == ProcessingToken::AUDIO_BACKEND || token == ProcessingToken::AUDIO_PARALLEL; }

    /** The chain a manager runs on a channel, which is not the one the channel has itself. Null for a channel of another manager. */
    std::shared_ptr<Buffers::BufferProcessingChain> chain_on(const ManagerPtr& manager, const std::shared_ptr<Buffers::Buffer>& root)
    {
        if (!manager)
            return nullptr;
        for (const auto token : tokens_of(*manager)) {
            for (uint32_t channel = 0; sounds(token) && channel < manager->get_num_channels(token); ++channel) {
                if (manager->get_root_audio_buffer(token, channel) == root)
                    return manager->get_processing_chain(token, channel);
            }
        }
        return nullptr;
    }

    /** What runs on a buffer, as BufferManager::process_channel() and GraphicsBatchProcessor do it. */
    std::vector<std::shared_ptr<Buffers::BufferProcessor>> processors_of(const std::shared_ptr<Buffers::Buffer>& buffer, const ManagerPtr& manager = nullptr)
    {
        std::vector<std::shared_ptr<Buffers::BufferProcessor>> out;
        const auto add = [&out](std::shared_ptr<Buffers::BufferProcessor> processor) {
            if (processor)
                out.push_back(std::move(processor));
        };
        const auto add_listed = [&](const std::shared_ptr<Buffers::BufferProcessingChain>& chain) {
            if (!chain)
                return;
            for (const auto& processor : chain->get_processors(buffer))
                add(processor);
        };

        add(buffer->get_default_processor());
        const auto chain = buffer->get_processing_chain();
        if (std::dynamic_pointer_cast<Buffers::RootAudioBuffer>(buffer)) {
            if (const auto run = chain_on(manager, buffer)) {
                add_listed(run);
                add_listed(manager->get_global_processing_chain());
            }
        } else if (chain) {
            const bool root = std::dynamic_pointer_cast<Buffers::RootGraphicsBuffer>(buffer) != nullptr;
            if (!root)
                add(chain->get_preprocessor(buffer));
            add_listed(chain);
            if (!root)
                add(chain->get_postprocessor(buffer));
        }
        if (chain)
            add(chain->get_final_processor(buffer));
        return out;
    }

    // -------------------------------------------------------------------------
    // Graphics buffers
    // -------------------------------------------------------------------------

    using BufferPtr = std::shared_ptr<Buffers::VKBuffer>;
    using Filling = std::variant<std::shared_ptr<Nodes::Node>, std::shared_ptr<Nodes::Network::NodeNetwork>>;

    /** The nodes or networks whose data the default processor of a buffer takes. */
    std::vector<Filling> filled_by(const std::shared_ptr<Buffers::Buffer>& buffer)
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
        if (const auto sounding = std::dynamic_pointer_cast<Buffers::NodeBuffer>(buffer)) {
            add(sounding->get_node());
        } else if (const auto network = std::dynamic_pointer_cast<Buffers::NetworkAudioBuffer>(buffer)) {
            add(network->get_network());
        } else if (const auto geometry = std::dynamic_pointer_cast<Buffers::GeometryBuffer>(buffer)) {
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

    /** A box for each of what fills a buffer. */
    std::vector<size_t> add_filling(Diagram& diagram, const std::shared_ptr<Buffers::Buffer>& buffer)
    {
        std::vector<size_t> out;
        for (const auto& source : filled_by(buffer)) {
            out.push_back(std::visit([&diagram](const auto& held) {
                return diagram.box({ .of = held.get(), .name = Reflect::short_dynamic_type_name(*held) });
            },
                source));
        }
        return out;
    }

    /** A tree for each of what fills a buffer, to open it from. */
    void add_filling(AccessorTree& tree, const std::shared_ptr<Buffers::Buffer>& buffer)
    {
        for (const auto& source : filled_by(buffer)) {
            std::visit([&tree](const auto& held) {
                AccessorTree one { .name = Reflect::short_dynamic_type_name(*held), .key = held.get() };
                one.add(internal::opening(held));
                tree.trees.push_back(std::move(one));
            },
                source);
        }
    }

    using VoicesPtr = std::shared_ptr<Buffers::StreamSliceProcessor>;

    /** What reads slices of a stream into a buffer, or null. */
    VoicesPtr voices_of(const std::shared_ptr<Buffers::Buffer>& buffer)
    {
        return buffer ? std::dynamic_pointer_cast<Buffers::StreamSliceProcessor>(buffer->get_default_processor()) : nullptr;
    }

    /** The first and the last frame a voice reads. Nothing for a slot that was never loaded. */
    std::optional<std::pair<uint64_t, uint64_t>> reach_of(const Kakshya::StreamSlice& slice)
    {
        if (!slice.stream || slice.region.start_coordinates.empty() || slice.region.end_coordinates.empty())
            return std::nullopt;
        return std::pair { slice.start_frame(), slice.end_frame() };
    }

    /** How far along each voice is, from 0 to 1. One that is silent is at 0. */
    std::vector<double> progress_of(const Buffers::StreamSliceProcessor& voices)
    {
        std::vector<double> out(voices.slot_count());
        for (size_t i = 0; i < out.size(); ++i) {
            const auto& slice = voices.slice(i);
            const auto reach = reach_of(slice);
            const auto at = voices.position(i);
            if (slice.active && reach && at && reach->second > reach->first && *at >= reach->first)
                out[i] = std::min(static_cast<double>(*at - reach->first) / static_cast<double>(reach->second - reach->first), 1.0);
        }
        return out;
    }

    /** One voice, all as text so that a slot that was never loaded has the same columns. */
    AccessorTree voice_tree(const VoicesPtr& voices, size_t index)
    {
        AccessorTree tree { .name = std::format("voice {}", index) };
        const auto add = [&](std::string name, auto say) {
            internal::add_row<Buffers::StreamSliceProcessor>(tree, voices, std::move(name), [index, say](Buffers::StreamSliceProcessor& of) -> std::string {
                if (index >= of.slot_count())
                    return {};
                const auto& slice = of.slice(index);
                const auto reach = reach_of(slice);
                return reach ? say(of, slice, *reach) : "-";
            });
        };
        using Slice = Kakshya::StreamSlice;
        using Reach = std::pair<uint64_t, uint64_t>;
        using Voices = Buffers::StreamSliceProcessor;
        add("now", [](const Voices&, const Slice& slice, const Reach&) { return std::string(slice.active ? "sounds" : "silent"); });
        add("at", [index](const Voices& of, const Slice&, const Reach&) {
            const auto at = of.position(index);
            return at ? std::to_string(*at) : std::string("-");
        });
        add("from", [](const Voices&, const Slice&, const Reach& reach) { return std::to_string(reach.first); });
        add("to", [](const Voices&, const Slice&, const Reach& reach) { return std::to_string(reach.second); });
        add("speed", [](const Voices&, const Slice& slice, const Reach&) { return slice.time_map ? std::string("by a time map") : std::format("{:.3g}", slice.speed); });
        add("level", [](const Voices&, const Slice& slice, const Reach&) { return std::format("{:.3g}", slice.scale); });
        add("loops", [](const Voices&, const Slice& slice, const Reach&) {
            if (!slice.looping)
                return std::string("no");
            return slice.loop_count > 0 ? std::format("{} times", slice.loop_count) : std::string("yes");
        });
        return tree;
    }

    void add_voices(AccessorTree& tree, const VoicesPtr& voices)
    {
        AccessorTree all { .name = std::string(Reflect::short_type_name<Buffers::StreamSliceProcessor>()), .key = voices.get() };
        internal::add_row<Buffers::StreamSliceProcessor>(all, voices, "progress", [](Buffers::StreamSliceProcessor& of) { return progress_of(of); });
        all.values.back().facets.set(Live {});
        all.values.back().facets.set(ControlRange { .low = 0.0, .high = 1.0 });
        for (size_t i = 0; i < voices->slot_count(); ++i)
            all.trees.push_back(voice_tree(voices, i));
        tree.trees.push_back(std::move(all));
    }

    /**
     * Call @p visit with each window and image a buffer is drawn into: what draws it, what it is and its type. The render
     * processors have them before anything is drawn, and the buffer has any further window once it was.
     */
    template <typename Visit>
    void each_destination(const BufferPtr& buffer, const Visit& visit)
    {
        std::set<std::pair<const void*, const void*>> told;
        const auto tell = [&](const std::shared_ptr<Buffers::RenderProcessor>& by, const auto& into, std::string name) {
            if (into && told.emplace(by.get(), into.get()).second)
                visit(by.get(), static_cast<const void*>(into.get()), std::move(name));
        };
        const auto window_name = [](const std::shared_ptr<Core::Window>& window) { return Reflect::short_dynamic_type_name(window); };
        const std::string image_name(Reflect::short_type_name<Graphics::ImageTarget>());

        auto renderers = buffer->get_additional_render_processors();
        if (auto primary = buffer->get_render_processor())
            renderers.insert(renderers.begin(), std::move(primary));
        for (const auto& render : renderers) {
            const auto window = render->get_target_window();
            tell(render, window, window_name(window));
            for (const auto& image : render->get_target_images())
                tell(render, image, image_name);
        }
        const auto windows = buffer->get_render_pipelines();
        for (const auto& [id, window] : std::map(windows.begin(), windows.end()))
            tell(buffer->get_render_processor(id), window, window_name(window));
        const auto images = buffer->get_image_pipelines();
        for (const auto& [id, image] : std::map(images.begin(), images.end()))
            tell(buffer->get_render_processor(id), image, image_name);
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

    // -------------------------------------------------------------------------
    // All that a manager has
    // -------------------------------------------------------------------------

    constexpr size_t k_drawn_buffers = 64;
    constexpr size_t k_listed_buffers = 256;

    /** The buffers of a graphics token but for those of Forma, which every inspector adds to. */
    std::vector<BufferPtr> drawn_on(const BufferManager& manager, ProcessingToken token)
    {
        auto buffers = manager.get_graphics_buffers(token);
        std::erase_if(buffers, [](const BufferPtr& buffer) { return !buffer || std::dynamic_pointer_cast<Buffers::FormaBuffer>(buffer); });
        return buffers;
    }

    /** The buffers of other channels that are mixed into this one. */
    std::vector<AudioPtr> supplied_to(const ManagerPtr& manager, ProcessingToken token, uint32_t channel)
    {
        std::vector<AudioPtr> out;
        const auto chain = manager->get_processing_chain(token, channel);
        if (const auto mix = chain ? chain->get_processor<Buffers::MixProcessor>(manager->get_root_audio_buffer(token, channel)) : nullptr)
            mix->each_source([&out](const AudioPtr& source) { out.push_back(source); });
        return out;
    }

    std::string channel_name(uint32_t channel) { return std::format("channel {}", channel); }

    std::function<std::vector<double>()> block_of(const AudioPtr& buffer)
    {
        return [weak = std::weak_ptr<const Buffers::AudioBuffer>(buffer)] {
            const auto held = weak.lock();
            return held ? held->get_data() : std::vector<double> {};
        };
    }

    /** Everything a change of which makes another tree of the manager. */
    std::vector<std::pair<const void*, size_t>> shape_of(const ManagerPtr& manager)
    {
        std::vector<std::pair<const void*, size_t>> out { { nullptr, manager->get_num_input_channels() } };
        for (const auto token : tokens_of(*manager)) {
            if (!sounds(token)) {
                for (const auto& buffer : drawn_on(*manager, token))
                    out.emplace_back(buffer.get(), static_cast<size_t>(token));
                continue;
            }
            for (uint32_t channel = 0; channel < manager->get_num_channels(token); ++channel) {
                const auto root = manager->get_root_audio_buffer(token, channel);
                out.emplace_back(root.get(), channel);
                for (const auto& child : root->get_child_buffers())
                    out.emplace_back(child.get(), 0);
                for (const auto& supplied : supplied_to(manager, token, channel))
                    out.emplace_back(supplied.get(), 1);
            }
        }
        return out;
    }

    AccessorTree channel_tree(const ManagerPtr& manager, ProcessingToken token, uint32_t channel)
    {
        const auto root = manager->get_root_audio_buffer(token, channel);
        AccessorTree tree { .name = channel_name(channel), .key = root.get() };
        internal::add_row<Buffers::RootAudioBuffer>(tree, root, "buffers", [](const Buffers::RootAudioBuffer& of) { return of.get_num_children(); });
        tree.add(internal::opening(root));

        std::map<std::string, size_t> seen;
        const auto add = [&](const AudioPtr& buffer, bool supplied) {
            if (!buffer || tree.trees.size() >= k_listed_buffers)
                return;
            AccessorTree one { .name = internal::numbered(seen, Reflect::short_dynamic_type_name(*buffer)), .key = buffer.get() };
            internal::add_row<Buffers::AudioBuffer>(one, buffer, "sent", [channel, supplied](const Buffers::AudioBuffer& of) {
                if (!supplied && of.is_internal_only())
                    return std::string("no");
                const std::string weight = weight_said(of, channel);
                return weight.empty() ? std::string("whole") : "at " + weight;
            });
            if (supplied)
                internal::add_row<Buffers::AudioBuffer>(one, buffer, "from", [](const Buffers::AudioBuffer& of) { return channel_name(of.get_channel_id()); });
            one.add(internal::opening(buffer));
            tree.trees.push_back(std::move(one));
        };
        for (const auto& child : root->get_child_buffers())
            add(child, false);
        for (const auto& supplied : supplied_to(manager, token, channel))
            add(supplied, true);
        return tree;
    }

    AccessorTree token_tree(const ManagerPtr& manager, ProcessingToken token)
    {
        AccessorTree tree { .name = std::string(Reflect::enum_to_string(token)) };
        if (sounds(token)) {
            for (uint32_t channel = 0; channel < manager->get_num_channels(token); ++channel)
                tree.trees.push_back(channel_tree(manager, token, channel));
            return tree;
        }

        std::map<std::string, size_t> seen;
        for (const auto& buffer : drawn_on(*manager, token) | std::views::take(k_listed_buffers)) {
            AccessorTree one = internal::listed(buffer);
            one.name = internal::numbered(seen, one.name);
            tree.trees.push_back(std::move(one));
        }
        return tree;
    }

    AccessorTree input_tree(const ManagerPtr& manager)
    {
        AccessorTree tree { .name = "inputs" };
        for (uint32_t channel = 0; channel < manager->get_num_input_channels(); ++channel) {
            const auto input = manager->get_input_buffer(channel);
            if (!input)
                continue;
            AccessorTree one { .name = channel_name(channel), .key = input.get() };
            one.add(internal::opening(input));
            tree.trees.push_back(std::move(one));
        }
        return tree;
    }

}

std::string internal::weight_said(const Buffers::AudioBuffer& buffer, uint32_t channel)
{
    return buffer.needs_routing() && channel < Nodes::MAX_CHANNEL_COUNT
        ? std::format("{:.2f}", buffer.get_routing_state().held[channel])
        : std::string {};
}

AccessorTree internal::listed(const BufferPtr& buffer)
{
    using Buffers::VKBuffer;
    AccessorTree tree { .name = Reflect::short_dynamic_type_name(*buffer), .key = buffer.get() };
    add_row<VKBuffer>(tree, buffer, "usage", [](const VKBuffer& of) { return of.get_usage(); });
    add_row<VKBuffer>(tree, buffer, "bytes", [](const VKBuffer& of) { return of.get_size(); });
    tree.add(accessor<uint32_t>(
        [weak = std::weak_ptr<VKBuffer>(buffer)]() -> std::optional<uint32_t> {
            const auto held = weak.lock();
            const auto layout = held ? layout_of(held) : std::nullopt;
            return layout ? std::optional(layout->vertex_count) : std::nullopt;
        },
        {}, "vertices"));
    tree.add(opening(buffer));
    return tree;
}

size_t internal::add_filled(Diagram& diagram, const std::shared_ptr<Buffers::Buffer>& buffer)
{
    Diagram::Box added { .of = buffer.get(), .name = Reflect::short_dynamic_type_name(*buffer) };
    if (const auto audio = std::dynamic_pointer_cast<Buffers::AudioBuffer>(buffer))
        added.values = block_of(audio);
    const size_t box = diagram.box(std::move(added));
    for (const size_t source : add_filling(diagram, buffer))
        diagram.join(source, box);
    if (const auto graphics = std::dynamic_pointer_cast<Buffers::VKBuffer>(buffer)) {
        each_destination(graphics, [&](const Buffers::RenderProcessor*, const void* into, std::string name) {
            diagram.join(box, diagram.box({ .of = into, .name = std::move(name) }));
        });
    }
    return box;
}

Diagram buffer_diagram(const std::shared_ptr<Buffers::AudioBuffer>& buffer, const std::shared_ptr<Buffers::BufferManager>& manager)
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
    const auto processors = processors_of(buffer, manager);
    for (size_t i = 0; i < processors.size(); ++i)
        next({ .of = processors[i].get(), .at = i, .name = Reflect::short_dynamic_type_name(*processors[i], '<') });
    next({ .of = buffer.get(), .name = Reflect::short_dynamic_type_name(*buffer) });
    return diagram;
}

AccessorTree buffer_tree(const std::shared_ptr<Buffers::AudioBuffer>& buffer, const std::shared_ptr<Buffers::BufferManager>& manager)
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
        [weak, on = std::weak_ptr<Buffers::BufferManager>(manager)]() -> std::optional<Diagram> {
            const auto held = weak.lock();
            return held ? std::optional(buffer_diagram(held, on.lock())) : std::nullopt;
        },
        {}, "chain"));
    add_filling(tree, buffer);

    if (const auto voices = voices_of(buffer)) {
        add_voices(tree, voices);
        tree.stale = [weak, was = voices.get(), slots = voices->slot_count()] {
            const auto held = weak.lock();
            const auto now = voices_of(held);
            return held && (now.get() != was || (now && now->slot_count() != slots));
        };
        tree.remake = [weak, on = std::weak_ptr<Buffers::BufferManager>(manager)] { return buffer_tree(weak.lock(), on.lock()); };
    }
    return tree;
}

Diagram buffer_diagram(const std::shared_ptr<Buffers::VKBuffer>& buffer)
{
    Diagram diagram { .down = true };
    if (!buffer)
        return diagram;

    std::vector<size_t> before = add_filling(diagram, buffer);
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

    each_destination(buffer, [&](const Buffers::RenderProcessor* render, const void* into, std::string name) {
        const auto by = placed.find(render);
        diagram.join(by == placed.end() ? whole : by->second, diagram.box({ .of = into, .name = std::move(name) }));
    });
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

    add_filling(tree, buffer);
    if (has_config(buffer))
        tree.trees.push_back(config_tree(buffer));
    AccessorTree chain { .name = std::string(Reflect::short_type_name<Buffers::BufferProcessingChain>()) };
    for (const auto& shader : shaders_on(buffer))
        chain.trees.push_back(shader_tree(buffer, shader));
    if (!chain.trees.empty())
        tree.trees.push_back(std::move(chain));
    if (buffer->has_vertex_layout() && has_vertices_of_its_own(buffer, filled_by(buffer))) {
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

Diagram buffers_diagram(const std::shared_ptr<Buffers::BufferManager>& manager)
{
    Diagram diagram;
    if (!manager)
        return diagram;

    std::map<const void*, size_t> drawn;
    const auto box_of = [&](const std::shared_ptr<Buffers::Buffer>& buffer) -> std::optional<size_t> {
        if (const auto known = drawn.find(buffer.get()); known != drawn.end())
            return known->second;
        if (drawn.size() >= k_drawn_buffers)
            return std::nullopt;
        const size_t box = internal::add_filled(diagram, buffer);
        drawn.emplace(buffer.get(), box);
        return box;
    };

    for (const auto token : tokens_of(*manager)) {
        if (!sounds(token)) {
            for (const auto& buffer : drawn_on(*manager, token))
                box_of(buffer);
            continue;
        }
        for (uint32_t channel = 0; channel < manager->get_num_channels(token); ++channel) {
            const auto root = manager->get_root_audio_buffer(token, channel);
            const auto send = [&](const AudioPtr& buffer, std::string said) {
                const auto box = buffer ? box_of(buffer) : std::nullopt;
                if (box)
                    diagram.join(*box, diagram.box({ .of = root.get(), .name = channel_name(channel), .values = block_of(root) }), std::move(said));
            };
            for (const auto& child : root->get_child_buffers()) {
                if (child)
                    send(child, child->is_internal_only() ? "not sent" : weight_said(*child, channel));
            }
            for (const auto& supplied : supplied_to(manager, token, channel))
                send(supplied, weight_said(*supplied, channel));
        }
    }
    return diagram;
}

AccessorTree buffers_tree(const std::shared_ptr<Buffers::BufferManager>& manager)
{
    if (!manager)
        return {};

    const std::weak_ptr<Buffers::BufferManager> weak = manager;
    AccessorTree tree { .name = std::string(Reflect::short_type_name<Buffers::BufferManager>()) };
    tree.add(accessor<Diagram>(
                 [weak]() -> std::optional<Diagram> {
                     const auto held = weak.lock();
                     return held ? std::optional(buffers_diagram(held)) : std::nullopt;
                 },
                 {}, "buffers"))
        .set_codec(
            [weak] {
                const auto held = weak.lock();
                if (!held)
                    return std::string {};
                size_t audio = 0;
                size_t graphics = 0;
                for (const auto token : tokens_of(*held)) {
                    if (!sounds(token)) {
                        graphics += drawn_on(*held, token).size();
                        continue;
                    }
                    for (uint32_t channel = 0; channel < held->get_num_channels(token); ++channel)
                        audio += held->get_root_audio_buffer(token, channel)->get_num_children();
                }
                return std::format("{} audio, {} graphics", audio, graphics);
            },
            {});

    for (const auto token : tokens_of(*manager)) {
        if (auto below = token_tree(manager, token); !below.trees.empty())
            tree.trees.push_back(std::move(below));
    }
    if (auto inputs = input_tree(manager); !inputs.trees.empty())
        tree.trees.push_back(std::move(inputs));

    tree.stale = [weak, made_of = shape_of(manager)] {
        const auto held = weak.lock();
        return held && shape_of(held) != made_of;
    };
    tree.remake = [weak] { return buffers_tree(weak.lock()); };
    return tree;
}

} // namespace MayaFlux::Portal::Forma
