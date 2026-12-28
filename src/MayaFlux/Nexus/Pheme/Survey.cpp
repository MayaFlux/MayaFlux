#include "Survey.hpp"

#include "MayaFlux/Buffers/BufferProcessingChain.hpp"
#include "MayaFlux/Buffers/Geometry/ComputeMeshBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/GeometryBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/MeshBuffer.hpp"
#include "MayaFlux/Buffers/Network/InstanceNetworkBuffer.hpp"
#include "MayaFlux/Buffers/Network/MeshNetworkBuffer.hpp"
#include "MayaFlux/Buffers/Network/NetworkGeometryBuffer.hpp"
#include "MayaFlux/Buffers/Network/RecordedGeometryBuffer.hpp"
#include "MayaFlux/Buffers/Shaders/RefineProcessor.hpp"
#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Buffers/Shaders/SkinProcessor.hpp"
#include "MayaFlux/Buffers/Shaders/VertexFieldProcessor.hpp"
#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Buffers/State/VolumeGridBuffer.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/NDData/SpatialAccess.hpp"
#include "MayaFlux/Kakshya/NDData/VertexInsertion.hpp"
#include "MayaFlux/Kinesis/Discrete/Boolean.hpp"
#include "MayaFlux/Kinesis/Morphology.hpp"
#include "MayaFlux/Nodes/Graphics/MeshWriterNode.hpp"
#include "MayaFlux/Nodes/Network/InstanceNetwork.hpp"
#include "MayaFlux/Nodes/Network/MeshNetwork.hpp"
#include "MayaFlux/Nodes/Network/Operators/GpuFieldOperator.hpp"
#include "MayaFlux/Nodes/Network/Operators/GraphicsOperator.hpp"

namespace MayaFlux::Nexus {

/** The copies of one buffer the readers of a thread share. */
struct DeviceCopy {
    std::weak_ptr<Buffers::VKBuffer> source;
    std::shared_ptr<Buffers::VKBuffer> copying;
    std::shared_ptr<Buffers::VKBuffer> staging;
    Buffers::TransferHandle transfer;
    size_t copied {};
    std::vector<uint8_t> records;
    size_t wanted_bytes {};
    uint64_t wanted {};
    uint64_t started {};
    uint64_t arrived {};

    DeviceCopy() = default;
    DeviceCopy(const DeviceCopy&) = delete;
    DeviceCopy& operator=(const DeviceCopy&) = delete;
    DeviceCopy(DeviceCopy&&) = delete;
    DeviceCopy& operator=(DeviceCopy&&) = delete;
    ~DeviceCopy() { Buffers::resolve_transfer(transfer); }

    /** Number of the first copy that starts after this call. */
    uint64_t request(const std::shared_ptr<Buffers::VKBuffer>& buffer, size_t bytes)
    {
        poll();
        wanted_bytes = wanted > started ? std::max(wanted_bytes, bytes) : bytes;
        wanted = started + 1;
        const uint64_t ticket = wanted;
        if (!copying) {
            start(buffer);
        }
        return ticket;
    }

    void poll()
    {
        if (!copying || !Buffers::transfer_complete(transfer)) {
            return;
        }
        records.resize(copied);
        Buffers::resolve_back_buffer_read(transfer, {}, records.data(), records.size(), staging);
        arrived = started;
        const auto buffer = std::exchange(copying, nullptr);
        if (wanted > started) {
            start(buffer);
        }
    }

private:
    void start(const std::shared_ptr<Buffers::VKBuffer>& buffer)
    {
        auto slot = Buffers::generation_slot(Buffers::gpu_buffer_handle(buffer));
        slot.mapped_ptr = nullptr;
        copied = std::min<size_t>(wanted_bytes, buffer->get_size_bytes());
        started = wanted;
        transfer = Buffers::download_back_buffer_async(slot, copied, staging);
        if (transfer) {
            copying = buffer;
        } else {
            records.clear();
            arrived = started;
        }
    }
};

struct DeferredRead {
    std::shared_ptr<DeviceCopy> copy;
    uint64_t ticket {};
    bool waiting {};
    bool again {}; ///< Asked for while waiting.
};

namespace {

    /** Bytes from the front of a buffer, or nothing when they are not here yet or cannot be had. */
    using Fetch = std::function<std::optional<std::vector<uint8_t>>(const std::shared_ptr<Buffers::VKBuffer>&, size_t)>;

    std::shared_ptr<DeviceCopy> shared_copy(const std::shared_ptr<Buffers::VKBuffer>& buffer)
    {
        thread_local std::vector<std::weak_ptr<DeviceCopy>> copies;
        std::erase_if(copies, [](const auto& held) { return held.expired(); });
        for (const auto& held : copies) {
            if (auto copy = held.lock(); copy && copy->source.lock() == buffer) {
                return copy;
            }
        }
        auto copy = std::make_shared<DeviceCopy>();
        copy->source = buffer;
        copies.push_back(copy);
        return copy;
    }

    /** Try @p read once more. Clears DeferredRead::waiting when it has answered, with a value or without. */
    template <typename Read>
    auto attempt(DeferredRead& deferred, const Read& read) -> decltype(read(std::declval<const Fetch&>()))
    {
        if (deferred.ticket != 0) {
            deferred.copy->poll();
            if (deferred.copy->arrived < deferred.ticket) {
                return std::nullopt;
            }
        }

        bool pending = false;
        const Fetch fetch = [&deferred, &pending](const std::shared_ptr<Buffers::VKBuffer>& buffer, size_t bytes)
            -> std::optional<std::vector<uint8_t>> {
            if (deferred.ticket == 0) {
                deferred.copy = shared_copy(buffer);
                deferred.ticket = deferred.copy->request(buffer, bytes);
                pending = true;
                return std::nullopt;
            }
            const auto& records = deferred.copy->records;
            const auto end = records.begin() + static_cast<std::ptrdiff_t>(std::min(bytes, records.size()));
            return std::vector<uint8_t>(records.begin(), end);
        };

        auto answer = read(fetch);
        if (pending) {
            return std::nullopt;
        }
        deferred.ticket = 0;
        deferred.waiting = false;
        return answer;
    }

    /** Whether @p read asks the device for anything. The answer is set when it does not. */
    template <typename Read, typename Answer>
    bool needs_device(const Read& read, Answer& answer)
    {
        bool asked = false;
        const Fetch refuse = [&asked](const std::shared_ptr<Buffers::VKBuffer>&, size_t) -> std::optional<std::vector<uint8_t>> {
            asked = true;
            return std::nullopt;
        };
        answer = read(refuse);
        return asked;
    }

    bool deformed_on_device(const std::shared_ptr<Buffers::VKBuffer>& buffer)
    {
        const auto chain = buffer->get_processing_chain();
        return chain && buffer->is_initialized()
            && (chain->get_processor<Buffers::SkinProcessor>(buffer)
                || chain->get_processor<Buffers::VertexFieldProcessor>(buffer));
    }

    /** The Fetch that waits. */
    std::optional<std::vector<uint8_t>> download_records(const std::shared_ptr<Buffers::VKBuffer>& buffer, size_t bytes)
    {
        std::vector<uint8_t> records(std::min<size_t>(bytes, buffer->get_size_bytes()));
        std::shared_ptr<Buffers::VKBuffer> staging;
        Buffers::download_back_buffer(
            Buffers::generation_slot(Buffers::gpu_buffer_handle(buffer)), records.data(), records.size(), staging);
        return records;
    }

    /**
     * Slot by slot in the order the buffer concatenates them, placed where each slot draws,
     * or the one slot @p only as the device holds it, unplaced.
     */
    std::optional<Kakshya::MeshData> deformed_network_mesh(
        const std::shared_ptr<Buffers::MeshNetworkBuffer>& buffer,
        const Fetch& fetch,
        const std::optional<uint32_t>& only = std::nullopt)
    {
        const auto network = buffer->get_network();
        const auto layout = buffer->get_vertex_layout();
        if (!network || !layout || layout->stride_bytes < sizeof(Kakshya::MeshVertex)) {
            return std::nullopt;
        }

        const auto& slots = network->slots();
        size_t total = 0;
        size_t begin = 0;
        size_t chosen = 0;
        for (const uint32_t index : network->sorted_indices()) {
            if (!slots[index].node) {
                continue;
            }
            if (only == index) {
                begin = total;
                chosen = slots[index].node->get_mesh_vertex_count();
            }
            total += slots[index].node->get_mesh_vertex_count();
        }
        if (only) {
            total = chosen;
        }
        const size_t extent = (begin + total) * layout->stride_bytes;
        const auto held = total == 0 ? std::nullopt : fetch(buffer, extent);
        if (!held || held->size() < extent) {
            return std::nullopt;
        }

        const auto& records = *held;
        std::vector<uint8_t> vertices(total * sizeof(Kakshya::MeshVertex));
        std::vector<uint32_t> indices;
        size_t first = 0;
        for (const uint32_t index : network->sorted_indices()) {
            const auto& slot = slots[index];
            if (!slot.node || (only && only != index)) {
                continue;
            }
            for (size_t v = 0; v < slot.node->get_mesh_vertex_count(); ++v) {
                Kakshya::MeshVertex vertex {};
                std::memcpy(&vertex, records.data() + (begin + first + v) * layout->stride_bytes, sizeof(vertex));
                if (!only) {
                    vertex.position = glm::vec3(slot.world_transform * glm::vec4(vertex.position, 1.0F));
                }
                std::memcpy(vertices.data() + (first + v) * sizeof(vertex), &vertex, sizeof(vertex));
            }
            for (const uint32_t i : slot.node->get_mesh_indices()) {
                indices.push_back(static_cast<uint32_t>(first) + i);
            }
            first += slot.node->get_mesh_vertex_count();
        }

        auto mesh = Kakshya::MeshData::empty();
        mesh.vertex_variant = std::move(vertices);
        mesh.index_variant = std::move(indices);
        mesh.layout = Kakshya::VertexLayout::for_meshes(sizeof(Kakshya::MeshVertex));
        mesh.layout.vertex_count = static_cast<uint32_t>(total);
        return mesh;
    }

    std::optional<Kakshya::MeshData> snapshot_mesh(const std::shared_ptr<Buffers::VKBuffer>& buffer, const Fetch& fetch)
    {
        if (const auto mesh = std::dynamic_pointer_cast<Buffers::MeshBuffer>(buffer)) {
            auto data = mesh->get_mesh_data();
            auto* vertices = std::get_if<std::vector<uint8_t>>(&data.vertex_variant);
            if (vertices && !vertices->empty() && deformed_on_device(buffer)) {
                auto records = fetch(buffer, vertices->size());
                if (!records) {
                    return std::nullopt;
                }
                if (records->size() == vertices->size()) {
                    *vertices = std::move(*records);
                }
            }
            return data;
        }

        if (const auto network_buffer = std::dynamic_pointer_cast<Buffers::MeshNetworkBuffer>(buffer)) {
            if (deformed_on_device(buffer)) {
                return deformed_network_mesh(network_buffer, fetch);
            }
            const auto network = network_buffer->get_network();
            return network ? network->get_world_mesh_data() : std::nullopt;
        }

        if (const auto geometry = std::dynamic_pointer_cast<Buffers::GeometryBuffer>(buffer)) {
            const auto node = std::dynamic_pointer_cast<Nodes::GpuSync::MeshWriterNode>(
                geometry->get_geometry_node());
            return node ? node->get_mesh_data() : std::nullopt;
        }

        if (const auto compute = std::dynamic_pointer_cast<Buffers::ComputeMeshBuffer>(buffer)) {
            const auto extracted = compute->get_extracted_vertex_count();
            const auto live = extracted ? *extracted : compute->get_live_vertex_count().value_or(0);
            const auto records = live > 0 ? fetch(buffer, static_cast<size_t>(live) * sizeof(Kakshya::MeshVertex)) : std::nullopt;
            return records && !records->empty() ? Buffers::triangle_soup_mesh(*records) : std::nullopt;
        }

        return std::nullopt;
    }

    /** One slot of a mesh network in the slot's own coordinates. */
    std::optional<Kakshya::MeshData> slot_mesh(
        const std::shared_ptr<Buffers::MeshNetworkBuffer>& buffer,
        uint32_t slot,
        const Fetch& fetch)
    {
        const auto network = buffer->get_network();
        if (!network || slot >= network->slots().size() || !network->slots()[slot].node) {
            return std::nullopt;
        }
        if (deformed_on_device(buffer)) {
            return deformed_network_mesh(buffer, fetch, slot);
        }
        return network->slots()[slot].node->get_mesh_data();
    }

    size_t position_offset(const Kakshya::VertexLayout& layout)
    {
        const auto it = std::ranges::find_if(layout.attributes,
            [](const auto& attribute) {
                return attribute.component_modality == Kakshya::DataModality::VERTEX_POSITIONS_3D;
            });
        return it != layout.attributes.end() ? it->offset_in_vertex : 0;
    }

    std::span<const std::byte> vertex_bytes(const Kakshya::MeshData& mesh)
    {
        const auto* vertices = std::get_if<std::vector<uint8_t>>(&mesh.vertex_variant);
        return vertices ? std::as_bytes(std::span(*vertices)) : std::span<const std::byte> {};
    }

    std::optional<std::vector<glm::vec3>> decode_positions(
        std::span<const uint8_t> bytes,
        const Kakshya::VertexLayout& layout)
    {
        std::vector<Kakshya::DataVariant> channels;
        Kakshya::VertexInsertion insertion(channels);
        if (!insertion.insert_interleaved(bytes, layout)) {
            return std::nullopt;
        }

        const auto it = std::ranges::find_if(layout.attributes,
            [](const auto& attribute) {
                return attribute.component_modality == Kakshya::DataModality::VERTEX_POSITIONS_3D;
            });
        if (it == layout.attributes.end()) {
            return std::nullopt;
        }

        auto* positions = std::get_if<std::vector<glm::vec3>>(
            &channels.at(static_cast<size_t>(it - layout.attributes.begin())));
        return positions ? std::optional<std::vector<glm::vec3>> { std::move(*positions) } : std::nullopt;
    }

    struct Cloud {
        std::vector<glm::vec3> positions;
        std::vector<uint32_t> clusters;
    };

    std::optional<Cloud> network_cloud(const std::shared_ptr<Buffers::NetworkGeometryBuffer>& buffer, const Fetch& fetch)
    {
        const auto network = buffer->get_network();
        const auto* graphics = network
            ? dynamic_cast<const Nodes::Network::GraphicsOperator*>(network->get_operator())
            : nullptr;
        if (!graphics) {
            return std::nullopt;
        }

        const auto layout = graphics->get_vertex_layout();
        const auto chain = network->get_operator_chain();

        std::optional<std::vector<glm::vec3>> positions;
        if (chain && chain->find<Nodes::Network::GpuFieldOperator>() && buffer->is_initialized()) {
            const auto bytes = fetch(buffer, graphics->get_vertex_count() * layout.stride_bytes);
            positions = bytes && !bytes->empty() ? decode_positions(*bytes, layout) : std::nullopt;
        } else {
            positions = decode_positions(graphics->get_vertex_data(), layout);
        }

        if (!positions) {
            return std::nullopt;
        }
        return Cloud { .positions = std::move(*positions), .clusters = graphics->build_cluster_ids() };
    }

    std::optional<Cloud> recorded_cloud(const std::shared_ptr<Buffers::RecordedGeometryBuffer>& buffer)
    {
        const auto frame = buffer->current_frame();
        if (!frame) {
            return std::nullopt;
        }
        auto positions = frame->vertices | std::views::transform(&Kakshya::Vertex::position) | std::ranges::to<std::vector>();
        if (positions.empty()) {
            return std::nullopt;
        }

        Cloud cloud { .positions = std::move(positions), .clusters = Kakshya::spatial_cluster_ids(*frame) };
        const size_t drawn = std::min<size_t>(cloud.positions.size(), buffer->capacity());
        cloud.positions.resize(drawn);
        cloud.clusters.resize(std::min(cloud.clusters.size(), drawn));
        return cloud;
    }

    std::optional<Kinesis::AABB3D> cloud_bounds(const std::optional<Cloud>& cloud, const std::optional<uint32_t>& collection)
    {
        if (!cloud || cloud->positions.empty()) {
            return std::nullopt;
        }
        if (!collection) {
            return Kinesis::aabb(cloud->positions);
        }

        std::vector<glm::vec3> chosen;
        const size_t count = std::min(cloud->positions.size(), cloud->clusters.size());
        for (size_t i = 0; i < count; ++i) {
            if (cloud->clusters.at(i) == *collection) {
                chosen.push_back(cloud->positions.at(i));
            }
        }
        return chosen.empty() ? std::nullopt : std::optional<Kinesis::AABB3D> { Kinesis::aabb(chosen) };
    }

    bool field_driven(const std::shared_ptr<Buffers::VKBuffer>& buffer)
    {
        const auto chain = buffer->get_processing_chain();
        return chain
            && (std::dynamic_pointer_cast<Buffers::VertexFieldProcessor>(chain->get_postprocessor(buffer))
                || chain->get_processor<Buffers::VertexFieldProcessor>(buffer));
    }

    std::optional<Cloud> node_cloud(const std::shared_ptr<Buffers::GeometryBuffer>& buffer, const Fetch& fetch)
    {
        const auto node = buffer->get_geometry_node();
        if (!node || std::dynamic_pointer_cast<Nodes::GpuSync::MeshWriterNode>(node)) {
            return std::nullopt;
        }

        const auto layout = node->get_vertex_layout();
        if (!layout) {
            return std::nullopt;
        }

        std::optional<std::vector<glm::vec3>> positions;
        if (buffer->is_initialized() && field_driven(buffer)) {
            const auto bytes = fetch(buffer, static_cast<size_t>(node->get_vertex_count()) * layout->stride_bytes);
            positions = bytes && !bytes->empty() ? decode_positions(*bytes, *layout) : std::nullopt;
        } else {
            positions = decode_positions(node->get_vertex_data(), *layout);
        }

        if (!positions) {
            return std::nullopt;
        }
        return Cloud { .positions = std::move(*positions), .clusters = {} };
    }

    std::optional<Cloud> cloud_of(const std::shared_ptr<Buffers::VKBuffer>& buffer, const Fetch& fetch)
    {
        if (const auto network_buffer = std::dynamic_pointer_cast<Buffers::NetworkGeometryBuffer>(buffer)) {
            return network_cloud(network_buffer, fetch);
        }
        if (const auto geometry = std::dynamic_pointer_cast<Buffers::GeometryBuffer>(buffer)) {
            return node_cloud(geometry, fetch);
        }
        if (const auto recorded = std::dynamic_pointer_cast<Buffers::RecordedGeometryBuffer>(buffer)) {
            return recorded_cloud(recorded);
        }
        return std::nullopt;
    }

    std::optional<Kinesis::AABB3D> node_bounds(const std::shared_ptr<Nodes::GpuSync::GeometryWriterNode>& node)
    {
        if (const auto mesh = std::dynamic_pointer_cast<Nodes::GpuSync::MeshWriterNode>(node)) {
            const auto& vertices = mesh->get_mesh_vertices();
            return vertices.empty() ? std::nullopt : std::optional<Kinesis::AABB3D> { Kinesis::aabb(std::span(vertices)) };
        }

        const auto layout = node->get_vertex_layout();
        const auto positions = layout ? decode_positions(node->get_vertex_data(), *layout) : std::nullopt;
        return positions && !positions->empty() ? std::optional<Kinesis::AABB3D> { Kinesis::aabb(*positions) } : std::nullopt;
    }

    /** Bounds of a template with the offsets of @p targets added at @p weights, as an instance draws it. */
    std::optional<Kinesis::AABB3D> morphed_bounds(
        const std::vector<Kakshya::MeshVertex>& base,
        const Kakshya::MeshMorphTargets& targets,
        std::span<const float> weights)
    {
        if (base.empty()) {
            return std::nullopt;
        }

        std::vector<glm::vec3> positions;
        positions.reserve(base.size());
        for (size_t v = 0; v < base.size(); ++v) {
            glm::vec3 position = base[v].position;
            for (size_t t = 0; t < targets.size(); ++t) {
                const auto& shape = targets[t].second;
                if (shape.size() == base.size()) {
                    position += weights[t] * (shape[v].position - base[v].position);
                }
            }
            positions.push_back(position);
        }
        return Kinesis::aabb(positions);
    }

    /** The union of every slot as placed, or the one slot @p only in its own coordinates. */
    std::optional<Kinesis::AABB3D> instance_bounds(
        const std::shared_ptr<Buffers::InstanceNetworkBuffer>& buffer,
        const std::optional<uint32_t>& only = std::nullopt)
    {
        const auto network = buffer->get_network();
        if (!network) {
            return std::nullopt;
        }

        if (network->slot_count() == 0 || (only && *only >= network->slot_count())) {
            return std::nullopt;
        }

        const auto& first = network->get_slot(0);
        const auto local = first.node ? node_bounds(first.node) : std::nullopt;
        if (!local) {
            return std::nullopt;
        }

        const auto mesh = std::dynamic_pointer_cast<Nodes::GpuSync::MeshWriterNode>(first.node);

        std::optional<Kinesis::AABB3D> total;
        for (uint32_t i = 0; i < network->slot_count(); ++i) {
            if (only && only != i) {
                continue;
            }
            const auto& slot = network->get_slot(i);
            const glm::mat4 base = only ? glm::mat4(1.0F) : slot.transform;

            auto shape = local;
            if (mesh && first.morphs && !first.morphs->empty() && slot.morph_weights.size() == first.morphs->size()) {
                shape = morphed_bounds(mesh->get_mesh_vertices(), *first.morphs, slot.morph_weights);
            }
            if (!shape) {
                continue;
            }

            std::vector<glm::mat4> poses { base };
            if (first.skin && slot.palette.size() == first.skin->joint_count()) {
                for (const auto& joint : slot.palette) {
                    poses.push_back(base * joint);
                }
            }

            for (const auto& pose : poses) {
                for (int corner = 0; corner < 8; ++corner) {
                    const glm::vec3 point {
                        (corner & 1) != 0 ? shape->max.x : shape->min.x,
                        (corner & 2) != 0 ? shape->max.y : shape->min.y,
                        (corner & 4) != 0 ? shape->max.z : shape->min.z,
                    };
                    const glm::vec3 placed = glm::vec3(pose * glm::vec4(point, 1.0F));
                    total = total
                        ? Kinesis::AABB3D { .min = glm::min(total->min, placed), .max = glm::max(total->max, placed) }
                        : Kinesis::AABB3D { .min = placed, .max = placed };
                }
            }
        }
        return total;
    }

    /** A vertex of the geometry every instance draws, the first slot's node. */
    std::optional<glm::vec3> instance_vertex(
        const std::shared_ptr<Buffers::InstanceNetworkBuffer>& buffer,
        uint32_t slot,
        uint32_t index)
    {
        const auto network = buffer->get_network();
        if (!network || slot >= network->slot_count()) {
            return std::nullopt;
        }

        const auto& node = network->get_slot(0).node;
        if (!node) {
            return std::nullopt;
        }

        if (const auto mesh = std::dynamic_pointer_cast<Nodes::GpuSync::MeshWriterNode>(node)) {
            const auto& vertices = mesh->get_mesh_vertices();
            return index < vertices.size() ? std::optional<glm::vec3> { vertices[index].position } : std::nullopt;
        }

        const auto layout = node->get_vertex_layout();
        const auto positions = layout ? decode_positions(node->get_vertex_data(), *layout) : std::nullopt;
        return positions && index < positions->size() ? std::optional<glm::vec3> { (*positions)[index] } : std::nullopt;
    }

    glm::mat4 buffer_placement(const std::shared_ptr<Buffers::VKBuffer>& buffer)
    {
        const auto proc = buffer->get_render_processor();
        if (!proc) {
            return glm::mat4(1.0F);
        }
        if (const auto& source = proc->get_geometry_transform_source()) {
            return source();
        }
        if (const auto& fixed = proc->get_geometry_transform()) {
            return *fixed;
        }
        return glm::mat4(1.0F);
    }

    /**
     * Skinning is linear in the vertex, so the mean of the deformed vertices is the
     * rest share plus each joint's weighted sum carried by that joint's matrix.
     * Points carry w one, or zero for the offsets of a morph target.
     */
    struct SkinSums {
        std::vector<glm::vec4> joints;
        glm::vec4 rest { 0.0F };
        float count {};

        [[nodiscard]] glm::vec4 total(std::span<const glm::mat4> palette) const
        {
            const bool posed = palette.size() == joints.size();
            glm::vec4 sum = rest;
            for (size_t j = 0; j < joints.size(); ++j) {
                sum += posed ? palette[j] * joints[j] : joints[j];
            }
            return sum;
        }
    };

    /** Of the vertices from @p first on. @p skin may be null, and otherwise must cover them. */
    SkinSums sum_points(std::span<const glm::vec4> points, const Kakshya::MeshSkin* skin, size_t first)
    {
        SkinSums sums { .joints = std::vector<glm::vec4>(skin ? skin->joint_count() : 0, glm::vec4(0.0F)),
            .count = static_cast<float>(points.size()) };
        for (size_t v = 0; v < points.size(); ++v) {
            if (!skin) {
                sums.rest += points[v];
                continue;
            }
            const auto joints = skin->joints_of(first + v);
            const auto weights = skin->weights_of(first + v);
            float total = 0.0F;
            for (size_t i = 0; i < joints.size(); ++i) {
                if (weights[i] != 0.0F) {
                    sums.joints[joints[i]] += weights[i] * points[v];
                    total += weights[i];
                }
            }
            sums.rest += (1.0F - total) * points[v];
        }
        return sums;
    }

    /** The sums of a mesh at rest and of what each of its morph targets adds. */
    struct DeformedSums {
        SkinSums base;
        std::vector<SkinSums> offsets;

        [[nodiscard]] glm::vec3 under(std::span<const glm::mat4> palette, std::span<const float> weights) const
        {
            glm::vec4 total = base.total(palette);
            for (size_t t = 0; t < std::min(offsets.size(), weights.size()); ++t) {
                total += weights[t] * offsets[t].total(palette);
            }
            return glm::vec3(total) / base.count;
        }
    };

    /** Of every vertex or only @p index. Nothing without a skin or targets, or when either does not cover @p positions. */
    std::optional<DeformedSums> sum_deformed(
        std::span<const glm::vec3> positions,
        const std::shared_ptr<const Kakshya::MeshSkin>& skin,
        const std::shared_ptr<const Kakshya::MeshMorphTargets>& morphs,
        const std::optional<uint32_t>& index)
    {
        if ((!skin && !morphs) || positions.empty() || (index && *index >= positions.size()) || (skin && !skin->valid(positions.size()))) {
            return std::nullopt;
        }

        std::vector<glm::vec4> points;
        points.reserve(positions.size());
        for (const auto& position : positions) {
            points.emplace_back(position, 1.0F);
        }
        const size_t first = index.value_or(0);
        const std::span<const glm::vec4> chosen = std::span(points).subspan(first, index ? 1 : points.size());
        DeformedSums sums { .base = sum_points(chosen, skin.get(), first), .offsets = {} };

        if (morphs) {
            for (const auto& [name, shape] : *morphs) {
                if (shape.size() != positions.size()) {
                    return std::nullopt;
                }
                for (size_t v = 0; v < shape.size(); ++v) {
                    points[v] = glm::vec4(shape[v].position - positions[v], 0.0F);
                }
                sums.offsets.push_back(sum_points(chosen, skin.get(), first));
            }
        }
        return sums;
    }

    std::optional<DeformedSums> sum_node(
        const std::shared_ptr<Nodes::GpuSync::GeometryWriterNode>& node,
        const std::shared_ptr<const Kakshya::MeshSkin>& skin,
        const std::shared_ptr<const Kakshya::MeshMorphTargets>& morphs,
        const std::optional<uint32_t>& index)
    {
        const auto mesh = std::dynamic_pointer_cast<Nodes::GpuSync::MeshWriterNode>(node);
        if (!mesh) {
            return std::nullopt;
        }

        std::vector<glm::vec3> positions;
        positions.reserve(mesh->get_mesh_vertices().size());
        for (const auto& vertex : mesh->get_mesh_vertices()) {
            positions.push_back(vertex.position);
        }
        return sum_deformed(positions, skin, morphs, index);
    }

    /** Whether the drawn vertices exist on the device alone. */
    bool moved_on_device(const std::shared_ptr<Buffers::VKBuffer>& buffer)
    {
        if (!buffer->is_initialized()) {
            return false;
        }
        if (std::dynamic_pointer_cast<Buffers::ComputeMeshBuffer>(buffer)) {
            return true;
        }
        if (const auto cloud = std::dynamic_pointer_cast<Buffers::NetworkGeometryBuffer>(buffer)) {
            const auto network = cloud->get_network();
            const auto chain = network ? network->get_operator_chain() : nullptr;
            return chain && chain->find<Nodes::Network::GpuFieldOperator>();
        }
        return field_driven(buffer) || deformed_on_device(buffer);
    }

    /** Whether nothing but a linear skin and morph targets moves the vertices, so that the CPU can. */
    bool deforms_on_cpu(const std::shared_ptr<Buffers::VKBuffer>& buffer)
    {
        const auto chain = buffer->get_processing_chain();
        return !field_driven(buffer) && !(chain && chain->get_processor<Buffers::RefineProcessor>(buffer));
    }

    /** @p positions as a linear skin and morph targets put them, or nothing without either or when they do not fit. */
    std::optional<std::vector<glm::vec3>> deform(
        std::vector<glm::vec3> positions,
        const Kakshya::MeshSkin* skin,
        const Kakshya::MeshMorphTargets* morphs,
        std::span<const glm::mat4> palette,
        std::span<const float> weights)
    {
        if ((!skin && !morphs) || positions.empty()
            || (skin && (skin->blend != Kakshya::MeshSkinBlend::Linear || !skin->valid(positions.size())))) {
            return std::nullopt;
        }

        if (morphs) {
            const auto rest = positions;
            for (size_t t = 0; t < std::min(morphs->size(), weights.size()); ++t) {
                const auto& shape = (*morphs)[t].second;
                if (shape.size() != rest.size()) {
                    return std::nullopt;
                }
                for (size_t v = 0; v < rest.size(); ++v) {
                    positions[v] += weights[t] * (shape[v].position - rest[v]);
                }
            }
        }

        if (skin && palette.size() == skin->joint_count()) {
            for (size_t v = 0; v < positions.size(); ++v) {
                const auto joints = skin->joints_of(v);
                const auto shares = skin->weights_of(v);
                const glm::vec4 rest(positions[v], 1.0F);
                glm::vec4 moved { 0.0F };
                float total = 0.0F;
                for (size_t i = 0; i < joints.size(); ++i) {
                    if (shares[i] != 0.0F) {
                        moved += shares[i] * (palette[joints[i]] * rest);
                        total += shares[i];
                    }
                }
                positions[v] = glm::vec3(moved + (1.0F - total) * rest);
            }
        }
        return positions;
    }

    /** The weights a mesh slot is drawn with: its own when there is one for each target, else the targets'. */
    std::vector<float> weights_of_slot(const std::vector<float>& given, const std::shared_ptr<const Kakshya::MeshMorphTargets>& morphs)
    {
        if (!morphs || given.size() == morphs->size()) {
            return given;
        }
        return *morphs
            | std::views::transform([](const auto& target) { return target.second.empty() ? 0.0F : target.second.front().weight; })
            | std::ranges::to<std::vector>();
    }

    /** Bounds of a mesh or mesh network whose skins and targets the CPU can apply, or nothing for any other. */
    std::optional<Kinesis::AABB3D> deformed_bounds(
        const std::shared_ptr<Buffers::VKBuffer>& buffer,
        const std::optional<uint32_t>& slot)
    {
        if (!deforms_on_cpu(buffer)) {
            return std::nullopt;
        }

        if (const auto mesh = std::dynamic_pointer_cast<Buffers::MeshBuffer>(buffer); mesh && (mesh->get_skin() || mesh->get_morphs())) {
            const auto& data = mesh->get_mesh_data();
            const auto* bytes = std::get_if<std::vector<uint8_t>>(&data.vertex_variant);
            auto positions = bytes && !bytes->empty() ? decode_positions(*bytes, data.layout) : std::nullopt;
            if (!positions) {
                return std::nullopt;
            }
            const auto moved = deform(std::move(*positions), mesh->get_skin().get(), mesh->get_morphs().get(),
                mesh->get_palette(), mesh->get_morph_weights());
            return moved ? std::optional<Kinesis::AABB3D> { Kinesis::aabb(std::span<const glm::vec3>(*moved)) } : std::nullopt;
        }

        const auto meshes = std::dynamic_pointer_cast<Buffers::MeshNetworkBuffer>(buffer);
        const auto network = meshes ? meshes->get_network() : nullptr;
        if (!network || std::ranges::none_of(network->slots(), [](const auto& each) { return each.skin || each.morphs; })) {
            return std::nullopt;
        }

        std::vector<glm::vec3> all;
        for (uint32_t i = 0; i < network->slots().size(); ++i) {
            const auto& each = network->slots()[i];
            if (!each.node || (slot && *slot != i)) {
                continue;
            }
            std::vector<glm::vec3> positions;
            positions.reserve(each.node->get_mesh_vertices().size());
            for (const auto& vertex : each.node->get_mesh_vertices()) {
                positions.push_back(vertex.position);
            }
            if (each.skin || each.morphs) {
                auto moved = deform(std::move(positions), each.skin.get(), each.morphs.get(),
                    meshes->get_slot_palette(i), weights_of_slot(each.morph_weights, each.morphs));
                if (!moved) {
                    return std::nullopt;
                }
                positions = std::move(*moved);
            }
            const glm::mat4 placed = slot ? glm::mat4(1.0F) : each.world_transform;
            for (const auto& position : positions) {
                all.push_back(glm::vec3(placed * glm::vec4(position, 1.0F)));
            }
        }
        return all.empty() ? std::nullopt : std::optional<Kinesis::AABB3D> { Kinesis::aabb(std::span<const glm::vec3>(all)) };
    }

    /** The records a buffer is drawn from where the CPU holds them, uncopied. */
    struct HeldRecords {
        std::span<const std::byte> bytes;
        size_t stride {};
        size_t offset {};
        std::span<const uint32_t> faces;
    };

    std::optional<HeldRecords> records_of_node(const std::shared_ptr<Nodes::GpuSync::GeometryWriterNode>& node)
    {
        if (const auto mesh = std::dynamic_pointer_cast<Nodes::GpuSync::MeshWriterNode>(node)) {
            return HeldRecords {
                .bytes = std::as_bytes(std::span(mesh->get_mesh_vertices())),
                .stride = sizeof(Kakshya::MeshVertex),
                .offset = offsetof(Kakshya::MeshVertex, position),
                .faces = mesh->get_mesh_indices(),
            };
        }
        const auto layout = node ? node->get_vertex_layout() : std::nullopt;
        if (!layout || layout->stride_bytes == 0) {
            return std::nullopt;
        }
        return HeldRecords { .bytes = std::as_bytes(node->get_vertex_data()), .stride = layout->stride_bytes, .offset = position_offset(*layout), .faces = {} };
    }

    std::optional<HeldRecords> held_records(
        const std::shared_ptr<Buffers::VKBuffer>& buffer,
        const std::optional<uint32_t>& slot)
    {
        if (moved_on_device(buffer)) {
            return std::nullopt;
        }
        if (const auto mesh = std::dynamic_pointer_cast<Buffers::MeshBuffer>(buffer)) {
            const auto& data = mesh->get_mesh_data();
            const auto* faces = std::get_if<std::vector<uint32_t>>(&data.index_variant);
            return HeldRecords {
                .bytes = vertex_bytes(data),
                .stride = data.layout.stride_bytes,
                .offset = position_offset(data.layout),
                .faces = faces ? std::span<const uint32_t>(*faces) : std::span<const uint32_t> {},
            };
        }
        if (const auto geometry = std::dynamic_pointer_cast<Buffers::GeometryBuffer>(buffer)) {
            return records_of_node(geometry->get_geometry_node());
        }
        if (const auto meshes = std::dynamic_pointer_cast<Buffers::MeshNetworkBuffer>(buffer); meshes && slot) {
            const auto network = meshes->get_network();
            return network && *slot < network->slots().size() ? records_of_node(network->slots()[*slot].node) : std::nullopt;
        }
        if (const auto cloud = std::dynamic_pointer_cast<Buffers::NetworkGeometryBuffer>(buffer)) {
            const auto network = cloud->get_network();
            const auto* graphics = network
                ? dynamic_cast<const Nodes::Network::GraphicsOperator*>(network->get_operator())
                : nullptr;
            if (!graphics) {
                return std::nullopt;
            }
            const auto layout = graphics->get_vertex_layout();
            return HeldRecords { .bytes = std::as_bytes(graphics->get_vertex_data()), .stride = layout.stride_bytes, .offset = position_offset(layout), .faces = {} };
        }
        return std::nullopt;
    }

    std::optional<glm::vec3> anchor_in(const HeldRecords& records, const std::optional<uint32_t>& index)
    {
        if (records.bytes.empty() || records.stride == 0) {
            return std::nullopt;
        }
        if (index) {
            return Kinesis::position_at(records.bytes, records.stride, records.offset, *index);
        }
        return records.faces.empty()
            ? Kinesis::centroid(records.bytes, records.stride, records.offset)
            : Kinesis::surface_centroid(records.bytes, records.stride, records.offset, records.faces);
    }

    std::optional<glm::vec3> anchor_through(
        const std::shared_ptr<Buffers::VKBuffer>& buf,
        const std::optional<uint32_t>& index,
        const std::optional<uint32_t>& slot,
        const Fetch& fetch)
    {
        if (const auto cloud = cloud_of(buf, fetch); cloud && !cloud->positions.empty()) {
            if (!index) {
                return Kinesis::centroid(cloud->positions);
            }
            return *index < cloud->positions.size()
                ? std::optional<glm::vec3> { cloud->positions.at(*index) }
                : std::nullopt;
        }

        if (const auto instances = std::dynamic_pointer_cast<Buffers::InstanceNetworkBuffer>(buf)) {
            if (!index) {
                const auto bounds = instance_bounds(instances, slot);
                return bounds ? std::optional<glm::vec3> { bounds->center() } : std::nullopt;
            }
            if (slot) {
                return instance_vertex(instances, *slot, *index);
            }
        }

        const auto network_buffer = std::dynamic_pointer_cast<Buffers::MeshNetworkBuffer>(buf);
        const auto mesh = network_buffer && slot ? slot_mesh(network_buffer, *slot, fetch) : snapshot_mesh(buf, fetch);
        if (!mesh) {
            return std::nullopt;
        }

        const auto bytes = vertex_bytes(*mesh);
        if (bytes.empty()) {
            return std::nullopt;
        }

        const size_t stride = mesh->layout.stride_bytes;
        const size_t offset = position_offset(mesh->layout);

        if (index) {
            return Kinesis::position_at(bytes, stride, offset, *index);
        }

        if (const auto* faces = std::get_if<std::vector<uint32_t>>(&mesh->index_variant);
            faces && !faces->empty()) {
            return Kinesis::surface_centroid(bytes, stride, offset, *faces);
        }
        return Kinesis::centroid(bytes, stride, offset);
    }

    std::optional<Kinesis::AABB3D> bounds_through(
        const std::shared_ptr<Buffers::VKBuffer>& buf,
        const std::optional<uint32_t>& collection,
        const Fetch& fetch)
    {
        if (const auto deformed = deformed_bounds(buf, collection)) {
            return deformed;
        }

        if (const auto volume = std::dynamic_pointer_cast<Buffers::VolumeGridBuffer>(buf)) {
            return volume->get_bounds();
        }

        if (const auto network_buffer = std::dynamic_pointer_cast<Buffers::NetworkGeometryBuffer>(buf)) {
            return cloud_bounds(network_cloud(network_buffer, fetch), collection);
        }

        if (const auto recorded = std::dynamic_pointer_cast<Buffers::RecordedGeometryBuffer>(buf)) {
            return cloud_bounds(recorded_cloud(recorded), collection);
        }

        if (const auto geometry = std::dynamic_pointer_cast<Buffers::GeometryBuffer>(buf)) {
            if (const auto cloud = node_cloud(geometry, fetch); cloud && !cloud->positions.empty()) {
                return Kinesis::aabb(cloud->positions);
            }
        }

        if (const auto instances = std::dynamic_pointer_cast<Buffers::InstanceNetworkBuffer>(buf)) {
            return instance_bounds(instances, collection);
        }

        const auto meshes = std::dynamic_pointer_cast<Buffers::MeshNetworkBuffer>(buf);
        const auto mesh = meshes && collection ? slot_mesh(meshes, *collection, fetch) : snapshot_mesh(buf, fetch);
        const auto* vertices = mesh ? std::get_if<std::vector<uint8_t>>(&mesh->vertex_variant) : nullptr;
        if (!vertices) {
            return std::nullopt;
        }

        const auto positions = decode_positions(*vertices, mesh->layout);
        return positions && !positions->empty() ? std::optional<Kinesis::AABB3D> { Kinesis::aabb(*positions) } : std::nullopt;
    }

    /** The anchor of a MeshBuffer its own skin pass morphs or skins, or empty for any other. */
    std::function<std::optional<glm::vec3>()> deformed_anchor(
        const std::shared_ptr<Buffers::MeshBuffer>& buffer,
        const std::optional<uint32_t>& index)
    {
        const auto& mesh = buffer->get_mesh_data();
        const auto* bytes = std::get_if<std::vector<uint8_t>>(&mesh.vertex_variant);
        const auto positions = bytes ? decode_positions(*bytes, mesh.layout) : std::nullopt;
        auto sums = positions ? sum_deformed(*positions, buffer->get_skin(), buffer->get_morphs(), index) : std::nullopt;
        if (!sums) {
            return {};
        }

        return [held = std::weak_ptr<Buffers::MeshBuffer>(buffer), sums = std::move(*sums)]() -> std::optional<glm::vec3> {
            const auto live = held.lock();
            return live
                ? std::optional<glm::vec3> { sums.under(live->get_palette(), live->get_morph_weights()) }
                : std::nullopt;
        };
    }

}

std::function<std::optional<glm::vec3>()> track_anchor(
    const std::shared_ptr<Buffers::VKBuffer>& buf,
    const std::optional<uint32_t>& slot,
    const std::optional<uint32_t>& index)
{
    const std::weak_ptr<Buffers::VKBuffer> held = buf;

    if (const auto mesh = std::dynamic_pointer_cast<Buffers::MeshBuffer>(buf)) {
        if (auto tracked = field_driven(buf) ? nullptr : deformed_anchor(mesh, index)) {
            return tracked;
        }
    }

    if (const auto meshes = std::dynamic_pointer_cast<Buffers::MeshNetworkBuffer>(buf); meshes && slot && !field_driven(buf)) {
        const auto network = meshes->get_network();
        if (network && *slot < network->slots().size()) {
            const auto& shown = network->slots()[*slot];
            if (auto sums = sum_node(shown.node, shown.skin, shown.morphs, index)) {
                std::vector<float> own;
                if (shown.morphs) {
                    for (const auto& [name, shape] : *shown.morphs) {
                        own.push_back(shape.empty() ? 0.0F : shape.front().weight);
                    }
                }
                return [target = std::weak_ptr<Buffers::MeshNetworkBuffer>(meshes), index = *slot,
                           sums = std::move(*sums), own = std::move(own)]() -> std::optional<glm::vec3> {
                    const auto live = target.lock();
                    const auto network = live ? live->get_network() : nullptr;
                    if (!network || index >= network->slots().size()) {
                        return std::nullopt;
                    }
                    const auto& weights = network->slots()[index].morph_weights;
                    return sums.under(live->get_slot_palette(index), weights.size() == own.size() ? weights : own);
                };
            }
        }
    }

    if (const auto instances = std::dynamic_pointer_cast<Buffers::InstanceNetworkBuffer>(buf); instances && slot) {
        const auto network = instances->get_network();
        if (network && *slot < network->slot_count()) {
            const auto& first = network->get_slot(0);
            if (auto sums = sum_node(first.node, first.skin, first.morphs, index)) {
                return [target = std::weak_ptr<Buffers::InstanceNetworkBuffer>(instances), index = *slot,
                           sums = std::move(*sums)]() -> std::optional<glm::vec3> {
                    const auto live = target.lock();
                    const auto shown = live ? live->get_network() : nullptr;
                    if (!shown || index >= shown->slot_count()) {
                        return std::nullopt;
                    }
                    const auto& instance = shown->get_slot(index);
                    const std::span<const float> weights = instance.morph_weights.size() == sums.offsets.size()
                        ? std::span<const float>(instance.morph_weights)
                        : std::span<const float> {};
                    return sums.under(instance.palette, weights);
                };
            }
        }
    }

    return [held, slot, index, anchor = std::make_shared<std::optional<glm::vec3>>(),
               read = std::make_shared<DeferredRead>()]() -> std::optional<glm::vec3> {
        const auto live = held.lock();
        if (!live) {
            return std::nullopt;
        }

        if (!*anchor) {
            *anchor = read_anchor(live, index, slot);
        } else if (moved_on_device(live)) {
            const auto through = [&live, &index, &slot](const Fetch& fetch) { return anchor_through(live, index, slot, fetch); };
            if (const auto arrived = attempt(*read, through)) {
                *anchor = arrived;
            }
        } else if (const auto records = held_records(live, slot)) {
            if (const auto now = anchor_in(*records, index)) {
                *anchor = now;
            }
        } else if (std::dynamic_pointer_cast<Buffers::RecordedGeometryBuffer>(live)
            || std::dynamic_pointer_cast<Buffers::InstanceNetworkBuffer>(live)) {
            if (const auto now = read_anchor(live, index, slot)) {
                *anchor = now;
            }
        }
        return *anchor;
    };
}

std::optional<glm::vec3> read_anchor(
    const std::shared_ptr<Buffers::VKBuffer>& buf,
    const std::optional<uint32_t>& index,
    const std::optional<uint32_t>& slot)
{
    return anchor_through(buf, index, slot, download_records);
}

std::optional<Kinesis::AABB3D> read_bounds(
    const std::shared_ptr<Buffers::VKBuffer>& buf,
    const std::optional<uint32_t>& collection)
{
    return bounds_through(buf, collection, download_records);
}

glm::mat4 read_slot_placement(
    const std::shared_ptr<Buffers::VKBuffer>& buf,
    const std::optional<uint32_t>& slot)
{
    if (!slot) {
        return glm::mat4(1.0F);
    }

    if (const auto meshes = std::dynamic_pointer_cast<Buffers::MeshNetworkBuffer>(buf)) {
        const auto network = meshes->get_network();
        if (network && *slot < network->slots().size()) {
            return network->slots()[*slot].world_transform;
        }
    }

    if (const auto instances = std::dynamic_pointer_cast<Buffers::InstanceNetworkBuffer>(buf)) {
        const auto network = instances->get_network();
        if (network && *slot < network->slot_count()) {
            return network->slots()[*slot].transform;
        }
    }

    return glm::mat4(1.0F);
}

glm::mat4 read_placement(
    const std::shared_ptr<Buffers::VKBuffer>& buf,
    const std::optional<uint32_t>& slot)
{
    return buffer_placement(buf) * read_slot_placement(buf, slot);
}

BoundsReader::BoundsReader(std::shared_ptr<Buffers::VKBuffer> buf, std::optional<uint32_t> collection)
    : m_buf(std::move(buf))
    , m_collection(collection)
    , m_read(std::make_shared<DeferredRead>())
    , m_due(Kinesis::Discrete::refractory_gate_state(0.0))
{
}

std::optional<Kinesis::AABB3D> BoundsReader::request()
{
    if (!m_buf) {
        return std::nullopt;
    }

    std::optional<Kinesis::AABB3D> bounds;
    const auto through = [this](const Fetch& fetch) { return bounds_through(m_buf, m_collection, fetch); };
    if (needs_device(through, bounds)) {
        m_asked.assign(Quantity(1.0F));
        return std::nullopt;
    }
    if (!bounds) {
        MF_WARN(Journal::Component::Nexus, Journal::Context::Runtime,
            "The previous bounds are kept: no geometry could be read from the buffer");
    }
    return bounds;
}

std::optional<Kinesis::AABB3D> BoundsReader::poll(std::optional<double> max_age, double time)
{
    if (!m_buf) {
        return std::nullopt;
    }

    if (m_asked.pending<float>()) {
        m_read->again = true;
    }
    if (!m_read->waiting) {
        m_due[0] = std::min(m_due[0], time);
        m_due[1] = max_age.value_or(0.0);
        if (std::exchange(m_read->again, false)) {
            m_due[0] = time;
            m_read->waiting = true;
        } else {
            m_read->waiting = Kinesis::Discrete::refractory_gate(max_age ? 1.0 : 0.0, time, m_due);
        }
    }
    if (!m_read->waiting) {
        return std::nullopt;
    }
    return attempt(*m_read, [this](const Fetch& fetch) { return bounds_through(m_buf, m_collection, fetch); });
}

} // namespace MayaFlux::Nexus
