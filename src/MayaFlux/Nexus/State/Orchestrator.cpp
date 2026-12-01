#include "Orchestrator.hpp"

#include "AssemblySource.hpp"

#include "MayaFlux/Nexus/Pheme/Survey.hpp"

#include "MayaFlux/Buffers/Network/InstanceNetworkBuffer.hpp"
#include "MayaFlux/Buffers/Network/MeshNetworkBuffer.hpp"
#include "MayaFlux/Buffers/Network/RecordedGeometryBuffer.hpp"
#include "MayaFlux/IO/Detail/IOTransitions.hpp"
#include "MayaFlux/IO/Model/ModelReader.hpp"
#include "MayaFlux/IO/Spatial/SpatialAssembly.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Semantic/MeshAssemblyContainer.hpp"
#include "MayaFlux/Kakshya/Semantic/MeshAssemblyMotionFrames.hpp"
#include "MayaFlux/Kinesis/MatrixTransforms.hpp"

#include <glm/gtc/quaternion.hpp>

#include <glm/gtc/constants.hpp>

namespace MayaFlux::Nexus {

namespace Detail {

    std::shared_ptr<Kakshya::MeshAssemblyContainer> read_assembly(const std::string& filepath)
    {
        auto extension = std::filesystem::path(filepath).extension().string();
        std::ranges::transform(extension, extension.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (extension == ".abc") {
            return IO::open_spatial_assembly(filepath);
        }

        auto reader = std::make_shared<IO::ModelReader>();
        if (!reader->can_read(filepath) || !reader->open(filepath)) {
            MF_ERROR(Journal::Component::Nexus, Journal::Context::FileIO,
                "StateOrchestrator: cannot read '{}': {}", filepath, reader->get_last_error());
            return nullptr;
        }

        auto assembly = reader->create_mesh_assembly();
        reader->close();
        return assembly;
    }

}

namespace {

    /** Position and orientation of a matrix, empty where it has no scale on some axis. */
    PlacementControls placement_of(const glm::mat4& matrix)
    {
        PlacementControls placement;
        if (const auto parts = Kinesis::decompose_transform(matrix)) {
            placement.position = std::get<0>(*parts);
            placement.orientation = std::get<1>(*parts);
        }
        return placement;
    }

    /** Apply the members of @p incoming the principal has not been given. */
    void fill(const Fabric::Member& member, const PlacementControls& incoming)
    {
        std::visit([&incoming](const auto& ptr) {
            PlacementControls missing;
            if (!ptr->position()) {
                missing.position = incoming.position;
            }
            if (!ptr->orientation()) {
                missing.orientation = incoming.orientation;
            }
            ptr->set(missing);
        },
            member);
    }

    std::shared_ptr<Locus> as_locus(const Fabric::Member& member)
    {
        const auto* agent = std::get_if<std::shared_ptr<Agent>>(&member);
        return agent ? std::dynamic_pointer_cast<Locus>(*agent) : nullptr;
    }

    /** Alembic through its archive, so animated sources keep their frames; anything else as a model. */
    std::shared_ptr<Locus> new_locus()
    {
        return std::make_shared<Locus>(
            Kinesis::NavigationConfig {}, 1.0F, Agent::PerceptionFn {}, Agent::InfluenceFn {});
    }

    void look_from(const std::shared_ptr<Locus>& locus, const Kinesis::Viewpoint& view)
    {
        Kinesis::set_viewpoint(locus->nav(), view);
        const auto taken = Kinesis::viewpoint_of(locus->nav());
        locus->view()->write(locus->driver(), taken);
        locus->set({ .position = glm::vec3(taken.first[3]),
            .orientation = glm::normalize(glm::quat_cast(glm::mat3(taken.first))) });
    }

    /** Look out from a row's placement, keeping the Locus's frustum. */
    void look_from_row(const std::shared_ptr<Locus>& locus, const glm::mat4& world)
    {
        if (const auto parts = Kinesis::decompose_transform(world)) {
            const auto rigid = Kinesis::compose_transform(
                std::get<0>(*parts), std::get<1>(*parts), glm::vec3(1.0F));
            look_from(locus, { rigid, Kinesis::viewpoint_of(locus->nav()).second });
        }
    }

    void take_lens(
        const std::shared_ptr<Locus>& locus,
        const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly,
        size_t row)
    {
        const auto placed = assembly->placement(row);
        if (!placed || !placed->source) {
            return;
        }
        if (const auto* lens = assembly->lens(*placed->source)) {
            look_from(locus, { Kinesis::viewpoint_of(locus->nav()).first, Kakshya::frustum_of(*lens) });
        }
    }

    /** Irradiance below which an imported source is taken to have run out. */
    constexpr float k_reach_irradiance = 0.01F;

    /** Where the irradiance of @p peak intensity falls to k_reach_irradiance under the terms. */
    float reach_of(float peak, const glm::vec3& terms)
    {
        const float wanted = peak / k_reach_irradiance;
        if (terms.z > 0.0F) {
            const float c = terms.x - wanted;
            return (-terms.y + std::sqrt(std::max(terms.y * terms.y - 4.0F * terms.z * c, 0.0F))) / (2.0F * terms.z);
        }
        return terms.y > 0.0F ? std::max((wanted - terms.x) / terms.y, 0.0F) : std::sqrt(wanted);
    }

    EmitterControls controls_of(const Kakshya::MeshAssemblyLight& light, const glm::mat4& placement)
    {
        EmitterControls controls { .color = light.color };
        if (light.kind == Kakshya::MeshAssemblyLightKind::Directional) {
            controls.shape = SourceShape::Directional;
            return controls;
        }
        if (light.kind == Kakshya::MeshAssemblyLightKind::Ambient) {
            controls.shape = SourceShape::Isotropic;
            if (light.ambient != glm::vec3(0.0F)) {
                controls.color = light.ambient;
            }
            return controls;
        }

        if (light.specular && *light.specular != light.color) {
            controls.reflected = *light.specular;
        }
        if (light.ambient != glm::vec3(0.0F)) {
            controls.isotropic = light.ambient;
        }

        const bool spot = light.kind == Kakshya::MeshAssemblyLightKind::Spot;
        if (spot && light.outer_cone > 0.0F && light.outer_cone < glm::pi<float>()) {
            controls.cone = glm::vec2(light.inner_cone, light.outer_cone);
        }

        const bool placed = spot || light.kind == Kakshya::MeshAssemblyLightKind::Point;
        glm::vec3 terms(0.0F, 0.0F, 1.0F);
        if (placed && light.attenuation != glm::vec3(1.0F, 0.0F, 0.0F)
            && light.attenuation.x + light.attenuation.y + light.attenuation.z > 0.0F) {
            terms = light.attenuation;
            controls.attenuation = terms;
        }

        const float peak = std::max({ light.color.x, light.color.y, light.color.z });
        const float reach = reach_of(peak, terms);
        if (reach > 0.0F) {
            controls.radius = reach;
        }

        if (light.kind == Kakshya::MeshAssemblyLightKind::Area && light.size.x > 0.0F && light.size.y > 0.0F) {
            const glm::vec2 extent = light.size
                * glm::vec2(glm::length(glm::vec3(placement[0])), glm::length(glm::vec3(placement[1])));
            if (extent.x * extent.y > 0.0F) {
                controls.shape = SourceShape::Rectangle;
                controls.extent = extent;
                controls.intensity = 1.0F / (extent.x * extent.y);
            }
        }
        return controls;
    }

    /** Whether playing @p motion changes where a camera row looks from or through. */
    bool animates_camera(const Kakshya::MeshAssemblyContainer& assembly, size_t motion, uint64_t row)
    {
        const auto placed = assembly.placement(row);
        if (!placed || !placed->source || !assembly.lens(*placed->source)) {
            return false;
        }
        if (assembly.lens_frames(*placed->source)) {
            return true;
        }
        const auto& motions = assembly.get_data().motions;
        for (const auto& held : motions) {
            if (std::ranges::any_of(held.tracks, [&placed](const auto& track) {
                    return Kakshya::target_of(track.value) == Kakshya::MeshAssemblyTarget::CameraSource
                        && track.index == *placed->source;
                })) {
                return true;
            }
        }
        if (motion >= motions.size()) {
            return false;
        }
        std::optional<uint64_t> at = row;
        while (at) {
            if (std::ranges::find(motions[motion].channels, *at, &Kakshya::MeshAssemblyChannel::row)
                != motions[motion].channels.end()) {
                return true;
            }
            const auto held = assembly.placement(*at);
            at = held ? held->parent : std::nullopt;
        }
        return false;
    }

    /**
     * Take a Locus's view for a camera row and answer the sink that drives it. The view goes
     * back to the Locus, if the sink still drives it, when the last copy of the sink is dropped.
     */
    Kriya::MotionReflow::Sink drive_view(const std::shared_ptr<Locus>& locus,
        const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly, uint64_t row)
    {
        const auto view = locus->view();
        const uint32_t driver = view->join();
        const std::shared_ptr<void> hold(nullptr,
            [cell = std::weak_ptr(view), owner = std::weak_ptr<Locus>(locus), driver](void*) {
                const auto live = cell.lock();
                if (!live) {
                    return;
                }
                if (const auto back = owner.lock(); back && back->view() == live && live->drives(driver)) {
                    live->hand_to(back->driver());
                }
                live->leave(driver);
            });
        view->hand_to(driver);
        return [sink = Kriya::viewpoint_sink(view, driver, row, assembly), hold](
                   const std::shared_ptr<const Kakshya::MeshAssemblyLocals>& frame,
                   const Kriya::FrameContext& context) { sink(frame, context); };
    }

    void take_color(
        const std::shared_ptr<Emitter>& emitter,
        const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly,
        size_t row)
    {
        const auto placed = assembly->placement(row);
        if (!placed || !placed->source) {
            return;
        }
        if (const auto* light = assembly->light(*placed->source)) {
            const auto world = assembly->world_transforms();
            emitter->set(controls_of(*light, row < world.size() ? world[row] : glm::mat4(1.0F)));
        }
    }

}

// =============================================================================
// Pieces
// =============================================================================

std::shared_ptr<Locus> StateOrchestrator::locus_from(const Kinesis::Viewpoint& view)
{
    auto locus = new_locus();
    look_from(locus, view);
    admit(Fabric::Member { std::shared_ptr<Agent>(locus) });
    return locus;
}

std::shared_ptr<Locus> StateOrchestrator::locus_from(
    const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly, size_t row)
{
    if (!assembly) {
        return nullptr;
    }
    const auto world = assembly->world_transforms();
    if (row >= world.size()) {
        return nullptr;
    }

    auto locus = new_locus();
    take_lens(locus, assembly, row);
    look_from_row(locus, world[row]);
    admit(Fabric::Member { std::shared_ptr<Agent>(locus) }, {}, {}, row);
    return locus;
}

std::shared_ptr<Emitter> StateOrchestrator::emitter_from(
    const Kakshya::MeshAssemblyLight& light, const glm::mat4& placement)
{
    auto emitter = std::make_shared<Emitter>();
    emitter->set(controls_of(light, placement));
    emitter->set(placement_of(placement));
    admit(Fabric::Member { emitter });
    return emitter;
}

std::shared_ptr<Emitter> StateOrchestrator::emitter_from(
    const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly, size_t row)
{
    if (!assembly) {
        return nullptr;
    }
    const auto world = assembly->world_transforms();
    if (row >= world.size()) {
        return nullptr;
    }

    auto emitter = std::make_shared<Emitter>();
    take_color(emitter, assembly, row);
    emitter->set(placement_of(world[row]));
    admit(Fabric::Member { emitter }, {}, {}, row);
    return emitter;
}

Wiring::PlacementFn StateOrchestrator::placement_from(
    const std::shared_ptr<Buffers::VKBuffer>& buffer, std::optional<uint32_t> slot)
{
    return [held = std::weak_ptr<Buffers::VKBuffer>(buffer), slot,
               anchor = track_anchor(buffer, slot)]() -> PlacementControls {
        const auto live = held.lock();
        const auto at = live ? anchor() : std::nullopt;
        if (!at) {
            return {};
        }

        const glm::mat4 drawn = read_placement(live, slot);
        PlacementControls placement = placement_of(drawn);
        placement.position = glm::vec3(drawn * glm::vec4(*at, 1.0F));
        return placement;
    };
}

StateOrchestrator::BufferSlot StateOrchestrator::buffer_of(
    const std::shared_ptr<const Kriya::MeshAssemblyRealization>& realization, uint64_t row)
{
    if (!realization) {
        return {};
    }

    for (const auto& part : realization->parts()) {
        const auto found = std::ranges::find(part.rows, row);
        if (found == part.rows.end()) {
            continue;
        }
        const auto index = static_cast<size_t>(found - part.rows.begin());

        if (part.network_buffer) {
            return { part.network_buffer, static_cast<uint32_t>(index) };
        }
        if (part.instance_buffer) {
            return { part.instance_buffer, static_cast<uint32_t>(index) };
        }
        if (index < part.spatial_buffers.size() && part.spatial_buffers[index]) {
            return { part.spatial_buffers[index], std::nullopt };
        }
    }
    return {};
}

State::Carried StateOrchestrator::carried_of(
    const std::shared_ptr<const Kriya::MeshAssemblyRealization>& realization, size_t motion, const Rows& rows)
{
    State::Carried carried;
    for (const auto& [row, member] : rows) {
        if (buffer_of(realization, row).first
            || (as_locus(member) && !animates_camera(*realization->assembly(), motion, row))) {
            continue;
        }
        std::visit([&carried, row](const auto& ptr) {
            if (ptr) {
                carried.emplace_back(row, std::weak_ptr(ptr));
            }
        },
            member);
    }
    return carried;
}

void StateOrchestrator::publish_carried(CarriedCell& cell,
    const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly,
    const State::Carried& carried, std::span<const uint64_t> released)
{
    CarriedState state;
    for (const auto& [row, member] : carried) {
        const auto* held = std::get_if<std::weak_ptr<Agent>>(&member);
        const auto locus = held ? std::dynamic_pointer_cast<Locus>(held->lock()) : nullptr;
        if (!locus) {
            state.placed.emplace_back(row, member);
        } else if (std::ranges::find(released, row) == released.end()) {
            state.viewed.push_back(drive_view(locus, assembly, row));
        }
    }
    cell.publish(std::move(state));
}

StateOrchestrator::Reflows StateOrchestrator::motion_from(
    const std::shared_ptr<const Kriya::MeshAssemblyRealization>& realization,
    size_t motion,
    Kriya::CourseEdge edge,
    bool paused,
    const Rows& followers) const
{
    if (!realization) {
        return {};
    }

    auto carried = carried_of(realization, motion, followers);
    const auto cell = std::make_shared<CarriedCell>();
    auto reflows = start_motion(realization, motion, edge, paused, cell);

    const auto& [placing, deforming, streaming] = reflows;
    if (placing) {
        publish_carried(*cell, realization->assembly(), carried);
    }
    std::vector<std::shared_ptr<Kriya::Course>> courses;
    const auto keep = [&courses](const auto& reflow) {
        if (reflow) {
            for (auto& course : reflow->courses()) {
                courses.push_back(std::move(course));
            }
        }
    };
    keep(placing);
    std::ranges::for_each(deforming, keep);
    std::ranges::for_each(streaming, keep);

    if (m_bindings && !courses.empty()) {
        State::MotionSource source {
            .file = {},
            .assembly = realization->assembly(),
            .motion = motion,
            .edge = edge,
            .courses = {},
            .carried = std::move(carried),
        };
        source.realize = m_realize_call;
        source.realize_bounds = m_realize_options.bounds;
        for (const auto& [held, file] : m_files) {
            if (held.lock() == source.assembly) {
                source.file = file;
            }
        }

        uint64_t number = 0;
        std::string name = "motion_" + std::to_string(number);
        while (m_bindings->motions.contains(name)) {
            name = "motion_" + std::to_string(++number);
        }
        for (uint64_t row = 0; row < source.assembly->get_total_elements(); ++row) {
            const auto shown = buffer_of(realization, row).first;
            if (!shown) {
                continue;
            }
            for (const auto& [held, buffer] : m_bindings->buffers) {
                if (buffer == shown && std::ranges::find(source.buffers, held) == source.buffers.end()) {
                    source.buffers.push_back(held);
                    source.rows.push_back(row);
                }
            }
        }
        for (size_t i = 0; i < courses.size(); ++i) {
            source.courses.push_back(name + "_" + std::to_string(i));
            m_bindings->courses.insert_or_assign(source.courses.back(), courses[i]);
        }
        m_bindings->motions.emplace(std::move(name), std::move(source));
    }
    return reflows;
}

StateOrchestrator::Reflows StateOrchestrator::start_motion(
    const std::shared_ptr<const Kriya::MeshAssemblyRealization>& realization,
    size_t motion,
    Kriya::CourseEdge edge,
    bool paused,
    const std::shared_ptr<CarriedCell>& carried) const
{
    Reflows reflows;
    if (!realization || !m_scheduler) {
        return reflows;
    }

    auto& [placing, deforming, streaming] = reflows;
    const auto& assembly = realization->assembly();

    if (const auto frames = Kakshya::MeshAssemblyMotionFrames::create(assembly, motion)) {
        Kriya::CourseSetting setting;
        setting.in = frames->extent().first;
        setting.out = frames->extent().second;
        setting.edge = edge;
        const bool moving = motion < assembly->get_data().motions.size();
        Kriya::MotionReflow::Sink carry = [carried, moving](
                                              const std::shared_ptr<const Kakshya::MeshAssemblyLocals>& frame,
                                              const Kriya::FrameContext& context) {
            const auto held = carried->read();
            if (!frame || !held) {
                return;
            }
            for (const auto& sink : held->viewed) {
                sink(frame, context);
            }
            if (!moving) {
                return;
            }
            for (const auto& [row, member] : held->placed) {
                if (row >= frame->world.size()) {
                    continue;
                }
                std::visit([&frame, row](const auto& weak) {
                    if (const auto live = weak.lock()) {
                        live->set(placement_of(frame->world[row]));
                    }
                },
                    member);
            }
            for (const auto& [row, light] : frame->lights) {
                for (const auto& [carried_row, member] : held->placed) {
                    const auto* lamp = carried_row == row ? std::get_if<std::weak_ptr<Emitter>>(&member) : nullptr;
                    if (const auto live = lamp && row < frame->world.size() ? lamp->lock() : nullptr) {
                        live->set(controls_of(light, frame->world[row]));
                    }
                }
            }
        };
        std::vector<std::weak_ptr<Buffers::LayerTable>> tables;
        for (const auto& part : realization->parts()) {
            for (const auto& table : { part.network_buffer ? part.network_buffer->get_layer_table() : nullptr,
                     part.instance_buffer ? part.instance_buffer->get_layer_table() : nullptr }) {
                if (table && std::ranges::none_of(tables, [&table](const auto& other) { return other.lock() == table; })) {
                    tables.emplace_back(table);
                }
            }
        }
        Kriya::MotionReflow::Sink surfaces = [tables = std::move(tables), assembly](
                                                 const std::shared_ptr<const Kakshya::MeshAssemblyLocals>& frame,
                                                 const Kriya::FrameContext&) {
            if (!frame) {
                return;
            }
            for (const auto& held : tables) {
                if (const auto table = held.lock()) {
                    for (const auto& [index, material] : frame->materials) {
                        IO::Detail::write_keyed_entry(*table, static_cast<uint32_t>(index), material,
                            assembly->get_data().motions);
                    }
                }
            }
        };
        auto placed = Kriya::fan_out<Kakshya::MeshAssemblyLocals>(
            std::vector<Kriya::MotionReflow::Sink> {
                realization->placement_sink(), std::move(carry), std::move(surfaces) });
        placing = Kriya::MotionReflowBuilder::sampling(frames, std::move(placed), 0.0, m_scheduler)
                      .course(setting, paused)
                      .start();
    }

    for (auto& route : realization->mesh_routes(edge)) {
        route.paused = paused;
        if (auto reflow = Kriya::MeshReflowBuilder(nullptr, {}, 0.0, m_scheduler).route(std::move(route)).start()) {
            deforming.push_back(std::move(reflow));
        }
    }

    for (auto& route : realization->spatial_routes(edge)) {
        route.paused = paused;
        if (auto reflow = Kriya::SpatialReflowBuilder(nullptr, {}, 0.0, m_scheduler).route(std::move(route)).start()) {
            streaming.push_back(std::move(reflow));
        }
    }
    return reflows;
}

// =============================================================================
// Whole assembly
// =============================================================================

Fabric::Member StateOrchestrator::default_row(
    const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly, size_t row)
{
    if (!assembly) {
        return {};
    }

    switch (Kakshya::row_kind(*assembly, row)) {
    case Kakshya::MeshAssemblyRowKind::Camera: {
        auto locus = new_locus();
        take_lens(locus, assembly, row);
        return std::shared_ptr<Agent>(std::move(locus));
    }

    case Kakshya::MeshAssemblyRowKind::Light: {
        auto emitter = std::make_shared<Emitter>();
        take_color(emitter, assembly, row);
        return emitter;
    }

    case Kakshya::MeshAssemblyRowKind::Mesh:
    case Kakshya::MeshAssemblyRowKind::Points:
    case Kakshya::MeshAssemblyRowKind::Curves:
        return std::make_shared<Agent>();

    case Kakshya::MeshAssemblyRowKind::Joint:
        break;
    }
    return {};
}

std::pair<std::shared_ptr<Kriya::MeshAssemblyRealization>, StateOrchestrator::Rows>
StateOrchestrator::orchestrate(const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly)
{
    return orchestrate_rows(assembly, m_material_resolver);
}

std::pair<std::shared_ptr<Kriya::MeshAssemblyRealization>, StateOrchestrator::Rows>
StateOrchestrator::orchestrate_rows(
    const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly,
    const Kriya::MeshAssemblyMaterialResolver& materials,
    const std::string& file)
{
    if (!assembly) {
        return {};
    }

    if (m_bindings && m_realize_call.first.empty()
        && (m_realize_options.partition || m_realize_options.placement || m_realize_options.spatial_field)) {
        MF_WARN(Journal::Component::Nexus, Journal::Context::Init,
            "StateOrchestrator: realize options holding functions were set without a call, so a saved state cannot realize with them");
    }
    auto realization = Kriya::MeshAssemblyRealization::create(assembly, m_realize_options);
    if (realization && materials) {
        realization->bind_materials(materials);
    } else if (realization && !file.empty()) {
        const auto table = IO::Detail::make_layer_table(assembly->get_data().materials, file);
        if (table) {
            IO::Detail::prime_keyed_entries(*table, assembly->get_data().motions);
        }
        realization->bind_layer_table(table);
    }
    Rows rows;

    const auto world = assembly->world_transforms();
    for (size_t row = 0; row < world.size(); ++row) {
        auto member = m_row_rule ? m_row_rule(assembly, row) : default_row(assembly, row);
        if (!std::visit([](const auto& ptr) { return ptr != nullptr; }, member)) {
            continue;
        }

        const bool wired = std::visit([](const auto& ptr) { return ptr->id() != 0; }, member);
        if (!wired) {
            const auto shown = buffer_of(realization, row);
            if (const auto locus = as_locus(member)) {
                look_from_row(locus, world[row]);
                admit(member, {}, {}, row);
            } else if (shown.first) {
                wrap(member, shown, file, row);
                fill(member, placement_of(world[row]));
            } else {
                fill(member, placement_of(world[row]));
                admit(member, {}, {}, row);
            }
        }

        rows.emplace_back(row, std::move(member));
    }
    return { std::move(realization), std::move(rows) };
}

std::tuple<
    std::shared_ptr<Kakshya::MeshAssemblyContainer>,
    std::shared_ptr<Kriya::MeshAssemblyRealization>,
    StateOrchestrator::Rows>
StateOrchestrator::orchestrate(const std::string& filepath)
{
    auto assembly = Detail::read_assembly(filepath);
    if (!assembly) {
        MF_ERROR(Journal::Component::Nexus, Journal::Context::FileIO,
            "StateOrchestrator: no assembly from '{}'", filepath);
        return {};
    }

    auto [realization, rows] = orchestrate_rows(assembly, m_material_resolver, filepath);
    m_files.emplace_back(assembly, filepath);
    return { std::move(assembly), std::move(realization), std::move(rows) };
}

// =============================================================================
// Private
// =============================================================================

void StateOrchestrator::set_bindings(const std::shared_ptr<State::Bindings>& bindings)
{
    m_bindings = bindings;
    if (m_bindings && !m_bindings->functions.contains("follow_buffer")) {
        m_bindings->functions.expose<&follow_buffer>();
    }
}

std::string StateOrchestrator::name_buffer(const std::shared_ptr<Buffers::VKBuffer>& buffer,
    const std::string& file, std::optional<uint64_t> row)
{
    for (const auto& [name, held] : m_bindings->buffers) {
        if (held == buffer) {
            return name;
        }
    }

    const std::string stem = file.empty() ? "buffer" : std::filesystem::path(file).stem().string();
    uint64_t number = row.value_or(0);
    std::string name = stem + "_" + std::to_string(number);
    while (m_bindings->buffers.contains(name)) {
        name = stem + "_" + std::to_string(++number);
    }

    m_bindings->buffers.emplace(name, buffer);
    if (!file.empty() && row) {
        m_bindings->assets.insert_or_assign(name,
            State::AssetSource {
                .file = file, .row = row, .realize = m_realize_call, .realize_bounds = m_realize_options.bounds });
    }
    return name;
}

void StateOrchestrator::wrap(const Fabric::Member& member, const BufferSlot& shown,
    const std::string& file, std::optional<uint64_t> row)
{
    auto follow = placement_from(shown.first, shown.second);
    fill(member, follow());

    Reflect::FunctionCall call;
    if (m_bindings && shown.first) {
        call = { "follow_buffer", { { "buffer", name_buffer(shown.first, file, row) } } };
        if (shown.second) {
            call.second.emplace("slot", std::to_string(*shown.second));
        }
    }
    admit(member, std::move(follow), call, row);
}

void StateOrchestrator::admit(const Fabric::Member& member, Wiring::PlacementFn follow,
    const Reflect::FunctionCall& call, std::optional<uint64_t> row)
{
    if (!m_tapestry || std::visit([](const auto& ptr) { return ptr->id() != 0; }, member)) {
        return;
    }
    if (!m_fabric) {
        m_fabric = m_tapestry->create_fabric();
    }

    auto wiring = std::visit([this](const auto& ptr) { return m_fabric->wire(ptr); }, member);
    if (follow && !as_locus(member)) {
        if (call.first.empty()) {
            wiring.place_from(std::move(follow));
        } else {
            wiring.place_from(call, std::move(follow));
        }
    }
    if (m_wiring_rule) {
        m_wiring_rule(wiring, row);
    }
    wiring.finalise();
}

Wiring::PlacementFn follow_buffer(
    const std::shared_ptr<Buffers::VKBuffer>& buffer, std::optional<uint32_t> slot)
{
    return StateOrchestrator::placement_from(buffer, slot);
}

} // namespace MayaFlux::Nexus
