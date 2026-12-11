#include "MeshAssemblyRealization.hpp"

#include "MayaFlux/Buffers/Network/InstanceNetworkBuffer.hpp"
#include "MayaFlux/Buffers/Network/MeshNetworkBuffer.hpp"
#include "MayaFlux/Buffers/Network/RecordedGeometryBuffer.hpp"
#include "MayaFlux/Kakshya/NDData/SpatialAccess.hpp"
#include "MayaFlux/Kinesis/Polyhedral/AffineBlend.hpp"
#include "MayaFlux/Nodes/Network/InstanceNetwork.hpp"

namespace MayaFlux::Kriya {

namespace {

    template <typename Frame>
    CourseSetting course_over(const Kakshya::FrameSource<Frame>& frames, CourseEdge edge)
    {
        const auto& times = frames.time_sampling();
        const size_t count = frames.count();
        const double first = times.time(0).value_or(0.0);
        const double last = times.time(count - 1).value_or(first);
        const double before_last = count > 1 ? times.time(count - 2).value_or(first) : first;

        CourseSetting setting;
        setting.in = first;
        setting.out = last > first ? last + (last - before_last) : first + 1.0;
        setting.edge = last > first ? edge : CourseEdge::Hold;
        return setting;
    }

    Kinesis::SamplerBounds bounds_of(const Kakshya::SpatialData& shot)
    {
        glm::vec3 low(std::numeric_limits<float>::max());
        glm::vec3 high(std::numeric_limits<float>::lowest());
        const auto positions = std::views::transform(shot.vertices, &Kakshya::Vertex::position);
        for (const auto& position : positions) {
            low = glm::min(low, position);
            high = glm::max(high, position);
        }
        if (positions.empty()) {
            return {};
        }

        const glm::vec3 pad = glm::max((high - low) * 0.05F, glm::vec3(1.0e-3F));
        return { .min = low - pad, .max = high + pad };
    }

    bool drawable(Portal::Graphics::PrimitiveTopology topology)
    {
        using Portal::Graphics::PrimitiveTopology;
        return topology == PrimitiveTopology::POINT_LIST
            || topology == PrimitiveTopology::LINE_STRIP
            || topology == PrimitiveTopology::LINE_LIST;
    }

}

std::shared_ptr<MeshAssemblyRealization> MeshAssemblyRealization::create(
    const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly, const MeshAssemblyRealizeOptions& options)
{
    if (!assembly) {
        return nullptr;
    }

    std::shared_ptr<MeshAssemblyRealization> realization(new MeshAssemblyRealization());
    realization->m_assembly = assembly;

    /**
     * A split mesh a skin or morph targets deform: each placing of it needs vertices of its own.
     */
    const auto deforms_finer = [&](uint64_t source, std::optional<uint64_t> material) {
        const auto& facets = assembly->get_data().sources[source].facets;
        if (options.subdivision_levels == 0 || (!assembly->skin(source) && !facets.get<Kakshya::MeshMorphTargets>())) {
            return false;
        }
        return facets.get<Kakshya::MeshAssemblySubdivision>()
            || Kakshya::MeshRefinement::create(*assembly, source, 1, material) != nullptr;
    };

    for (const auto& part : Kakshya::partition_assembly(*assembly, options.partition)) {
        const auto placement = options.placement ? options.placement(part) : Nodes::Network::MeshPartPlacement::Flat;

        const auto add_network = [&](const std::vector<uint64_t>& rows) {
            auto built = Nodes::Network::make_mesh_network(assembly, rows, placement, options.subdivision_levels);
            if (!built) {
                return;
            }
            MeshAssemblyRealizedPart made;
            made.kind = part.kind;
            made.placement = placement;
            made.rows = std::move(built->rows);
            made.network_buffer = std::make_shared<Buffers::MeshNetworkBuffer>(built->network);
            for (auto& slot : built->network->slots()) {
                slot.joints.clear();
            }
            made.network = std::move(built->network);
            realization->m_parts.push_back(std::move(made));
        };

        if (part.key.instanced && (part.kind == Kakshya::MeshAssemblyRowKind::Mesh || part.kind == Kakshya::MeshAssemblyRowKind::Points)) {
            std::map<std::pair<uint64_t, std::optional<uint64_t>>, size_t> found;
            std::vector<Kakshya::MeshAssemblyGroup> groups;
            for (const uint64_t row : part.rows) {
                const auto held = assembly->placement(row);
                const std::pair<uint64_t, std::optional<uint64_t>> id { *held->source, held->material };
                auto it = found.find(id);
                if (it == found.end()) {
                    it = found.emplace(id, groups.size()).first;
                    groups.push_back({ .source = id.first, .material = id.second, .rows = {} });
                }
                groups[it->second].rows.push_back(row);
            }

            std::vector<uint64_t> own;
            for (const auto& group : groups) {
                if (part.kind == Kakshya::MeshAssemblyRowKind::Mesh && deforms_finer(group.source, group.material)) {
                    own.insert(own.end(), group.rows.begin(), group.rows.end());
                    continue;
                }
                auto instances = Nodes::Network::make_instance_network(assembly, group, options.subdivision_levels);
                if (!instances) {
                    continue;
                }
                MeshAssemblyRealizedPart made;
                made.kind = part.kind;
                made.instanced = true;
                made.rows = group.rows;
                made.instance_buffer = std::make_shared<Buffers::InstanceNetworkBuffer>(instances);
                made.instances = std::move(instances);
                realization->m_parts.push_back(std::move(made));
            }
            if (!own.empty()) {
                add_network(own);
            }
            continue;
        }

        if (part.kind == Kakshya::MeshAssemblyRowKind::Mesh) {
            add_network(part.rows);
            continue;
        }

        if (part.kind == Kakshya::MeshAssemblyRowKind::Camera) {
            continue;
        }

        MeshAssemblyRealizedPart made;
        made.kind = part.kind;
        made.rows = part.rows;
        bool any = false;
        for (const uint64_t row : part.rows) {
            const auto source = assembly->placement(row)->source.value_or(0);
            const auto* spatial = assembly->spatial(source);
            size_t capacity = std::max<size_t>(
                spatial ? std::views::transform(spatial->vertices, &Kakshya::Vertex::position).size() : 0, assembly->spatial_max_vertices(source).value_or(0));
            const auto* form = assembly->get_data().sources[source].facets.get<Kakshya::MeshAssemblyCurveForm>();
            if (form && form->type != Kakshya::MeshAssemblyCurveType::Linear && options.curve_segments > 0) {
                capacity *= options.curve_segments + 1;
            }
            if (!spatial || capacity == 0 || !drawable(spatial->topology)) {
                made.spatial_buffers.push_back(nullptr);
                continue;
            }
            made.spatial_buffers.push_back(std::make_shared<Buffers::RecordedGeometryBuffer>(
                static_cast<uint32_t>(capacity), spatial->topology,
                options.bounds.value_or(bounds_of(*spatial)),
                options.spatial_field ? options.spatial_field(part, row) : nullptr));
            made.spatial_buffers.back()->set_unit_extents(Kakshya::spatial_widths_are_extents(*spatial));
            any = true;
        }
        if (any) {
            realization->m_parts.push_back(std::move(made));
        }
    }

    if (realization->m_parts.empty()) {
        return nullptr;
    }
    realization->m_curve_segments = options.curve_segments;

    const auto hidden = assembly->hidden_rows();
    for (const auto& part : realization->m_parts) {
        for (size_t i = 0; i < part.spatial_buffers.size(); ++i) {
            if (part.spatial_buffers[i] && part.rows[i] < hidden.size() && hidden[part.rows[i]] != 0) {
                part.spatial_buffers[i]->set_placement(glm::mat4(0.0F));
            }
        }
    }
    return realization;
}

MotionReflow::Sink MeshAssemblyRealization::placement_sink(size_t part) const
{
    if (part >= m_parts.size()) {
        return {};
    }

    const auto& held = m_parts[part];
    if (held.network) {
        auto placed = slot_sink(held.network, held.rows, held.placement);
        struct Skinned {
            uint32_t slot;
            uint64_t row;
            std::shared_ptr<const Kakshya::MeshSkin> skin;
            std::vector<uint64_t> joints;
        };
        std::vector<Skinned> skinned;
        for (uint32_t slot = 0; slot < held.rows.size(); ++slot) {
            const auto& skin = held.network->get_slot(slot).skin;
            const auto shown = m_assembly->placement(held.rows[slot]);
            const auto* joints = shown->skeleton ? m_assembly->skeleton(*shown->skeleton) : nullptr;
            if (skin && joints) {
                skinned.push_back({ slot, held.rows[slot], skin, *joints });
            }
        }
        if (skinned.empty()) {
            return placed;
        }

        MotionReflow::Sink deforming = [buffer = held.network_buffer, skinned = std::move(skinned)](
                                           const std::shared_ptr<const Kakshya::MeshAssemblyLocals>& frame, const FrameContext&) {
            if (!frame) {
                return;
            }
            for (const auto& entry : skinned) {
                if (entry.row >= frame->world.size()) {
                    continue;
                }
                std::vector<glm::mat4> joints;
                joints.reserve(entry.joints.size());
                for (const uint64_t joint : entry.joints) {
                    if (joint < frame->world.size()) {
                        joints.push_back(frame->world[joint]);
                    }
                }
                auto palette = Kinesis::relative_transforms(frame->world[entry.row], joints, entry.skin->inverse_bind);
                if (!palette.empty()) {
                    buffer->set_slot_palette(entry.slot, std::move(palette));
                }
            }
        };
        return fan_out<Kakshya::MeshAssemblyLocals>(std::vector<MotionReflow::Sink> { std::move(placed), std::move(deforming) });
    }
    if (held.instances) {
        auto placed = instance_sink(held.instances, held.rows);
        if (held.instances->slot_count() == 0) {
            return placed;
        }
        const auto& first = held.instances->get_slot(0);
        if (!first.skin) {
            return placed;
        }

        struct Deformed {
            uint64_t row;
            std::vector<uint64_t> joints;
        };
        std::vector<Deformed> deformed;
        deformed.reserve(held.rows.size());
        for (const uint64_t row : held.rows) {
            const auto shown = m_assembly->placement(row);
            const auto* joints = shown->skeleton ? m_assembly->skeleton(*shown->skeleton) : nullptr;
            deformed.push_back({ row, joints ? *joints : std::vector<uint64_t> {} });
        }

        MotionReflow::Sink deforming = [target = std::weak_ptr<Nodes::Network::InstanceNetwork>(held.instances),
                                           skin = first.skin, deformed = std::move(deformed)](
                                           const std::shared_ptr<const Kakshya::MeshAssemblyLocals>& frame, const FrameContext&) {
            const auto network = target.lock();
            if (!frame || !network) {
                return;
            }
            for (size_t i = 0; i < std::min(deformed.size(), network->slot_count()); ++i) {
                const auto& entry = deformed[i];
                if (entry.row >= frame->world.size()) {
                    continue;
                }
                auto& slot = network->get_slot(static_cast<uint32_t>(i));
                if (entry.joints.empty()) {
                    continue;
                }
                std::vector<glm::mat4> joints;
                joints.reserve(entry.joints.size());
                for (const uint64_t joint : entry.joints) {
                    if (joint < frame->world.size()) {
                        joints.push_back(frame->world[joint]);
                    }
                }
                auto palette = Kinesis::relative_transforms(frame->world[entry.row], joints, skin->inverse_bind);
                if (!palette.empty() && palette != slot.palette) {
                    slot.palette = std::move(palette);
                    slot.dirty = true;
                }
            }
        };
        return fan_out<Kakshya::MeshAssemblyLocals>(std::vector<MotionReflow::Sink> { std::move(placed), std::move(deforming) });
    }

    std::vector<MotionReflow::Sink> sinks;
    for (size_t i = 0; i < held.spatial_buffers.size(); ++i) {
        if (held.spatial_buffers[i]) {
            sinks.push_back(Kriya::placement_sink(held.spatial_buffers[i], held.rows[i]));
        }
    }
    return fan_out<Kakshya::MeshAssemblyLocals>(std::move(sinks));
}

MotionReflow::Sink MeshAssemblyRealization::placement_sink() const
{
    std::vector<MotionReflow::Sink> sinks;
    sinks.reserve(m_parts.size());
    for (size_t i = 0; i < m_parts.size(); ++i) {
        sinks.push_back(placement_sink(i));
    }
    return fan_out<Kakshya::MeshAssemblyLocals>(std::move(sinks));
}

std::vector<CourseRoute<Kakshya::MeshData>> MeshAssemblyRealization::mesh_routes(CourseEdge edge) const
{
    std::map<size_t, std::vector<MeshReflow::Sink>> sinks;

    for (const auto& part : m_parts) {
        if (part.kind != Kakshya::MeshAssemblyRowKind::Mesh) {
            continue;
        }

        if (part.instances) {
            const size_t source = m_assembly->placement(part.rows.front())->source.value_or(0);
            if (m_assembly->mesh_frames(source)) {
                sinks[source].push_back(instance_geometry_sink(part.instances));
            }
            continue;
        }

        for (size_t slot = 0; slot < part.rows.size(); ++slot) {
            const auto held = m_assembly->placement(part.rows[slot]);
            if (!held->source || !part.network->get_slot(static_cast<uint32_t>(slot)).node
                || !m_assembly->mesh_frames(*held->source)) {
                continue;
            }
            sinks[*held->source].push_back(slot_geometry_sink(part.network, static_cast<uint32_t>(slot)));
        }
    }

    std::vector<CourseRoute<Kakshya::MeshData>> routes;
    for (auto& [source, list] : sinks) {
        const auto frames = m_assembly->mesh_frames(source);
        CourseRoute<Kakshya::MeshData> route;
        route.course = course_over(*frames, edge);
        route.source = frames;
        route.sink = fan_out<Kakshya::MeshData>(std::move(list));
        routes.push_back(std::move(route));
    }
    return routes;
}

std::vector<CourseRoute<Kakshya::SpatialData>> MeshAssemblyRealization::spatial_routes(CourseEdge edge) const
{
    std::map<size_t, std::vector<SpatialReflow::Sink>> sinks;

    for (const auto& part : m_parts) {
        for (size_t i = 0; i < part.spatial_buffers.size(); ++i) {
            if (!part.spatial_buffers[i]) {
                continue;
            }
            const size_t source = m_assembly->placement(part.rows[i])->source.value_or(0);
            if (m_assembly->spatial_frames(source)) {
                sinks[source].push_back(spatial_sink(part.spatial_buffers[i]));
            }
        }
    }

    std::vector<CourseRoute<Kakshya::SpatialData>> routes;
    for (auto& [source, list] : sinks) {
        const auto frames = m_assembly->spatial_frames(source);
        CourseRoute<Kakshya::SpatialData> route;
        route.course = course_over(*frames, edge);
        route.source = frames;
        const auto* form = m_assembly->get_data().sources[source].facets.get<Kakshya::MeshAssemblyCurveForm>();
        if (form && form->type != Kakshya::MeshAssemblyCurveType::Linear && m_curve_segments > 0) {
            route.operations.push_back(FrameOperation<Kakshya::SpatialData>::transform(
                [form = *form, segments = m_curve_segments](
                    const FrameContext&, const std::shared_ptr<const Kakshya::SpatialData>& frame)
                    -> std::shared_ptr<const Kakshya::SpatialData> {
                    return std::make_shared<const Kakshya::SpatialData>(Kakshya::trace_curves(*frame, form, segments));
                }));
        }
        route.sink = fan_out<Kakshya::SpatialData>(std::move(list));
        routes.push_back(std::move(route));
    }
    return routes;
}

size_t MeshAssemblyRealization::bind_materials(const MeshAssemblyMaterialResolver& resolver) const
{
    if (!resolver) {
        return 0;
    }

    const auto& materials = m_assembly->get_data().materials;
    std::map<uint64_t, std::shared_ptr<Core::VKImage>> images;
    const auto image_of = [&](uint64_t material) -> std::shared_ptr<Core::VKImage> {
        if (material >= materials.size()) {
            return nullptr;
        }
        const auto it = images.find(material);
        if (it != images.end()) {
            return it->second;
        }
        return images.emplace(material, resolver(materials[material])).first->second;
    };

    size_t bound = 0;
    for (const auto& part : m_parts) {
        if (part.network) {
            for (size_t slot = 0; slot < part.rows.size(); ++slot) {
                const auto held = m_assembly->placement(part.rows[slot]);
                if (!held->material || !part.network->get_slot(static_cast<uint32_t>(slot)).node) {
                    continue;
                }
                if (auto image = image_of(*held->material)) {
                    part.network->set_slot_texture(static_cast<uint32_t>(slot), std::move(image));
                    ++bound;
                }
            }
        } else if (part.instances && part.instance_buffer) {
            const auto held = m_assembly->placement(part.rows.front());
            if (!held->material) {
                continue;
            }
            if (auto image = image_of(*held->material)) {
                part.instance_buffer->bind_instance_textures({ std::move(image) });
                ++bound;
            }
        }
    }
    return bound;
}

size_t MeshAssemblyRealization::bind_layer_table(const std::shared_ptr<Buffers::LayerTable>& table) const
{
    if (!table) {
        return 0;
    }

    const size_t materials = m_assembly->get_data().materials.size();
    const auto entry_of = [&](uint64_t row) {
        const auto held = m_assembly->placement(row);
        return static_cast<uint32_t>(std::min<size_t>(held->material.value_or(materials), materials));
    };

    size_t given = 0;
    for (const auto& part : m_parts) {
        if (part.network && part.network_buffer) {
            for (size_t slot = 0; slot < part.rows.size(); ++slot) {
                part.network->set_slot_entry(static_cast<uint32_t>(slot), entry_of(part.rows[slot]));
            }
            part.network_buffer->set_layer_table(table);
            ++given;
        } else if (part.instances && part.instance_buffer) {
            for (size_t i = 0; i < std::min(part.rows.size(), part.instances->slot_count()); ++i) {
                auto& slot = part.instances->get_slot(static_cast<uint32_t>(i));
                slot.texture = entry_of(part.rows[i]);
                slot.dirty = true;
            }
            part.instance_buffer->set_layer_table(table);
            ++given;
        }
    }
    return given;
}

size_t MeshAssemblyRealization::apply_surfaces() const
{
    const auto& materials = m_assembly->get_data().materials;
    size_t tinted = 0;
    for (const auto& part : m_parts) {
        if (!part.instances) {
            continue;
        }
        for (size_t slot = 0; slot < part.rows.size(); ++slot) {
            const auto held = m_assembly->placement(part.rows[slot]);
            if (!held->material || *held->material >= materials.size()) {
                continue;
            }
            const auto* surface = materials[*held->material].facets.get<Kakshya::MeshAssemblySurface>();
            if (!surface) {
                continue;
            }
            auto& target = part.instances->get_slot(static_cast<uint32_t>(slot));
            target.tint = glm::vec3(surface->base_color);
            target.dirty = true;
            ++tinted;
        }
    }
    return tinted;
}

std::shared_ptr<const Kakshya::SpatialData> MeshAssemblyRealization::traced(
    size_t source, const std::shared_ptr<const Kakshya::SpatialData>& frame) const
{
    const auto* form = m_assembly->get_data().sources[source].facets.get<Kakshya::MeshAssemblyCurveForm>();
    if (!frame || !form || form->type == Kakshya::MeshAssemblyCurveType::Linear || m_curve_segments == 0) {
        return frame;
    }
    return std::make_shared<const Kakshya::SpatialData>(Kakshya::trace_curves(*frame, *form, m_curve_segments));
}

void MeshAssemblyRealization::show_rest() const
{
    std::map<size_t, std::shared_ptr<const Kakshya::SpatialData>> shots;

    for (const auto& part : m_parts) {
        for (size_t i = 0; i < part.spatial_buffers.size(); ++i) {
            if (!part.spatial_buffers[i]) {
                continue;
            }
            const size_t source = m_assembly->placement(part.rows[i])->source.value_or(0);
            auto& shot = shots[source];
            if (!shot) {
                shot = traced(source, std::make_shared<const Kakshya::SpatialData>(*m_assembly->spatial(source)));
            }
            part.spatial_buffers[i]->write_frame(shot);
        }
    }
}

} // namespace MayaFlux::Kriya
