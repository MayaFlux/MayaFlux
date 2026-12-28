#include "Encoder.hpp"

#include "MayaFlux/Nexus/Pheme/Sinks.hpp"

#include "MayaFlux/Nexus/Expanses/Hull.hpp"
#include "MayaFlux/Nexus/Expanses/Mantle.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Buffers/Geometry/ComputeMeshBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/GeometryBuffer.hpp"
#include "MayaFlux/Buffers/Network/InstanceNetworkBuffer.hpp"
#include "MayaFlux/Buffers/Network/NetworkGeometryBuffer.hpp"
#include "MayaFlux/Buffers/Network/RecordedGeometryBuffer.hpp"
#include "MayaFlux/Buffers/State/VolumeGridBuffer.hpp"
#include "MayaFlux/Buffers/Textures/TextureBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/MeshBuffer.hpp"
#include "MayaFlux/IO/Detail/IOTransitions.hpp"
#include "MayaFlux/Buffers/Network/MeshNetworkBuffer.hpp"
#include "MayaFlux/Kakshya/Semantic/MeshAssemblyParts.hpp"
#include "MayaFlux/Buffers/VKBuffer.hpp"

#include "MayaFlux/Nexus/Principals/Locus.hpp"
#include "MayaFlux/Nexus/Principals/Presence.hpp"

#include "MayaFlux/IO/Image/ImageExport.hpp"
#include "MayaFlux/IO/Image/ImageWriter.hpp"
#include "MayaFlux/IO/Model/ModelExport.hpp"
#include "MayaFlux/IO/Spatial/SpatialCache.hpp"
#include "MayaFlux/IO/Spatial/SpatialExport.hpp"
#include "MayaFlux/IO/StagedFileSet.hpp"
#include "MayaFlux/IO/Volume/VolumeTransfer.hpp"
#include "MayaFlux/Kakshya/NDData/VertexInsertion.hpp"
#include "MayaFlux/Kakshya/Semantic/MeshAssemblyContainer.hpp"
#include "MayaFlux/Nodes/Graphics/MeshWriterNode.hpp"
#include "MayaFlux/Nodes/Network/InstanceNetwork.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kriya/Course.hpp"

#include "MayaFlux/Transitive/Facet/ControlValueText.hpp"
#include "MayaFlux/Transitive/IO/JSONSerializer.hpp"

namespace MayaFlux::Nexus {

namespace {

    // -------------------------------------------------------------------------
    // Controls and the image
    // -------------------------------------------------------------------------

    void expand_range(State::Range& r, float value, bool& initialized)
    {
        if (!initialized) {
            r.min = r.max = value;
            initialized = true;
        } else {
            r.min = std::min(r.min, value);
            r.max = std::max(r.max, value);
        }
    }

    float normalize(float value, const State::Range& r)
    {
        if (r.max <= r.min) {
            return 0.0F;
        }
        return (value - r.min) / (r.max - r.min);
    }

    std::map<std::string, std::string> controls_of(const QuantityStore& store)
    {
        std::map<std::string, std::string> held;
        store.for_each([&held](std::string_view name, const Quantity& slot) {
            if (!slot.has_value()) {
                return;
            }
            if (auto text = Reflect::control_text(slot); !text.empty()) {
                held.emplace(std::string(name), std::move(text));
            }
        });
        return held;
    }

    // -------------------------------------------------------------------------
    // Calls and names
    // -------------------------------------------------------------------------

    template <typename Map, typename Object>
    std::string bound_name(const Map& names, const std::shared_ptr<Object>& object)
    {
        for (const auto& [name, held] : names) {
            if (held == object) {
                return name;
            }
        }
        return {};
    }

    /** The call of a function that exists, warned about when it has no name. */
    State::CallRecord named_call(const Reflect::FunctionCall& call, bool exists, std::string_view what, uint32_t id)
    {
        if (exists && call.first.empty()) {
            MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                "StateEncoder: {} {} has no name and is not encoded", what, id);
        }
        return Reflect::record_of(call);
    }

    // -------------------------------------------------------------------------
    // Sink records
    // -------------------------------------------------------------------------

    template <typename Entity>
    void fill_sinks(
        State::EntityRecord& ent,
        const Entity& entity,
        const State::Bindings* bindings)
    {
        const auto* windows = bindings ? &bindings->windows : nullptr;
        for (const auto& s : entity.audio_sinks()) {
            if (!entity.made_by_configure(s.buf)) {
                ent.audio_sinks.push_back({ .channel = s.channel,
                    .fn_name = s.fn_name,
                    .arguments = { s.arguments.begin(), s.arguments.end() } });
            }
        }

        for (const auto& s : entity.render_sinks()) {
            if (entity.made_by_configure(s.buf)) {
                continue;
            }
            State::RenderSinkRecord rec { .fn_name = s.fn_name };
            if (windows && s.window) {
                rec.window = bound_name(*windows, s.window);
            }
            if (s.buf) {
                const auto config = s.buf->get_render_config();
                rec.vertex_shader = config.vertex_shader;
                rec.fragment_shader = config.fragment_shader;
                rec.geometry_shader = config.geometry_shader;
                rec.default_texture_binding = config.default_texture_binding;
                rec.topology = config.topology;
                rec.polygon_mode = config.polygon_mode;
                rec.cull_mode = config.cull_mode;
                rec.depth_test = config.depth_test;
                rec.depth_write = config.depth_write;
                rec.view_pinned = config.view_pinned;
                rec.triangulate = config.triangulate;
                rec.unit_extents = config.unit_extents;
                rec.draw_band = config.draw_band;
                rec.draw_priority = config.draw_priority;
                rec.extra_string_params = config.extra_string_params;
            }
            rec.arguments = { s.arguments.begin(), s.arguments.end() };
            for (const auto& image : s.images) {
                if (auto name = bindings ? bound_name(bindings->targets, image) : std::string {}; !name.empty()) {
                    rec.targets.push_back(std::move(name));
                } else {
                    MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                        "StateEncoder: entity {} draws into an image target with no bound name", ent.id);
                }
            }
            ent.render_sinks.push_back(std::move(rec));
        }
    }

    // -------------------------------------------------------------------------
    // Snapshots, one writer per kind of buffer, each answering the record without its name
    // -------------------------------------------------------------------------

    std::optional<State::AssetRecord> held(bool written, std::string file, State::AssetForm form)
    {
        if (!written) {
            return std::nullopt;
        }
        return State::AssetRecord { .file = std::move(file), .form = form };
    }

    /** One Alembic archive with a sample written by @p write. */
    std::optional<State::AssetRecord> snapshot_spatial(const std::filesystem::path& directory,
        const std::string& stem, const std::function<bool(IO::SpatialCache&)>& write)
    {
        const std::string file = stem + ".abc";
        IO::SpatialCache cache;
        if (!cache.open((directory / file).string())) {
            return std::nullopt;
        }
        const bool written = write(cache);
        cache.close();
        return held(written, file, State::AssetForm::Spatial);
    }

    void append_matrix(std::vector<float>& values, const glm::mat4& matrix)
    {
        for (glm::length_t column = 0; column < 4; ++column) {
            for (glm::length_t row = 0; row < 4; ++row) {
                values.push_back(matrix[column][row]);
            }
        }
    }

    /** One slot of a mesh snapshot, as its file holds it. */
    struct SnapshotPart {
        std::optional<Kakshya::MeshData> mesh;
        std::optional<uint32_t> parent;
        glm::mat4 local { 1.0F };
        std::shared_ptr<const Kakshya::MeshSkin> skin;
        std::shared_ptr<const Kakshya::MeshMorphTargets> morphs;
        std::shared_ptr<const Kakshya::MeshAssemblyVertexSets> sets;
        std::vector<uint32_t> joints; ///< Parts that are the skin's joints, or empty.
    };

    /** The layer files of one save, so buffers drawing from one table share its file. */
    using TableFiles = std::map<const Buffers::LayerTable*, std::string>;

    /**
     * Parts as an assembly, a row for each in order, named by its place, so their skins and
     * morph targets are written with them. A skin without joint parts gets rows of its own
     * where the mesh was bound.
     */
    std::shared_ptr<const Kakshya::MeshAssemblyContainer> snapshot_assembly(
        const std::vector<SnapshotPart>& parts)
    {
        auto assembly = std::make_shared<Kakshya::MeshAssemblyContainer>();
        for (size_t i = 0; i < parts.size(); ++i) {
            const auto& part = parts[i];
            const std::string name = "slot" + std::to_string(i);
            std::optional<uint64_t> source;
            if (part.mesh) {
                Kakshya::MeshAssemblySource made { .geometry = *part.mesh, .name = name };
                if (part.skin) {
                    made.facets.set(part.skin);
                }
                if (part.morphs) {
                    made.facets.set(Kakshya::MeshMorphTargets { *part.morphs });
                }
                if (part.sets) {
                    made.facets.set(*part.sets);
                }
                source = assembly->add_source(std::move(made));
            }
            std::optional<uint64_t> parent;
            if (part.parent && *part.parent < i) {
                parent = *part.parent;
            }
            if (!assembly->add_placement({ .name = name, .parent = parent, .source = source, .local = part.local })) {
                return nullptr;
            }
        }

        for (size_t i = 0; i < parts.size(); ++i) {
            const auto& part = parts[i];
            if (!part.mesh || !part.skin) {
                continue;
            }
            std::vector<uint64_t> joints(part.joints.begin(), part.joints.end());
            if (joints.size() != part.skin->joint_count()) {
                joints.clear();
                for (size_t j = 0; j < part.skin->joint_count(); ++j) {
                    const auto row = assembly->add_placement(
                        { .name = "slot" + std::to_string(i) + "_joint" + std::to_string(j),
                            .local = glm::inverse(part.skin->inverse_bind[j]) });
                    if (!row) {
                        return nullptr;
                    }
                    joints.push_back(*row);
                }
            }
            const auto skeleton = assembly->add_skeleton(std::move(joints));
            if (!skeleton || !assembly->set_row_skeleton(i, *skeleton)) {
                return nullptr;
            }
        }
        return assembly;
    }

    State::InstanceRecord slot_record(const std::string& name, const glm::mat4& transform,
        const std::vector<glm::mat4>& palette, const std::shared_ptr<const Kakshya::MeshSkin>& skin)
    {
        State::InstanceRecord record {
            .name = name,
            .dual_quaternion = skin && skin->blend == Kakshya::MeshSkinBlend::DualQuaternion,
        };
        if (skin && skin->blend == Kakshya::MeshSkinBlend::Mixed) {
            record.dual_shares = skin->dual_shares;
        }
        append_matrix(record.transform, transform);
        for (const auto& joint : palette) {
            append_matrix(record.palette, joint);
        }
        return record;
    }

    /** The geometry of parts as a glb file, and what they sample in a layer file beside it. */
    std::optional<State::AssetRecord> snapshot_parts(const std::vector<SnapshotPart>& parts,
        State::AssetForm form, const std::shared_ptr<Buffers::LayerTable>& table,
        const std::vector<std::shared_ptr<Core::VKImage>>& textures,
        const std::filesystem::path& directory, const std::string& stem, TableFiles& tables,
        std::span<const Nodes::Network::MeshSlot> surfaces = {})
    {
        if (std::ranges::none_of(parts, [](const auto& part) { return part.mesh.has_value(); })) {
            return std::nullopt;
        }
        const auto assembly = snapshot_assembly(parts);
        const std::string file = stem + ".glb";
        auto record = held(assembly && IO::save_mesh(assembly, (directory / file).string()), file, form);
        if (record && std::ranges::any_of(surfaces, [](const auto& slot) { return slot.refinement != nullptr; })) {
            const std::string split = stem + "_surface.npz";
            if (!IO::Detail::write_surface_file((directory / split).string(), surfaces)) {
                return std::nullopt;
            }
            record->surface = split;
        }
        if (!record || (!table && textures.empty())) {
            return record;
        }

        if (textures.empty()) {
            if (const auto found = tables.find(table.get()); found != tables.end()) {
                record->table = found->second;
                return record;
            }
        }
        const std::string layers = stem + ".npz";
        if (!IO::Detail::write_layer_file((directory / layers).string(), table, textures)) {
            return std::nullopt;
        }
        record->table = layers;
        if (textures.empty()) {
            tables.emplace(table.get(), layers);
        }
        return record;
    }

    std::optional<State::AssetRecord> snapshot_mesh(const std::shared_ptr<Buffers::MeshBuffer>& buffer,
        const std::filesystem::path& directory, const std::string& stem, TableFiles& tables)
    {
        const SnapshotPart part {
            .mesh = buffer->get_mesh_data(),
            .skin = buffer->get_skin(),
            .morphs = buffer->get_morphs(),
            .sets = buffer->get_vertex_sets(),
        };
        std::vector<std::shared_ptr<Core::VKImage>> textures;
        if (buffer->has_diffuse_texture()) {
            textures.push_back(buffer->get_diffuse_texture());
        }
        auto record = snapshot_parts({ part }, State::AssetForm::Mesh, buffer->get_layer_table(), textures,
            directory, stem, tables);
        if (record) {
            auto slot = slot_record("mesh", glm::mat4(1.0F), buffer->get_palette(), part.skin);
            slot.texture = buffer->get_layer_entry();
            slot.morph_weights = buffer->get_morph_weights();
            record->instances.push_back(std::move(slot));
        }
        return record;
    }

    std::optional<State::AssetRecord> snapshot_network(const std::shared_ptr<Buffers::MeshNetworkBuffer>& buffer,
        const std::filesystem::path& directory, const std::string& stem, TableFiles& tables)
    {
        const auto network = buffer->get_network();
        if (!network) {
            return std::nullopt;
        }

        std::vector<SnapshotPart> parts;
        std::vector<State::InstanceRecord> records;
        std::vector<std::shared_ptr<Core::VKImage>> textures { buffer->get_diffuse_texture() };
        for (const auto& slot : network->slots()) {
            /** A split mesh that deforms is written as the coarse one its skin and targets cover. */
            const bool coarse = slot.refinement && slot.coarse_rest && (slot.skin || slot.morphs);
            std::optional<Kakshya::MeshData> mesh;
            if (coarse) {
                mesh = Kakshya::MeshData::from_vertices(*slot.coarse_rest,
                    std::span<const uint32_t>(slot.refinement->tables().coarse_triangles));
            } else if (slot.node) {
                mesh = slot.node->get_mesh_data();
            }
            parts.push_back({
                .mesh = std::move(mesh),
                .parent = slot.parent_index,
                .local = slot.local_transform,
                .skin = slot.skin,
                .morphs = slot.morphs,
                .sets = coarse ? nullptr : slot.vertex_sets,
                .joints = slot.joints,
            });
            auto palette = buffer->get_slot_palette(slot.index);
            if (palette.empty()) {
                palette = slot.palette;
            }
            auto record = slot_record(slot.name, slot.local_transform,
                slot.joints.empty() ? palette : std::vector<glm::mat4> {}, slot.skin);
            record.texture = slot.entry;
            record.morph_weights = slot.morph_weights;
            record.visible = slot.visible;
            records.push_back(std::move(record));
            textures.push_back(slot.diffuse_texture);
        }
        if (std::ranges::none_of(textures, [](const auto& texture) { return texture != nullptr; })) {
            textures.clear();
        }

        auto record = snapshot_parts(parts, State::AssetForm::Network, buffer->get_layer_table(), textures,
            directory, stem, tables, network->slots());
        if (record) {
            record->instances = std::move(records);
        }
        return record;
    }

    std::optional<State::AssetRecord> snapshot_instances(
        const std::shared_ptr<Buffers::InstanceNetworkBuffer>& buffer,
        const std::filesystem::path& directory, const std::string& stem, TableFiles& tables)
    {
        const auto network = buffer->get_network();
        if (!network || network->slot_count() == 0) {
            return std::nullopt;
        }
        const auto& first = network->get_slot(0);
        const auto node = std::dynamic_pointer_cast<Nodes::GpuSync::MeshWriterNode>(first.node);
        const auto mesh = node ? node->get_mesh_data() : std::nullopt;
        if (!mesh) {
            return std::nullopt;
        }

        const SnapshotPart part { .mesh = mesh, .skin = first.skin, .morphs = first.morphs, .sets = first.vertex_sets };
        const std::array<Nodes::Network::MeshSlot, 1> surface { Nodes::Network::MeshSlot {
            .node = node,
            .vertex_sets = first.vertex_sets,
            .refinement = first.refinement,
        } };
        auto record = snapshot_parts({ part }, State::AssetForm::Instances, buffer->get_layer_table(),
            buffer->get_instance_textures(), directory, stem, tables, surface);
        if (!record) {
            return std::nullopt;
        }
        for (const auto& slot : network->slots()) {
            auto instance = slot_record(slot.name, slot.transform, slot.palette, first.skin);
            instance.tint = slot.tint;
            instance.scalar = slot.scalar;
            instance.texture = slot.texture;
            instance.morph_weights = slot.morph_weights;
            instance.visible = slot.visible;
            record->instances.push_back(std::move(instance));
        }
        return record;
    }

    std::optional<State::AssetRecord> snapshot_texture(
        const std::shared_ptr<Buffers::TextureBuffer>& buffer,
        const std::filesystem::path& directory, const std::string& stem)
    {
        const auto image = IO::download_texture_buffer(buffer);
        if (!image) {
            return std::nullopt;
        }
        const std::string file = stem + (std::holds_alternative<std::vector<float>>(image->pixels) ? ".exr" : ".png");
        const std::string path = (directory / file).string();
        const auto writer = IO::ImageWriterRegistry::instance().create_writer(path);
        return held(writer && writer->write(path, *image, IO::ImageWriteOptions {}), file, State::AssetForm::Texture);
    }

    std::optional<State::AssetRecord> snapshot_nodes(
        const std::shared_ptr<Buffers::GeometryBuffer>& buffer,
        const std::filesystem::path& directory, const std::string& stem)
    {
        const auto node = buffer->get_geometry_node();
        const auto layout = node ? node->get_vertex_layout() : std::nullopt;
        if (!layout) {
            return std::nullopt;
        }

        std::vector<Kakshya::DataVariant> channels;
        Kakshya::VertexInsertion insertion(channels);
        if (!insertion.insert_interleaved(node->get_vertex_data(), *layout)) {
            return std::nullopt;
        }
        const auto at = std::ranges::find_if(layout->attributes, [](const auto& attribute) {
            return attribute.component_modality == Kakshya::DataModality::VERTEX_POSITIONS_3D;
        });
        if (at == layout->attributes.end()) {
            return std::nullopt;
        }
        const auto* positions = std::get_if<std::vector<glm::vec3>>(
            &channels[static_cast<size_t>(at - layout->attributes.begin())]);
        if (!positions || positions->empty()) {
            return std::nullopt;
        }

        const auto topology = buffer->get_render_config().topology;
        return snapshot_spatial(directory, stem, [&](IO::SpatialCache& cache) {
            return cache.write("geometry", IO::SpatialSample { .topology = topology, .positions = *positions });
        });
    }

    std::optional<State::AssetRecord> write_snapshot(
        const std::shared_ptr<Buffers::VKBuffer>& buffer,
        const std::filesystem::path& directory, const std::string& stem, TableFiles& tables)
    {
        if (const auto mesh = std::dynamic_pointer_cast<Buffers::MeshBuffer>(buffer)) {
            return snapshot_mesh(mesh, directory, stem, tables);
        }
        if (const auto network = std::dynamic_pointer_cast<Buffers::MeshNetworkBuffer>(buffer)) {
            return snapshot_network(network, directory, stem, tables);
        }
        if (const auto computed = std::dynamic_pointer_cast<Buffers::ComputeMeshBuffer>(buffer)) {
            const SnapshotPart part { .mesh = IO::download_compute_mesh(computed) };
            std::vector<std::shared_ptr<Core::VKImage>> textures;
            if (computed->has_diffuse_texture()) {
                textures.push_back(computed->get_diffuse_texture());
            }
            auto record = snapshot_parts({ part }, State::AssetForm::Mesh, nullptr, textures, directory, stem, tables);
            if (record) {
                record->instances.push_back(slot_record("mesh", glm::mat4(1.0F), {}, nullptr));
            }
            return record;
        }
        if (const auto instances = std::dynamic_pointer_cast<Buffers::InstanceNetworkBuffer>(buffer)) {
            return snapshot_instances(instances, directory, stem, tables);
        }
        if (const auto volume = std::dynamic_pointer_cast<Buffers::VolumeGridBuffer>(buffer)) {
            const std::string file = stem + ".vdb";
            auto record = held(IO::save_volume(volume, (directory / file).string()), file, State::AssetForm::Volume);
            if (record) {
                record->resolution = { volume->get_width(), volume->get_height(), volume->get_depth() };
                record->bounds_min = volume->get_bounds().min;
                record->bounds_max = volume->get_bounds().max;
                if (const auto placement = volume->get_placement(); placement != glm::mat4(1.0F)) {
                    append_matrix(record->placement, placement);
                }
            }
            return record;
        }
        if (const auto texture = std::dynamic_pointer_cast<Buffers::TextureBuffer>(buffer)) {
            return snapshot_texture(texture, directory, stem);
        }
        if (const auto network = std::dynamic_pointer_cast<Buffers::NetworkGeometryBuffer>(buffer)) {
            return snapshot_spatial(directory, stem, [&](IO::SpatialCache& cache) {
                return IO::write_network_geometry_buffer_sample(cache, "geometry", network);
            });
        }
        if (const auto recorded = std::dynamic_pointer_cast<Buffers::RecordedGeometryBuffer>(buffer)) {
            const auto frame = recorded->current_frame();
            if (!frame) {
                return std::nullopt;
            }
            const auto positions = frame->vertices | std::views::transform(&Kakshya::Vertex::position) | std::ranges::to<std::vector>();
            const auto attributes = Kakshya::spatial_attributes(*frame);
            return snapshot_spatial(directory, stem, [&](IO::SpatialCache& cache) {
                return cache.write("geometry",
                    IO::SpatialSample { .topology = frame->topology,
                        .positions = positions,
                        .vertex_counts_per_curve = frame->vertex_counts_per_curve,
                        .ids = frame->ids,
                        .velocities = frame->velocities,
                        .attributes = attributes });
            });
        }
        if (const auto geometry = std::dynamic_pointer_cast<Buffers::GeometryBuffer>(buffer)) {
            return snapshot_nodes(geometry, directory, stem);
        }
        return std::nullopt;
    }

    /** The snapshot folders a schema's assets live in. */
    template <typename Schema>
    std::set<std::string> snapshot_folders(const std::string& json_path)
    {
        std::set<std::string> folders;
        std::error_code ec;
        if (!std::filesystem::exists(json_path, ec)) {
            return folders;
        }
        IO::JSONSerializer serializer;
        if (const auto previous = serializer.read<Schema>(json_path)) {
            for (const auto& asset : previous->assets) {
                const auto folder = std::filesystem::path(asset.file).parent_path().generic_string();
                if (asset.snapshot && folder.starts_with("assets") && folder.find('/') == std::string::npos) {
                    folders.insert(folder);
                }
            }
            for (const auto& motion : previous->motions) {
                const auto folder = std::filesystem::path(motion.file).parent_path().generic_string();
                if (motion.snapshot && folder.starts_with("assets") && folder.find('/') == std::string::npos) {
                    folders.insert(folder);
                }
            }
        }
        return folders;
    }

    /** Remove the folders an earlier save of the same state wrote and the new one no longer names. */
    void discard_folders(const std::filesystem::path& directory, const std::set<std::string>& earlier,
        const std::vector<State::AssetRecord>& current, const std::vector<State::MotionRecord>& motions)
    {
        for (const auto& folder : earlier) {
            const auto in_folder = [&folder](const auto& record) {
                return record.snapshot && std::filesystem::path(record.file).parent_path().generic_string() == folder;
            };
            if (!std::ranges::any_of(current, in_folder) && !std::ranges::any_of(motions, in_folder)) {
                std::error_code ec;
                std::filesystem::remove_all(directory / folder, ec);
            }
        }
    }

} // namespace

std::string StateEncoder::buffer_name(const std::shared_ptr<Buffers::VKBuffer>& buffer) const
{
    return m_bindings && buffer ? bound_name(m_bindings->buffers, buffer) : std::string {};
}

std::string StateEncoder::window_name(const std::shared_ptr<Core::Window>& window) const
{
    return m_bindings && window ? bound_name(m_bindings->windows, window) : std::string {};
}

std::string StateEncoder::source_name(const std::shared_ptr<Vruta::NetworkSource>& source) const
{
    return m_bindings && source ? bound_name(m_bindings->sources, source) : std::string {};
}

State::EntityRecord StateEncoder::sink_records(const Fabric& fabric, uint32_t id) const
{
    State::EntityRecord record;
    record.id = id;
    if (const auto emitter = fabric.get_emitter(id)) {
        fill_sinks(record, *emitter, m_bindings.get());
    } else if (const auto agent = fabric.get_agent(id)) {
        fill_sinks(record, *agent, m_bindings.get());
    }
    return record;
}

State::WiringRecord StateEncoder::build_wiring(const Fabric& fabric, uint32_t id) const
{
    State::WiringRecord rec;
    const Wiring* w = fabric.wiring_for(id);
    if (!w) {
        rec.lost.emplace_back("an unfinished wiring");
        return rec;
    }

    const auto keep = [&rec](const Reflect::FunctionCall& call, bool exists, std::string_view what) {
        if (exists && call.first.empty()) {
            rec.lost.emplace_back(what);
        }
        return Reflect::record_of(call);
    };

    rec.interval = w->interval();
    rec.duration = w->duration();
    if (w->times_count() > 1) {
        rec.times = w->times_count();
    }
    rec.configurations = Reflect::records_of(w->m_trail.calls());
    for (size_t i = 0; i < w->move_steps().size(); ++i) {
        if (std::ranges::find(w->m_configured_steps, i) == w->m_configured_steps.end()) {
            const auto& step = w->move_steps()[i];
            rec.steps.push_back({ .position = step.position, .delay_seconds = step.delay_seconds });
        }
    }
    if (rec.interval || !rec.steps.empty()) {
        rec.interval_token = w->m_metro_token;
    }
    if (rec.duration) {
        rec.duration_token = w->m_duration_token;
    }

    if (w->event_factory()) {
        rec.factory_kind = State::FactoryKind::Event;
    } else if (std::holds_alternative<Wiring::SoundFactory>(w->factory())) {
        rec.factory_kind = State::FactoryKind::Sound;
    } else if (std::holds_alternative<Wiring::GraphicsFactory>(w->factory())) {
        rec.factory_kind = State::FactoryKind::Graphics;
    } else if (std::holds_alternative<Wiring::CrossFactory>(w->factory())) {
        rec.factory_kind = State::FactoryKind::Cross;
    } else if (std::holds_alternative<Wiring::FreeFactory>(w->factory())) {
        rec.factory_kind = State::FactoryKind::Free;
    } else if (std::holds_alternative<Wiring::Script>(w->factory())) {
        rec.factory_kind = State::FactoryKind::Script;
        rec.script_token = w->m_script_token;
    }
    if (w->m_worker) {
        rec.worker.emplace();
        if (*w->m_worker != Vruta::WorkerId {}) {
            if (m_bindings) {
                for (const auto& [name, worker] : m_bindings->workers) {
                    if (worker == *w->m_worker) {
                        rec.worker = name;
                    }
                }
            }
            if (rec.worker->empty()) {
                rec.lost.emplace_back("which worker it runs on, which has no bound name");
            }
        }
    }
    rec.factory = keep(w->factory_call(), rec.factory_kind != State::FactoryKind::None, "a factory");
    rec.place = keep(w->position_call(), w->has_position_fn(), "a placement source");

    rec.bound = w->has_bind();
    rec.bound_to_entity = w->m_bind_self;
    rec.bind_attach = keep(w->bind_attach_call(), rec.bound && !rec.bound_to_entity, "a bind function");
    rec.bind_detach = keep(w->bind_detach_call(), w->has_bind_detach(), "a bind detach function");
    rec.on_complete = keep(w->complete_call(), static_cast<bool>(w->m_on_complete), "an on_complete function");
    rec.on_detach = keep(w->detach_call(), static_cast<bool>(w->m_on_detach), "an on_detach function");

    const auto windowed = [&](State::TriggerRecord& trigger, const std::shared_ptr<Core::Window>& window) {
        trigger.source = window_name(window);
        if (trigger.source.empty()) {
            rec.lost.emplace_back("a trigger whose window has no bound name");
            return false;
        }
        return true;
    };

    for (size_t index = 0; index < w->triggers().size(); ++index) {
        if (std::ranges::find(w->m_configured_triggers, index) != w->m_configured_triggers.end()) {
            continue;
        }
        std::visit([&](const auto& trigger) {
            using T = std::decay_t<decltype(trigger)>;
            State::TriggerRecord record;
            if constexpr (std::is_same_v<T, Wiring::KeyTrigger>) {
                record.kind = State::TriggerKind::Key;
                record.key = trigger.key.key;
                record.modifiers = trigger.key.modifiers;
                record.held = trigger.held;
                record.callback = keep(trigger.release_call, trigger.on_release.has_value(), "a key release function");
                if (windowed(record, trigger.window)) {
                    rec.triggers.push_back(std::move(record));
                }
            } else if constexpr (std::is_same_v<T, Wiring::MouseTrigger>) {
                record.kind = State::TriggerKind::Mouse;
                record.button = trigger.button;
                record.held = trigger.held;
                record.callback = keep(trigger.release_call, trigger.on_release.has_value(), "a mouse release function");
                if (windowed(record, trigger.window)) {
                    rec.triggers.push_back(std::move(record));
                }
            } else if constexpr (std::is_same_v<T, Wiring::ScrollTrigger>) {
                record.kind = State::TriggerKind::Scroll;
                record.callback = keep(trigger.call, true, "a scroll function");
                if (windowed(record, trigger.window)) {
                    rec.triggers.push_back(std::move(record));
                }
            } else if constexpr (std::is_same_v<T, Wiring::WindowEventTrigger>) {
                record.kind = State::TriggerKind::WindowEvent;
                record.event_type = trigger.filter.event_type;
                record.key = trigger.filter.key_code;
                record.button = trigger.filter.button;
                record.modifiers = trigger.filter.modifiers;
                if (windowed(record, trigger.window)) {
                    rec.triggers.push_back(std::move(record));
                }
            } else if constexpr (std::is_same_v<T, Wiring::NetworkTrigger>) {
                record.kind = State::TriggerKind::Network;
                record.source = source_name(trigger.source);
                if (trigger.accept) {
                    rec.lost.emplace_back("a network trigger with a message function");
                } else if (record.source.empty()) {
                    rec.lost.emplace_back("a network trigger whose source has no bound name");
                } else {
                    rec.triggers.push_back(std::move(record));
                }
            } else if constexpr (std::is_same_v<T, Wiring::ConditionTrigger>) {
                record.kind = State::TriggerKind::Condition;
                record.token = trigger.token;
                record.callback = keep(trigger.call, true, "a condition");
                if (!record.callback.name.empty()) {
                    rec.triggers.push_back(std::move(record));
                }
            } else if constexpr (std::is_same_v<T, Wiring::BroadcastTrigger>) {
                record.kind = State::TriggerKind::Course;
                if (m_bindings) {
                    for (const auto& [name, course] : m_bindings->courses) {
                        if (const auto kind = course ? course->subscription(trigger.source.get()) : std::nullopt) {
                            record.source = name;
                            record.course_event = kind;
                        }
                    }
                }
                if (record.source.empty()) {
                    rec.lost.emplace_back("a broadcast trigger that is not a bound course's event");
                } else {
                    if (trigger.receives) {
                        rec.lost.emplace_back("the receive function of a course trigger");
                    }
                    rec.triggers.push_back(std::move(record));
                }
            }
        },
            w->triggers()[index]);
    }

    for (const auto& what : rec.lost) {
        MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
            "StateEncoder: entity {} loses {}", id, what);
    }
    return rec;
}

std::vector<State::AssetRecord> StateEncoder::save_assets(const std::string& directory) const
{
    std::vector<State::AssetRecord> records;
    if (!m_bindings) {
        return records;
    }

    namespace fs = std::filesystem;
    std::string folder;
    const auto snapshot_folder = [&]() -> const std::string& {
        if (folder.empty()) {
            folder = "assets";
            for (uint32_t n = 1; fs::exists(fs::path(directory) / folder); ++n) {
                folder = "assets_" + std::to_string(n);
            }
            std::error_code ec;
            fs::create_directories(fs::path(directory) / folder, ec);
        }
        return folder;
    };

    TableFiles tables;
    for (const auto& [name, buffer] : m_bindings->buffers) {
        if (const auto declared = m_bindings->assets.find(name); declared != m_bindings->assets.end()) {
            const auto& source = declared->second;
            if (!source.make.first.empty()) {
                records.push_back({
                    .name = name,
                    .form = State::AssetForm::Call,
                    .make = Reflect::record_of(source.make),
                });
                continue;
            }
            records.push_back({
                .name = name,
                .file = source.file,
                .form = source.row ? State::AssetForm::Part : State::AssetForm::Mesh,
                .index = source.row.value_or(source.mesh),
            });
            records.back().realize = Reflect::record_of(source.realize);
            if (source.realize_bounds) {
                records.back().bounds_min = source.realize_bounds->min;
                records.back().bounds_max = source.realize_bounds->max;
            }
            continue;
        }

        const bool plain = name.find_first_of("/\\") == std::string::npos && name != "." && name != "..";
        const std::string stem = snapshot_folder() + "/"
            + (plain ? name : "asset_" + std::to_string(records.size()));
        if (auto record = write_snapshot(buffer, directory, stem, tables)) {
            record->name = name;
            record->snapshot = true;
            records.push_back(std::move(*record));
        } else {
            MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                "StateEncoder: buffer '{}' could not be written as a snapshot", name);
        }
    }
    return records;
}

std::vector<State::MotionRecord> StateEncoder::save_motions(
    const std::string& directory, const std::vector<std::pair<std::string, const Fabric*>>& fabrics) const
{
    std::vector<State::MotionRecord> records;
    if (!m_bindings) {
        return records;
    }

    namespace fs = std::filesystem;
    std::string folder;
    for (const auto& [name, source] : m_bindings->motions) {
        State::MotionRecord record {
            .name = name,
            .file = source.file,
            .motion = source.motion,
            .edge = source.edge,
            .courses = source.courses,
            .buffers = source.buffers,
            .rows = source.rows,
        };
        record.realize = Reflect::record_of(source.realize);
        if (source.realize_bounds) {
            record.bounds_min = source.realize_bounds->min;
            record.bounds_max = source.realize_bounds->max;
        }

        if (record.file.empty()) {
            if (folder.empty()) {
                folder = "assets";
                for (uint32_t n = 1; fs::exists(fs::path(directory) / folder); ++n) {
                    folder = "assets_" + std::to_string(n);
                }
                std::error_code ec;
                fs::create_directories(fs::path(directory) / folder, ec);
            }
            record.file = folder + "/" + name + ".glb";
            record.snapshot = true;
            if (!source.assembly || !IO::save_mesh(source.assembly, (fs::path(directory) / record.file).string())) {
                MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                    "StateEncoder: the assembly of motion '{}' could not be written, so it is not saved", name);
                continue;
            }
        }

        for (const auto& [row, member] : source.carried) {
            std::visit([&](const auto& weak) {
                const auto live = weak.lock();
                if (!live) {
                    return;
                }
                for (const auto& [label, fabric] : fabrics) {
                    using Principal = typename std::decay_t<decltype(live)>::element_type;
                    bool here = false;
                    if constexpr (std::is_same_v<Principal, Emitter>) {
                        here = fabric->get_emitter(live->id()) == live;
                    } else if constexpr (std::is_same_v<Principal, Sensor>) {
                        here = fabric->get_sensor(live->id()) == live;
                    } else {
                        here = fabric->get_agent(live->id()) == live;
                    }
                    if (here) {
                        bool released = false;
                        if constexpr (std::is_same_v<Principal, Agent>) {
                            const auto locus = std::dynamic_pointer_cast<Locus>(live);
                            released = locus && locus->view()
                                && (locus->is_following() || locus->view()->drives(locus->driver()));
                        }
                        record.carried.push_back(
                            { .row = row, .fabric = label, .entity = live->id(), .released = released });
                        return;
                    }
                }
                MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                    "StateEncoder: motion '{}' carries a principal of no saved Fabric", name);
            },
                member);
        }
        records.push_back(std::move(record));
    }
    return records;
}

std::vector<State::CourseRecord> StateEncoder::save_courses() const
{
    std::vector<State::CourseRecord> records;
    if (!m_bindings) {
        return records;
    }

    for (const auto& [name, course] : m_bindings->courses) {
        if (!course) {
            continue;
        }
        State::CourseRecord record {
            .name = name,
            .time = course->time(),
            .paused = course->paused(),
        };
        record.step_rate = course->step_rate();
        if (course->advanced()) {
            record.playback = course->playback();
        }
        if (const auto followed = course->following()) {
            for (const auto& [other, held] : m_bindings->courses) {
                if (held == followed->first) {
                    record.follows = other;
                    record.follow_offset = followed->second;
                }
            }
        }
        course->store().for_each([&record](std::string_view control, const ControlValue& slot) {
            if (!slot.has_value()) {
                return;
            }
            if (auto text = Reflect::control_text(slot); !text.empty()) {
                record.controls.emplace(std::string(control), std::move(text));
            }
        });

        const auto held = course->get<Kriya::CourseControls>();
        if (const auto range = held.range.value()) {
            record.range_in = range->in;
            record.range_out = range->out;
        }
        record.configurations = Reflect::records_of(course->configurations());
        if (record.configurations.empty()) {
            if (const auto map = held.time_map.value(); map && map->fn && record.follows.empty()) {
                record.lost.emplace_back("its time map");
            }
            if (const auto map = held.repeat.value(); map && map->fn) {
                record.lost.emplace_back("its repeat");
            }
        }
        for (const auto& marker : course->markers()) {
            record.markers.push_back({ .name = marker.name, .time = marker.time });
        }
        for (const auto& what : record.lost) {
            MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                "StateEncoder: course '{}' loses {}", name, what);
        }
        records.push_back(std::move(record));
    }
    return records;
}

std::optional<State::ViewSinkRecord> StateEncoder::sink_of(
    const Fabric& fabric, const std::shared_ptr<Buffers::RenderProcessor>& renderer) const
{
    const auto among = [&renderer](uint32_t id, const auto& entity) -> std::optional<State::ViewSinkRecord> {
        uint32_t place = 0;
        for (const auto& sink : entity->render_sinks()) {
            if (entity->made_by_configure(sink.buf)) {
                continue;
            }
            if (sink.renderer == renderer) {
                return State::ViewSinkRecord { .entity = id, .sink = place };
            }
            ++place;
        }
        return std::nullopt;
    };

    for (const uint32_t id : fabric.all_ids()) {
        if (const auto emitter = fabric.get_emitter(id)) {
            if (auto found = among(id, emitter)) {
                return found;
            }
        } else if (const auto agent = fabric.get_agent(id)) {
            if (auto found = among(id, agent)) {
                return found;
            }
        }
    }
    return std::nullopt;
}

std::string StateEncoder::class_name(const Agent& agent) const
{
    if (m_bindings) {
        for (const auto& [name, registered] : m_bindings->agents) {
            if (registered.type == std::type_index(typeid(agent))) {
                return name;
            }
        }
    }
    return {};
}

std::string StateEncoder::class_name(const Expanse& expanse) const
{
    if (m_bindings) {
        for (const auto& [name, registered] : m_bindings->expanses) {
            if (registered.type == std::type_index(typeid(expanse))) {
                return name;
            }
        }
    }
    return {};
}

template <typename Entity>
void StateEncoder::fill_attachment(State::EntityRecord& record, const Entity& entity, const Fabric& fabric) const
{
    if (!entity.m_attachment) {
        return;
    }
    if (const auto& holder = entity.m_attachment->holder) {
        const auto saved = std::visit([&fabric](const auto& held) -> std::optional<uint32_t> {
            const auto live = held.lock();
            if (!live) {
                return std::nullopt;
            }
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(*live)>, Agent>) {
                return fabric.get_agent(live->id()) == live ? std::optional<uint32_t> { live->id() } : std::nullopt;
            } else {
                return fabric.get_emitter(live->id()) == live ? std::optional<uint32_t> { live->id() } : std::nullopt;
            }
        },
            *holder);
        if (!saved) {
            MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                "StateEncoder: entity {} is attached to an entity that is not in its Fabric", record.id);
            return;
        }
        const auto& config = entity.m_attachment->config;
        record.attach = State::AttachRecord {
            .index = config.index, .slot = config.slot, .offset = config.offset, .on_move = config.on_move, .holder = saved, .turns = config.turns
        };
        return;
    }
    const auto name = buffer_name(entity.m_attachment->buf);
    if (name.empty()) {
        MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
            "StateEncoder: entity {} is attached to a buffer with no bound name", record.id);
        return;
    }
    const auto& config = entity.m_attachment->config;
    record.attach = State::AttachRecord {
        .buffer = name,
        .index = config.index,
        .slot = config.slot,
        .offset = config.offset,
        .on_move = config.on_move,
        .turns = config.turns,
    };
}

template <typename Record>
void StateEncoder::fill_expanse(Record& record, const Expanse& expanse) const
{
    record.contains = Reflect::record_of(expanse.fn_call());
    record.on_enter = Reflect::record_of(expanse.on_enter_fn_call());
    record.on_exit = Reflect::record_of(expanse.on_exit_fn_call());
    if (const auto box = expanse.bounds()) {
        record.bounds_min = box->min;
        record.bounds_max = box->max;
    }

    std::shared_ptr<Buffers::VKBuffer> wrapped;
    if (const auto* hull = dynamic_cast<const Hull*>(&expanse)) {
        record.subkind = "hull";
        record.collection = hull->m_collection;
        wrapped = hull->m_buf;
    } else if (const auto* mantle = dynamic_cast<const Mantle*>(&expanse)) {
        record.subkind = "mantle";
        record.fit_name = Reflect::enum_to_lowercase_string(
            quantity_value<Portal::Graphics::FitMode>(mantle->m_mantle.fit)
                .value_or(Portal::Graphics::FitMode::STRETCH));
        wrapped = mantle->m_look.buf;
    }

    if (auto registered = class_name(expanse); !registered.empty()) {
        record.subkind = std::move(registered);
        wrapped = nullptr;
    }
    record.configurations = Reflect::records_of(expanse.configurations());
    if ((!expanse.m_perceptions.empty() || !expanse.m_entries.empty() || !expanse.m_exits.empty()
            || !expanse.m_insides.empty())
        && expanse.configurations().empty()) {
        MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
            "StateEncoder: typed perceptions or actions of an Expanse were not added through configure() and are lost");
    }
    record.controls = controls_of(expanse.store());
    record.controls.erase("bounds");

    record.buffer = buffer_name(wrapped);
    if (wrapped && record.buffer.empty()) {
        MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
            "StateEncoder: {} wraps a buffer with no bound name", record.subkind);
    }
}

bool StateEncoder::encode(const Fabric& fabric, const std::string& base_path)
{
    return encode_fabric(fabric, base_path, {});
}

bool StateEncoder::encode_fabric(
    const Fabric& fabric,
    const std::string& base_path,
    const std::unordered_set<const Expanse*>& tapestry_owned,
    IO::StagedFileSet* staged)
{
    m_last_error.clear();

    // -------------------------------------------------------------------------
    // One record per entity, in id order. Its state is its controls.
    // -------------------------------------------------------------------------
    std::vector<State::EntityRecord> entities;

    auto ids = fabric.all_ids();
    std::ranges::sort(ids);

    for (uint32_t id : ids) {
        const auto k = fabric.kind(id);
        State::EntityRecord ent;
        ent.id = id;
        ent.kind = State::kind_to_string(k);
        ent.wiring = build_wiring(fabric, id);

        switch (k) {
        case Fabric::Kind::Emitter: {
            auto e = fabric.get_emitter(id);
            if (!e) {
                continue;
            }
            ent.controls = controls_of(e->store());
            ent.influence = named_call(e->fn_call(), static_cast<bool>(e->fn()), "the function of Emitter", id);
            fill_sinks(ent, *e, m_bindings.get());
            ent.configurations = Reflect::records_of(e->configurations());
            if (e->m_influence && e->configurations().empty()) {
                MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                    "StateEncoder: the typed influence of Emitter {} was not set through configure() and is lost", id);
            }
            fill_attachment(ent, *e, fabric);
            break;
        }
        case Fabric::Kind::Sensor: {
            auto s = fabric.get_sensor(id);
            if (!s) {
                continue;
            }
            ent.controls = controls_of(s->store());
            ent.perception = named_call(s->fn_call(), static_cast<bool>(s->fn()), "the function of Sensor", id);
            ent.configurations = Reflect::records_of(s->configurations());
            if (s->m_perception && s->configurations().empty()) {
                MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                    "StateEncoder: the typed perception of Sensor {} was not set through configure() and is lost", id);
            }
            break;
        }
        case Fabric::Kind::Agent: {
            auto a = fabric.get_agent(id);
            if (!a) {
                continue;
            }
            ent.controls = controls_of(a->store());
            ent.influence = named_call(a->influence_fn_call(), static_cast<bool>(a->influence_fn()),
                "the influence function of Agent", id);
            ent.perception = named_call(a->perception_fn_call(), static_cast<bool>(a->perception_fn()),
                "the perception function of Agent", id);
            fill_sinks(ent, *a, m_bindings.get());
            ent.configurations = Reflect::records_of(a->configurations());
            if ((!a->m_influences.empty() || !a->m_perceptions.empty()) && a->configurations().empty()) {
                MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                    "StateEncoder: typed influences or perceptions of Agent {} were not added through configure() and are lost", id);
            }
            fill_attachment(ent, *a, fabric);

            if (auto locus = std::dynamic_pointer_cast<Locus>(a)) {
                ent.subkind = "locus";
                const auto& nav = locus->nav();
                ent.locus_nav = State::LocusNavRecord {
                    .eye = nav.eye,
                    .target = nav.eye + glm::vec3 { std::cos(nav.pitch) * std::sin(nav.yaw), std::sin(nav.pitch), std::cos(nav.pitch) * std::cos(nav.yaw) },
                    .fov = nav.fov_radians,
                    .near_plane = nav.near_plane,
                    .far_plane = nav.far_plane,
                    .speed = nav.move_speed,
                    .mouse_sensitivity = nav.mouse_sensitivity,
                    .scroll_speed = nav.scroll_speed,
                };
                for (const auto& awaited : locus->awaited_view_buffers()) {
                    if (auto name = buffer_name(awaited); !name.empty()) {
                        ent.view_targets.push_back(std::move(name));
                    } else {
                        MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                            "StateEncoder: Locus {} awaits a buffer with no bound name", id);
                    }
                }
                for (const auto& proc : locus->view_targets()) {
                    std::string name;
                    if (m_bindings) {
                        for (const auto& [bound, buffer] : m_bindings->buffers) {
                            if (buffer && buffer->get_render_processor() == proc) {
                                name = bound;
                                break;
                            }
                        }
                    }
                    if (!name.empty()) {
                        ent.view_targets.push_back(std::move(name));
                    } else if (const auto sink = sink_of(fabric, proc)) {
                        ent.view_sinks.push_back(*sink);
                    } else {
                        MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                            "StateEncoder: Locus {} views a renderer of no bound buffer or entity sink", id);
                    }
                }
            } else if (auto presence = std::dynamic_pointer_cast<Presence>(a)) {
                ent.subkind = "presence";
                ent.radiate = named_call(presence->radiate_fn_call(), static_cast<bool>(presence->radiate_fn()),
                    "the radiate function of Presence", id);
                if (!presence->falloff_curve() && presence->configurations().empty()) {
                    MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                        "StateEncoder: Presence {} has a custom falloff, which is not encoded", id);
                }
            }
            if (auto registered = class_name(*a); !registered.empty()) {
                ent.subkind = std::move(registered);
            }
            if (auto locus = std::dynamic_pointer_cast<Locus>(a); locus && locus->view()) {
                for (const uint32_t earlier : ids) {
                    if (earlier == id) {
                        break;
                    }
                    if (fabric.kind(earlier) != Fabric::Kind::Agent) {
                        continue;
                    }
                    const auto other = std::dynamic_pointer_cast<Locus>(fabric.get_agent(earlier));
                    if (other && other->view() == locus->view()) {
                        ent.view_of = earlier;
                        break;
                    }
                }
            }
            if (auto locus = std::dynamic_pointer_cast<Locus>(a); locus && locus->is_following()) {
                if (const auto followed = locus->following()) {
                    for (const uint32_t other : ids) {
                        const auto leader = fabric.kind(other) == Fabric::Kind::Agent
                            ? std::dynamic_pointer_cast<Locus>(fabric.get_agent(other))
                            : nullptr;
                        if (leader && other != id && leader->view() == followed->first) {
                            ent.follows_view = other;
                            append_matrix(ent.follow_offset, followed->second);
                            break;
                        }
                    }
                }
                if (!ent.follows_view && locus->configurations().empty()) {
                    MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                        "StateEncoder: Locus {} follows a function or a viewpoint of no saved Locus, which is not encoded", id);
                }
            }
            break;
        }
        }

        entities.push_back(std::move(ent));
    }

    // -------------------------------------------------------------------------
    // The picture: a column per entity, a value per numeric component of every
    // control any entity holds, ordered by control name.
    // -------------------------------------------------------------------------
    std::map<std::string, size_t> widths;
    std::vector<std::map<std::string, std::vector<double>>> numbers(entities.size());

    for (size_t i = 0; i < entities.size(); ++i) {
        for (const auto& [name, text] : entities[i].controls) {
            auto parsed = Reflect::parse_numbers<double>(text);
            if (!parsed || parsed->empty()) {
                continue;
            }
            const size_t held = widths.try_emplace(name, parsed->size()).first->second;
            if (held != parsed->size()) {
                MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                    "StateEncoder: entity {} holds control '{}' with {} numbers where another holds {}, left out of the image",
                    entities[i].id, name, parsed->size(), held);
                continue;
            }
            numbers[i].emplace(name, std::move(*parsed));
        }
    }

    std::vector<State::ComponentRecord> components;
    std::map<std::string, size_t> first_component;
    for (const auto& [name, width] : widths) {
        first_component.emplace(name, components.size());
        for (size_t c = 0; c < width; ++c) {
            components.push_back({ .name = name, .component = static_cast<uint32_t>(c) });
        }
    }

    std::vector<char> seen(components.size(), 0);
    for (const auto& column : numbers) {
        for (const auto& [name, values] : column) {
            const size_t base = first_component.at(name);
            for (size_t c = 0; c < values.size(); ++c) {
                bool initialized = seen[base + c] != 0;
                expand_range(components[base + c].range, static_cast<float>(values[c]), initialized);
                seen[base + c] = 1;
            }
        }
    }

    const auto width = static_cast<uint32_t>(entities.size());
    const auto rows = static_cast<uint32_t>(std::max<size_t>(1, (components.size() + State::k_channels - 1) / State::k_channels));

    IO::ImageData image;
    image.width = width;
    image.height = rows;
    image.channels = State::k_channels;
    image.format = Portal::Graphics::ImageFormat::RGBA32F;

    std::vector<float> pixels(static_cast<size_t>(width) * rows * State::k_channels, 0.0F);
    for (size_t i = 0; i < numbers.size(); ++i) {
        for (const auto& [name, values] : numbers[i]) {
            const size_t base = first_component.at(name);
            for (size_t c = 0; c < values.size(); ++c) {
                const size_t slot = base + c;
                const size_t row = slot / State::k_channels;
                const size_t channel = slot % State::k_channels;
                pixels[((row * width + i) * State::k_channels) + channel]
                    = normalize(static_cast<float>(values[c]), components[slot].range);
            }
        }
    }
    image.pixels = std::move(pixels);

    // -------------------------------------------------------------------------
    // Write EXR.
    // -------------------------------------------------------------------------
    const std::string exr_path = base_path + ".exr";
    const std::string json_path = base_path + ".json";

    const auto emit = [&](const std::string& path, const IO::StagedFileSet::WriteFn& writer) {
        bool written = false;
        if (staged == nullptr) {
            written = writer(path);
        } else {
            std::string error;
            written = staged->write(path, writer, error);
            if (!written && m_last_error.empty()) {
                m_last_error = error;
            }
        }
        if (!written) {
            MF_ERROR(Journal::Component::Nexus, Journal::Context::FileIO, m_last_error);
        }
        return written;
    };

    if (!entities.empty()) {
        const bool exr_written = emit(exr_path, [&](const std::string& path) {
            auto writer = IO::ImageWriterRegistry::instance().create_writer(path);
            if (!writer) {
                m_last_error = "No ImageWriter registered for .exr";
                return false;
            }

            IO::ImageWriteOptions options;
            if (!writer->write(path, image, options)) {
                m_last_error = "EXR write failed: " + writer->get_last_error();
                return false;
            }
            return true;
        });
        if (!exr_written) {
            return false;
        }
    }

    // -------------------------------------------------------------------------
    // Build and write schema.
    // -------------------------------------------------------------------------
    const std::filesystem::path written_to = staged ? std::string {} : IO::resolve_write_path(json_path);
    const auto earlier = staged ? std::set<std::string> {} : snapshot_folders<State::FabricSchema>(written_to.string());

    State::FabricSchema schema;
    schema.version = State::k_schema_version;
    schema.fabric_name = fabric.name();
    schema.cell_size = fabric.m_cell_size;
    if (staged == nullptr) {
        schema.assets = save_assets(std::filesystem::path(IO::resolve_write_path(json_path)).parent_path().string());
        schema.courses = save_courses();
        schema.motions = save_motions(written_to.parent_path().string(), { { std::string {}, &fabric } });
    }
    schema.components = std::move(components);
    schema.entities = std::move(entities);

    for (uint32_t xid : fabric.all_expanse_ids()) {
        const auto x = fabric.get_expanse(xid);
        if (!x || tapestry_owned.contains(x.get()))
            continue;
        State::ExpanseRecord record { .id = xid };
        fill_expanse(record, *x);
        if (record.subkind.empty() && record.contains.name.empty() && !record.bounds_min) {
            MF_WARN(Journal::Component::Nexus, Journal::Context::FileIO,
                "StateEncoder: Expanse {} has neither a named predicate nor bounds, skipping", xid);
            continue;
        }
        schema.expanses.push_back(std::move(record));
    }

    IO::JSONSerializer ser;
    const bool json_written = emit(json_path, [&](const std::string& path) {
        if (!ser.write(path, schema)) {
            m_last_error = "Failed to write schema: " + ser.last_error();
            return false;
        }
        return true;
    });
    if (!json_written) {
        return false;
    }
    if (!staged) {
        discard_folders(written_to.parent_path(), earlier, schema.assets, schema.motions);
    }

    MF_INFO(Journal::Component::Nexus, Journal::Context::FileIO,
        "StateEncoder: wrote {} entities to {} + {}",
        schema.entities.size(), exr_path, json_path);

    return true;
}

namespace {

    /**
     * What each Fabric of a Tapestry is saved under: its name, or for an unnamed one the
     * first number from its place in the Tapestry up that no other is saved under.
     */
    std::vector<std::pair<std::string, const Fabric*>> saved_names(const Tapestry& tapestry)
    {
        std::unordered_set<std::string> taken;
        for (const auto& fabric : tapestry.all_fabrics()) {
            taken.insert(fabric->name());
        }

        std::vector<std::pair<std::string, const Fabric*>> names;
        names.reserve(tapestry.all_fabrics().size());
        for (const auto& fabric : tapestry.all_fabrics()) {
            std::string name = fabric->name();
            for (size_t number = names.size() + 1; name.empty(); ++number) {
                if (auto candidate = std::to_string(number); taken.insert(candidate).second) {
                    name = std::move(candidate);
                }
            }
            names.emplace_back(std::move(name), fabric.get());
        }
        return names;
    }

}

bool StateEncoder::encode(const Tapestry& tapestry, const std::string& base_dir, nlohmann::json user_state)
{
    m_last_error.clear();

    IO::StagedFileSet set(base_dir);
    const auto earlier = snapshot_folders<State::TapestrySchema>(
        (std::filesystem::path(set.directory()) / "tapestry.json").string());

    State::TapestrySchema schema;

    std::unordered_set<const Expanse*> tapestry_owned;
    for (const auto& [xname, xptr] : tapestry.all_expanses()) {
        tapestry_owned.insert(xptr.get());
    }

    const auto saved = saved_names(tapestry);
    for (const auto& [name, fabric] : saved) {
        if (!encode_fabric(*fabric, name, tapestry_owned, &set)) {
            return false;
        }

        schema.fabrics.push_back(State::FabricRef {
            .name = name,
            .base_path = (std::filesystem::path(set.directory()) / name).string(),
        });
    }

    for (const auto& [xname, xptr] : tapestry.all_expanses()) {
        State::TapestryExpanseRecord xrec { .name = xname };
        fill_expanse(xrec, *xptr);
        for (const auto& [name, fabric] : saved) {
            if (fabric->get_expanse(xptr->id()) == xptr) {
                xrec.fabric_names.push_back(name);
            }
        }
        schema.expanses.push_back(std::move(xrec));
    }

    schema.user_state = std::move(user_state);
    schema.assets = save_assets(set.directory());
    schema.courses = save_courses();
    schema.motions = save_motions(set.directory(), saved);

    IO::JSONSerializer ser;
    std::string error;
    const bool schema_staged = set.write(
        "tapestry.json",
        [&](const std::string& path) {
            if (!ser.write(path, schema)) {
                m_last_error = "Failed to write tapestry schema: " + ser.last_error();
                return false;
            }
            return true;
        },
        error);
    if (!schema_staged) {
        if (m_last_error.empty()) {
            m_last_error = error;
        }
        MF_ERROR(Journal::Component::Nexus, Journal::Context::FileIO, m_last_error);
        return false;
    }

    if (!set.commit(m_last_error)) {
        MF_ERROR(Journal::Component::Nexus, Journal::Context::FileIO, m_last_error);
        return false;
    }

    const std::string tapestry_path = (std::filesystem::path(set.directory()) / "tapestry.json").string();
    discard_folders(set.directory(), earlier, schema.assets, schema.motions);

    MF_INFO(Journal::Component::Nexus, Journal::Context::FileIO,
        "StateEncoder: wrote {} fabrics to {}", schema.fabrics.size(), tapestry_path);
    return true;
}

} // namespace MayaFlux::Nexus
