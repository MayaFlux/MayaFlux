#include "VisionAssembly.hpp"

#include "MayaFlux/Kakshya/Semantic/MeshAssemblyInsertion.hpp"
#include "MayaFlux/Kinesis/Polyhedral/VertexRecords.hpp"
#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"

#include <glm/gtc/matrix_transform.hpp>

namespace MayaFlux::Kinesis::Vision {

namespace {

    using Kakshya::MeshAssemblyContainer;
    using Kakshya::SpatialData;
    using Kakshya::SpatialScope;
    using Kakshya::Vertex;
    using Portal::Graphics::PrimitiveTopology;

    [[nodiscard]] Vertex vertex_at(const glm::vec2& p)
    {
        return { .position = { p.x, p.y, 0.0F } };
    }

    [[nodiscard]] glm::vec2 flat(const Vertex& vertex)
    {
        return { vertex.position.x, vertex.position.y };
    }

    /** @brief Say that the scalar of every vertex of @p data is real. */
    void list_scalar(SpatialData& data)
    {
        for (const auto& column : Kakshya::VertexLayout::for_raw().attributes) {
            if (column.offset_in_vertex == offsetof(Vertex, scalar)) {
                data.layout.attributes.push_back(column);
                data.layout.stride_bytes = sizeof(Vertex);
            }
        }
    }

    [[nodiscard]] std::optional<uint64_t> frame_row(const MeshAssemblyContainer& assembly)
    {
        const auto first = assembly.placement(0);
        return first && first->name == "frame" ? std::optional<uint64_t> { 0 } : std::nullopt;
    }

    void show_points(MeshAssemblyContainer& assembly, SpatialData data, const std::string& name)
    {
        Kakshya::MeshAssemblyInsertion put(assembly);
        const auto source = put.add_points(std::move(data), name);
        std::ignore = put.add_instance(name, source, frame_row(assembly));
    }

    [[nodiscard]] const SpatialData* points_named(
        const std::shared_ptr<MeshAssemblyContainer>& assembly, std::string_view name)
    {
        if (!assembly) {
            return nullptr;
        }
        for (const auto& source : assembly->get_data().sources) {
            if (source.name == name) {
                return std::get_if<SpatialData>(&source.geometry);
            }
        }
        return nullptr;
    }

    /** @brief The value of an attribute at @p index, or @p fallback when there is none. */
    template <typename T>
    [[nodiscard]] T value_at(const SpatialData& data, std::string_view name, size_t index, T fallback = {})
    {
        for (const auto& attribute : data.attributes) {
            if (attribute.name == name) {
                const auto* values = std::get_if<std::vector<T>>(&attribute.values);
                return values && index < values->size() ? (*values)[index] : fallback;
            }
        }
        return fallback;
    }

} // namespace

glm::mat4 vision_image_to_view()
{
    return glm::translate(glm::mat4(1.0F), glm::vec3(-1.0F, 1.0F, 0.0F))
        * glm::scale(glm::mat4(1.0F), glm::vec3(2.0F, -2.0F, 1.0F));
}

std::shared_ptr<Kakshya::MeshAssemblyContainer> make_vision_assembly()
{
    auto assembly = std::make_shared<MeshAssemblyContainer>();
    std::ignore = Kakshya::MeshAssemblyInsertion(*assembly).add_node("frame", std::nullopt, vision_image_to_view());
    return assembly;
}

std::shared_ptr<const Kakshya::SpatialData> vision_source(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly, std::string_view name)
{
    const auto* data = points_named(assembly, name);
    return data ? std::shared_ptr<const SpatialData>(assembly, data) : nullptr;
}

std::shared_ptr<const Kakshya::SpatialData> vision_source(const VisionResult& result, std::string_view name)
{
    const auto* found = std::get_if<std::shared_ptr<Kakshya::MeshAssemblyContainer>>(&result.structured);
    return found ? vision_source(*found, name) : nullptr;
}

std::vector<Kinesis::Vision::Contour> vision_contours(const VisionResult& result)
{
    const auto frame = vision_source(result, "contours");
    return frame ? contours_of(*frame) : std::vector<Kinesis::Vision::Contour> {};
}

std::vector<Kinesis::Vision::Keypoint> vision_keypoints(const VisionResult& result)
{
    const auto frame = vision_source(result, "keypoints");
    return frame ? keypoints_of(*frame) : std::vector<Kinesis::Vision::Keypoint> {};
}

std::vector<Kinesis::Vision::TrackResult> vision_tracks(const VisionResult& result)
{
    const auto frame = vision_source(result, "tracks");
    return frame ? tracks_of(*frame) : std::vector<Kinesis::Vision::TrackResult> {};
}

void add_vision_boxes(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const AABB2D> boxes,
    std::vector<Kakshya::SpatialAttribute> box_values)
{
    if (boxes.empty()) {
        return;
    }

    std::vector<glm::vec3> positions;
    std::vector<uint32_t> triangles;
    Kakshya::FaceList faces;
    positions.reserve(boxes.size() * 4);
    triangles.reserve(boxes.size() * 6);
    faces.sizes.assign(boxes.size(), 4U);

    for (const auto& box : boxes) {
        const auto first = static_cast<uint32_t>(positions.size());
        positions.insert(positions.end(),
            { { box.min.x, box.min.y, 0.0F }, { box.min.x, box.max.y, 0.0F },
                { box.max.x, box.max.y, 0.0F }, { box.max.x, box.min.y, 0.0F } });
        triangles.insert(triangles.end(), { first, first + 1, first + 2, first, first + 2, first + 3 });
        faces.corners.insert(faces.corners.end(), { first, first + 1, first + 2, first + 3 });
    }

    if (auto mesh = Kakshya::MeshData::from_positions(positions, triangles)) {
        mesh->faces = std::move(faces);

        Kakshya::MeshAssemblyInsertion put(assembly);
        const auto source = put.add_mesh(std::move(*mesh), "boxes");
        if (!box_values.empty()) {
            Facets facets;
            facets.set(Kakshya::MeshAssemblyAttributes { .values = std::move(box_values) });
            assembly.set_source_facets(source, std::move(facets));
        }
        std::ignore = put.add_instance("boxes", source, frame_row(assembly));
    }
}

Kakshya::SpatialData contour_data(std::span<const Kinesis::Vision::Contour> contours)
{
    SpatialData data { .topology = PrimitiveTopology::LINE_STRIP };
    std::vector<float> area;
    std::vector<float> perimeter;
    std::vector<uint32_t> parent;
    std::vector<uint32_t> label;

    for (const auto& contour : contours) {
        for (const auto& point : contour.points) {
            data.vertices.push_back(vertex_at(point));
        }
        if (!contour.points.empty()) {
            data.vertices.push_back(vertex_at(contour.points.front()));
        }
        data.vertex_counts_per_curve.push_back(
            contour.points.empty() ? 0 : static_cast<int32_t>(contour.points.size() + 1));
        area.push_back(contour.area);
        perimeter.push_back(contour.perimeter);
        parent.push_back(contour.parent_label);
        label.push_back(contour.label_id);
    }

    data.attributes = {
        { .name = "area", .scope = SpatialScope::Uniform, .values = std::move(area) },
        { .name = "perimeter", .scope = SpatialScope::Uniform, .values = std::move(perimeter) },
        { .name = "parent", .scope = SpatialScope::Uniform, .values = std::move(parent) },
        { .name = "label", .scope = SpatialScope::Uniform, .values = std::move(label) },
    };
    return data;
}

void add_vision_contours(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const Kinesis::Vision::Contour> contours)
{
    show_points(assembly, contour_data(contours), "contours");
}

Kakshya::SpatialData keypoint_data(std::span<const Kinesis::Vision::Keypoint> keypoints)
{
    SpatialData data { .topology = PrimitiveTopology::POINT_LIST };
    data.vertices.reserve(keypoints.size());
    for (const auto& keypoint : keypoints) {
        auto vertex = vertex_at(keypoint.position);
        vertex.scalar = keypoint.response;
        data.vertices.push_back(vertex);
    }
    list_scalar(data);
    return data;
}

void add_vision_keypoints(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const Kinesis::Vision::Keypoint> keypoints)
{
    show_points(assembly, keypoint_data(keypoints), "keypoints");
}

Kakshya::SpatialData track_data(std::span<const Kinesis::Vision::TrackResult> tracks)
{
    SpatialData data { .topology = PrimitiveTopology::POINT_LIST };
    std::vector<uint32_t> tracked;
    std::vector<float> residual;
    std::vector<uint32_t> age;

    for (const auto& track : tracks) {
        data.vertices.push_back(vertex_at(track.position));
        data.ids.push_back(track.id);
        data.velocities.emplace_back(track.position - track.previous, 0.0F);
        tracked.push_back(track.tracked ? 1U : 0U);
        residual.push_back(track.error);
        age.push_back(track.age);
    }

    data.attributes = {
        { .name = "tracked", .scope = SpatialScope::Varying, .values = std::move(tracked) },
        { .name = "error", .scope = SpatialScope::Varying, .values = std::move(residual) },
        { .name = "age", .scope = SpatialScope::Varying, .values = std::move(age) },
    };
    return data;
}

void add_vision_tracks(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const Kinesis::Vision::TrackResult> tracks)
{
    show_points(assembly, track_data(tracks), "tracks");
}

void add_vision_points(Kakshya::MeshAssemblyContainer& assembly, Kakshya::SpatialData data, const std::string& name)
{
    show_points(assembly, std::move(data), name);
}

Kakshya::SpatialData person_data(std::span<const glm::vec3> joints, float min_confidence)
{
    SpatialData data { .topology = PrimitiveTopology::POINT_LIST };
    std::vector<uint32_t> visible;
    data.vertices.reserve(joints.size());
    visible.reserve(joints.size());
    for (const auto& joint : joints) {
        auto vertex = vertex_at(glm::vec2(joint));
        vertex.scalar = joint.z;
        data.vertices.push_back(vertex);
        visible.push_back(joint.z >= min_confidence ? 1U : 0U);
    }
    list_scalar(data);
    data.attributes = {
        { .name = "visible", .scope = SpatialScope::Varying, .values = std::move(visible) },
        { .name = "id", .scope = SpatialScope::Constant, .values = std::vector<uint32_t> { 0U } },
        { .name = "box", .scope = SpatialScope::Constant, .values = std::vector<glm::vec4> { glm::vec4 { 0.0F } } },
    };
    return data;
}

void set_person(Kakshya::SpatialData& person, uint32_t id, const AABB2D& box)
{
    for (auto& attribute : person.attributes) {
        if (attribute.name == "id") {
            attribute.values = std::vector<uint32_t> { id };
        } else if (attribute.name == "box") {
            attribute.values = std::vector<glm::vec4> { { box.min.x, box.min.y, box.max.x, box.max.y } };
        }
    }
}

void add_vision_poses(Kakshya::MeshAssemblyContainer& assembly,
    std::span<const Kakshya::SpatialData> people)
{
    Kakshya::MeshAssemblyInsertion put(assembly);

    for (const auto& person : people) {
        const size_t count = std::min(person.vertices.size(), wholebody_joint_count);
        const auto visible = vision_values<uint32_t>(person, "visible");
        const auto seen = [&](size_t joint) { return joint < count && joint < visible.size() && visible[joint] != 0U; };

        SpatialData bones { .topology = PrimitiveTopology::LINE_LIST };
        const auto connect = [&](std::span<const std::array<uint8_t, 2>> pairs) {
            for (const auto& [from, to] : pairs) {
                if (!seen(from) || !seen(to)) {
                    continue;
                }
                bones.vertices.push_back(vertex_at(flat(person.vertices[from])));
                bones.vertices.push_back(vertex_at(flat(person.vertices[to])));
                bones.vertex_counts_per_curve.push_back(2);
            }
        };
        connect(Kinesis::Vision::bones);
        connect(Kinesis::Vision::wholebody_bones);

        const auto joint_source = put.add_points(person, "joints");
        const auto bone_source = put.add_points(std::move(bones), "bones");
        const auto row = put.add_instance("person", joint_source, frame_row(assembly));
        if (!row) {
            continue;
        }

        std::vector<uint64_t> joints;
        joints.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            const int parent = joint_parents[i];
            glm::vec2 offset = flat(person.vertices[i]);
            if (parent >= 0) {
                offset -= flat(person.vertices[static_cast<size_t>(parent)]);
            }
            const auto node = put.add_node(joint_name(i), parent < 0 ? *row : joints[static_cast<size_t>(parent)],
                glm::translate(glm::mat4(1.0F), glm::vec3(offset, 0.0F)));
            joints.push_back(node.value_or(*row));
        }
        std::ignore = assembly.add_skeleton(std::move(joints));
        std::ignore = put.add_instance("bones", bone_source, *row);
    }
}

std::shared_ptr<Kakshya::MeshAssemblyContainer> without_vision_poses(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly)
{
    if (!assembly) {
        return make_vision_assembly();
    }
    if (!points_named(assembly, "joints")) {
        return std::make_shared<MeshAssemblyContainer>(assembly->get_data());
    }

    auto out = make_vision_assembly();
    for (const auto& source : assembly->get_data().sources) {
        if (source.name == "joints" || source.name == "bones") {
            continue;
        }
        const auto index = out->add_source(source);
        std::ignore = Kakshya::MeshAssemblyInsertion(*out).add_instance(source.name, index, frame_row(*out));
    }
    return out;
}

bool has_vision_source(const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly, std::string_view name)
{
    if (!assembly) {
        return false;
    }
    return std::ranges::any_of(assembly->get_data().sources,
        [name](const auto& source) { return source.name == name; });
}

void add_vision_sources(Kakshya::MeshAssemblyContainer& assembly,
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& from)
{
    if (!from) {
        return;
    }
    for (const auto& source : from->get_data().sources) {
        const auto index = assembly.add_source(source);
        std::ignore = Kakshya::MeshAssemblyInsertion(assembly).add_instance(source.name, index, frame_row(assembly));
    }
}

std::vector<AABB2D> vision_boxes(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly)
{
    std::vector<AABB2D> out;
    if (!assembly) {
        return out;
    }
    for (const auto& source : assembly->get_data().sources) {
        if (source.name != "boxes") {
            continue;
        }
        const auto* mesh = std::get_if<Kakshya::MeshData>(&source.geometry);
        const auto* bytes = mesh ? std::get_if<std::vector<uint8_t>>(&mesh->vertex_variant) : nullptr;
        if (!bytes) {
            break;
        }
        const auto positions = Kinesis::read_vertex_positions(*bytes, mesh->layout);
        if (!positions) {
            break;
        }
        for (size_t first = 0; first + 4 <= positions->size(); first += 4) {
            glm::vec2 low { (*positions)[first] };
            glm::vec2 high { low };
            for (size_t corner = 1; corner < 4; ++corner) {
                low = glm::min(low, glm::vec2((*positions)[first + corner]));
                high = glm::max(high, glm::vec2((*positions)[first + corner]));
            }
            out.push_back({ .min = low, .max = high });
        }
        break;
    }
    return out;
}

std::vector<Kinesis::Vision::Contour> contours_of(const Kakshya::SpatialData& source)
{
    std::vector<Kinesis::Vision::Contour> out;
    const auto* data = &source;
    out.reserve(data->vertex_counts_per_curve.size());

    size_t first = 0;
    for (size_t i = 0; i < data->vertex_counts_per_curve.size(); ++i) {
        const auto count = static_cast<size_t>(std::max(data->vertex_counts_per_curve[i], 0));
        if (first + count > data->vertices.size()) {
            break;
        }
        Kinesis::Vision::Contour contour {
            .points = {},
            .area = value_at<float>(*data, "area", i),
            .perimeter = value_at<float>(*data, "perimeter", i),
            .parent_label = value_at<uint32_t>(*data, "parent", i, Kinesis::Vision::Contour::no_parent),
            .label_id = value_at<uint32_t>(*data, "label", i),
        };
        for (size_t point = 0; point + 1 < count; ++point) {
            contour.points.push_back(flat(data->vertices[first + point]));
        }
        out.push_back(std::move(contour));
        first += count;
    }
    return out;
}

std::vector<Kinesis::Vision::Contour> vision_contours(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly)
{
    const auto* data = points_named(assembly, "contours");
    return data ? contours_of(*data) : std::vector<Kinesis::Vision::Contour> {};
}

std::vector<Kinesis::Vision::Keypoint> keypoints_of(const Kakshya::SpatialData& source)
{
    std::vector<Kinesis::Vision::Keypoint> out;
    const auto* data = &source;
    out.reserve(data->vertices.size());
    for (const auto& vertex : data->vertices) {
        out.push_back({ .position = flat(vertex), .response = vertex.scalar });
    }
    return out;
}

std::vector<Kinesis::Vision::Keypoint> vision_keypoints(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly)
{
    const auto* data = points_named(assembly, "keypoints");
    return data ? keypoints_of(*data) : std::vector<Kinesis::Vision::Keypoint> {};
}

std::vector<Kinesis::Vision::TrackResult> tracks_of(const Kakshya::SpatialData& source)
{
    std::vector<Kinesis::Vision::TrackResult> out;
    const auto* data = &source;
    out.reserve(data->vertices.size());
    for (size_t i = 0; i < data->vertices.size(); ++i) {
        const glm::vec2 position = flat(data->vertices[i]);
        const glm::vec2 moved = i < data->velocities.size() ? glm::vec2(data->velocities[i]) : glm::vec2 {};
        out.push_back({
            .position = position,
            .error = value_at<float>(*data, "error", i),
            .tracked = value_at<uint32_t>(*data, "tracked", i) != 0U,
            .previous = position - moved,
            .id = i < data->ids.size() ? static_cast<uint32_t>(data->ids[i]) : 0U,
            .age = value_at<uint32_t>(*data, "age", i),
        });
    }
    return out;
}

std::vector<Kinesis::Vision::TrackResult> vision_tracks(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly)
{
    const auto* data = points_named(assembly, "tracks");
    return data ? tracks_of(*data) : std::vector<Kinesis::Vision::TrackResult> {};
}

std::vector<std::shared_ptr<const Kakshya::SpatialData>> vision_poses(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly)
{
    std::vector<std::shared_ptr<const SpatialData>> out;
    if (!assembly) {
        return out;
    }
    for (const auto& source : assembly->get_data().sources) {
        const auto* data = source.name == "joints" ? std::get_if<SpatialData>(&source.geometry) : nullptr;
        if (data) {
            out.emplace_back(assembly, data);
        }
    }
    return out;
}

} // namespace MayaFlux::Kinesis::Vision
