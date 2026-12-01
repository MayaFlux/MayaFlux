#include "ModelExport.hpp"

#include "MayaFlux/IO/FileWriter.hpp"
#include "MayaFlux/IO/Image/ImageExport.hpp"

#include "MayaFlux/Buffers/Geometry/ComputeMeshBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/MeshBuffer.hpp"
#include "MayaFlux/Buffers/Textures/LayerTable.hpp"
#include "MayaFlux/IO/Detail/IOTransitions.hpp"
#include "MayaFlux/Buffers/Network/MeshNetworkBuffer.hpp"
#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"

#include "MayaFlux/Nodes/Graphics/MeshWriterNode.hpp"
#include "MayaFlux/Nodes/Network/MeshNetwork.hpp"

#include "MayaFlux/Kakshya/NDData/MeshInsertion.hpp"
#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Kakshya/NDData/VertexPlacement.hpp"
#include "MayaFlux/Kakshya/Semantic/MeshAssemblyContainer.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include <chrono>

namespace MayaFlux::IO {

namespace {

    bool write_via_registry(
        const std::string& filepath,
        const std::vector<Kakshya::MeshData>& meshes,
        const ModelWriteOptions& options)
    {
        auto writer = ModelWriterRegistry::instance().create_writer(filepath);
        if (!writer) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "save_mesh: no writer registered for '{}'", filepath);
            return false;
        }

        const bool ok = writer->write(filepath, meshes, options);
        if (!ok) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "save_mesh: writer failed for '{}': {}", filepath, writer->get_last_error());
        } else {
            MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
                "save_mesh: wrote '{}'", filepath);
        }
        return ok;
    }

    /**
     * @brief Download a bound diffuse texture and write it next to the model
     *        file, so the submesh's diffuse path has
     *        somewhere to point.
     *
     * Named "<model-stem>_diffuse.png", or "<model-stem>_<suffix>_diffuse.png"
     * when more than one texture is being written alongside the same model
     * file (one per MeshNetwork slot).
     *
     * @return The sibling's file name on success, empty string if there is nothing
     *         to write or the download/encode fails.
     */
    std::string pack_diffuse_texture(
        const std::shared_ptr<Core::VKImage>& texture,
        const std::string& model_filepath,
        const std::string& suffix)
    {
        if (!texture) {
            return {};
        }

        const std::filesystem::path model_path(model_filepath);
        std::string name = model_path.stem().string() + "_diffuse";
        if (!suffix.empty()) {
            name += "_" + suffix;
        }
        name += ".png";

        const auto image_path = (model_path.parent_path() / name).string();
        if (!save_image(texture, image_path)) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "save_mesh: failed to write diffuse texture to '{}'", image_path);
            return {};
        }
        return name;
    }

    /**
     * @brief Give mesh_data a single full-mesh submesh Region if it has none,
     *        so a caller-supplied diffuse_path has a descriptor to update.
     */
    void ensure_submesh_region(Kakshya::MeshData& mesh_data, const std::string& name)
    {
        if (mesh_data.submeshes && !mesh_data.submeshes->regions.empty()) {
            return;
        }

        Kakshya::MeshSubrange sub;
        sub.index_start = 0;
        sub.index_count = mesh_data.face_count() * 3;
        sub.vertex_count = mesh_data.vertex_count();
        sub.name = name;

        Kakshya::RegionGroup rg("submeshes");
        rg.add_region(sub.to_region());
        mesh_data.submeshes = std::move(rg);
    }

    /**
     * @brief Pack one MeshWriterNode's current vertices/indices into a
     *        MeshData, baking @p world into position/normal/tangent.
     * @return nullopt if the node has no vertices yet, or insertion fails.
     */
    std::optional<Kakshya::MeshData> pack_node(
        const std::shared_ptr<Nodes::GpuSync::MeshWriterNode>& node,
        const glm::mat4& world,
        const std::string& name,
        const std::string& diffuse_path = {})
    {
        auto mesh_data = node->get_mesh_data();
        if (!mesh_data) {
            return std::nullopt;
        }

        if (!Kakshya::place_vertices(
                std::get<std::vector<uint8_t>>(mesh_data->vertex_variant), mesh_data->layout, world)) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "save_mesh: slot '{}' has vertices that cannot be placed", name);
            return std::nullopt;
        }

        const auto index_count = std::get<std::vector<uint32_t>>(mesh_data->index_variant).size();

        Kakshya::MeshSubrange sub;
        sub.index_start = 0;
        sub.index_count = static_cast<uint32_t>(index_count);
        sub.vertex_count = mesh_data->vertex_count();
        sub.name = name;
        sub.diffuse_path = diffuse_path;
        Kakshya::RegionGroup rg("submeshes");
        rg.add_region(sub.to_region());
        mesh_data->submeshes = std::move(rg);

        return mesh_data;
    }

    /** @brief The table a snapshot can rebuild materials from, or null, with a warning for a caller's own. */
    std::shared_ptr<Buffers::LayerTable> saved_table(const std::shared_ptr<Buffers::LayerTable>& table)
    {
        if (table && !Detail::holds_materials(*table)) {
            MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                "save_mesh: a LayerTable of your own layout is not saved");
            return nullptr;
        }
        return table;
    }

    /**
     * @brief A network as an assembly: a row for every slot, parented and placed as the slot is.
     * @return nullptr when no slot has geometry.
     */
    std::shared_ptr<Kakshya::MeshAssemblyContainer> assembly_of(
        const Nodes::Network::MeshNetwork& network,
        const std::string& model_filepath,
        const std::string& shared_diffuse_path,
        const std::shared_ptr<Buffers::LayerTable>& table)
    {
        auto assembly = std::make_shared<Kakshya::MeshAssemblyContainer>();
        bool any = false;
        std::map<uint32_t, std::optional<uint64_t>> entries;
        Kakshya::MeshAssemblyVisibility visibility;

        for (const auto& slot : network.slots()) {
            std::optional<uint64_t> source;
            std::optional<uint64_t> material;

            if (slot.node) {
                if (auto data = slot.node->get_mesh_data()) {
                    Kakshya::MeshAssemblySource made { .geometry = std::move(*data), .name = slot.name };
                    if (slot.vertex_sets) {
                        made.facets.set(*slot.vertex_sets);
                    }
                    source = assembly->add_source(std::move(made));
                    any = true;

                    if (table) {
                        const auto [found, added] = entries.try_emplace(slot.entry);
                        if (added) {
                            if (auto read = Detail::read_layer_material(*table, slot.entry)) {
                                found->second = assembly->add_material(std::move(*read));
                            }
                        }
                        material = found->second;
                    } else {
                        std::string diffuse_path = shared_diffuse_path;
                        if (slot.diffuse_texture) {
                            const auto suffix = !slot.name.empty() ? slot.name : std::to_string(slot.index);
                            diffuse_path = pack_diffuse_texture(slot.diffuse_texture, model_filepath, suffix);
                        }
                        if (!diffuse_path.empty()) {
                            material = assembly->add_material({ .name = slot.name, .diffuse_path = diffuse_path });
                        }
                    }
                }
            }

            std::optional<uint64_t> parent;
            if (slot.parent_index) {
                parent = *slot.parent_index;
            }
            const auto row = assembly->add_placement({ .name = slot.name,
                .parent = parent,
                .source = source,
                .material = material,
                .local = slot.local_transform });
            if (row) {
                visibility.entries.push_back({ .row = *row, .visible = slot.visible, .keys = {} });
            }
        }

        if (!any) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "save_mesh: no exportable slots in network");
            return nullptr;
        }
        if (std::ranges::any_of(visibility.entries, [](const auto& entry) { return !entry.visible; })) {
            auto facets = assembly->get_data().facets;
            facets.set(std::move(visibility));
            assembly->set_facets(std::move(facets));
        }
        return assembly;
    }

    std::string splice_timestamp(const std::string& pattern)
    {
        const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
                                .count();
        return resolve_sequence_path(pattern, static_cast<uint64_t>(now_ms));
    }

} // namespace

bool save_mesh(
    const std::shared_ptr<Buffers::MeshBuffer>& buffer,
    const std::string& filepath,
    const ModelWriteOptions& options)
{
    if (!buffer) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "save_mesh: null buffer");
        return false;
    }

    auto mesh_data = buffer->get_mesh_data();
    if (const auto table = saved_table(buffer->get_layer_table())) {
        auto assembly = std::make_shared<Kakshya::MeshAssemblyContainer>();
        Kakshya::MeshAssemblySource made { .geometry = std::move(mesh_data), .name = "mesh" };
        if (const auto& sets = buffer->get_vertex_sets()) {
            made.facets.set(*sets);
        }
        const size_t source = assembly->add_source(std::move(made));
        std::optional<uint64_t> material;
        if (auto read = Detail::read_layer_material(*table, buffer->get_layer_entry())) {
            material = assembly->add_material(std::move(*read));
        }
        std::ignore = assembly->add_placement({ .name = "mesh", .source = source, .material = material });
        return save_mesh(std::shared_ptr<const Kakshya::MeshAssemblyContainer>(assembly), filepath, options);
    }
    if (buffer->has_diffuse_texture()) {
        const auto image_path = pack_diffuse_texture(buffer->get_diffuse_texture(), filepath, "");
        if (!image_path.empty()) {
            ensure_submesh_region(mesh_data, "mesh");
            auto& region = mesh_data.submeshes->regions.front();
            const auto* existing = region.get<Kakshya::MeshSubrange>();
            auto sub = existing
                ? *existing
                : Kakshya::MeshSubrange {};
            sub.diffuse_path = image_path;
            region.set(std::move(sub));
        }
    }

    return write_via_registry(filepath, { mesh_data }, options);
}

bool save_mesh(
    const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly,
    const std::string& filepath,
    const ModelWriteOptions& options)
{
    auto writer = ModelWriterRegistry::instance().create_writer(filepath);
    if (!writer) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "save_mesh: no writer registered for '{}'", filepath);
        return false;
    }

    if (!writer->write(filepath, assembly, options)) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "save_mesh: writer failed for '{}': {}", filepath, writer->get_last_error());
        return false;
    }
    return true;
}

bool save_mesh(
    const std::shared_ptr<Nodes::Network::MeshNetwork>& network,
    const std::string& filepath,
    const ModelWriteOptions& options)
{
    if (!network) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "save_mesh: null network");
        return false;
    }

    const auto assembly = assembly_of(*network, filepath, {}, nullptr);
    return assembly && save_mesh(assembly, filepath, options);
}

bool save_mesh(
    const std::shared_ptr<Buffers::MeshNetworkBuffer>& network_buffer,
    const std::string& filepath,
    const ModelWriteOptions& options)
{
    if (!network_buffer) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "save_mesh: null network_buffer");
        return false;
    }

    auto net = network_buffer->get_network();
    if (!net) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "save_mesh: MeshNetworkBuffer has no network");
        return false;
    }

    const std::string shared_diffuse_path = network_buffer->has_diffuse_texture()
        ? pack_diffuse_texture(network_buffer->get_diffuse_texture(), filepath, "")
        : std::string {};

    const auto assembly = assembly_of(*net, filepath, shared_diffuse_path,
        saved_table(network_buffer->get_layer_table()));
    return assembly && save_mesh(assembly, filepath, options);
}

bool save_mesh(
    const std::shared_ptr<Nodes::GpuSync::MeshWriterNode>& node,
    const std::string& filepath,
    const ModelWriteOptions& options)
{
    if (!node) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "save_mesh: null node");
        return false;
    }

    auto packed = pack_node(node, glm::mat4(1.0F), "mesh");
    if (!packed) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "save_mesh: node has no vertices/indices yet");
        return false;
    }

    return write_via_registry(filepath, { *packed }, options);
}

std::optional<Kakshya::MeshData> download_compute_mesh(
    const std::shared_ptr<Buffers::ComputeMeshBuffer>& buffer)
{
    return Buffers::download_compute_mesh(buffer);
}

bool save_mesh(
    const std::shared_ptr<Buffers::ComputeMeshBuffer>& buffer,
    const std::string& filepath,
    const ModelWriteOptions& options)
{
    auto mesh_data = IO::download_compute_mesh(buffer);
    if (!mesh_data) {
        return false;
    }

    if (buffer->has_diffuse_texture()) {
        const auto image_path = pack_diffuse_texture(buffer->get_diffuse_texture(), filepath, "");
        if (!image_path.empty()) {
            ensure_submesh_region(*mesh_data, "mesh");
            auto& region = mesh_data->submeshes->regions.front();
            const auto* existing = region.get<Kakshya::MeshSubrange>();
            auto sub = existing
                ? *existing
                : Kakshya::MeshSubrange {};
            sub.diffuse_path = image_path;
            region.set(std::move(sub));
        }
    }

    return write_via_registry(filepath, { *mesh_data }, options);
}

bool save_mesh_snapshot(
    const std::shared_ptr<Buffers::ComputeMeshBuffer>& buffer,
    const std::string& path_pattern,
    const ModelWriteOptions& options)
{
    return save_mesh(buffer, splice_timestamp(path_pattern), options);
}

bool save_mesh_snapshot(
    const std::shared_ptr<Buffers::MeshBuffer>& buffer,
    const std::string& path_pattern,
    const ModelWriteOptions& options)
{
    return save_mesh(buffer, splice_timestamp(path_pattern), options);
}

bool save_mesh_snapshot(
    const std::shared_ptr<Buffers::MeshNetworkBuffer>& network_buffer,
    const std::string& path_pattern,
    const ModelWriteOptions& options)
{
    return save_mesh(network_buffer, splice_timestamp(path_pattern), options);
}

bool save_mesh_snapshot(
    const std::shared_ptr<Nodes::Network::MeshNetwork>& network,
    const std::string& path_pattern,
    const ModelWriteOptions& options)
{
    return save_mesh(network, splice_timestamp(path_pattern), options);
}

bool save_mesh_snapshot(
    const std::shared_ptr<Nodes::GpuSync::MeshWriterNode>& node,
    const std::string& path_pattern,
    const ModelWriteOptions& options)
{
    return save_mesh(node, splice_timestamp(path_pattern), options);
}

} // namespace MayaFlux::IO
