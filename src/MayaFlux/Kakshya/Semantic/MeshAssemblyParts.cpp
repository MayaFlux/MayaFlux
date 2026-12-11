#include "MeshAssemblyParts.hpp"

#include "MayaFlux/Kakshya/NDData/SpatialAccess.hpp"
#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Kinesis/Polyhedral/VertexRecords.hpp"
#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"

namespace MayaFlux::Kakshya {

MeshAssemblyRowKind row_kind(const MeshAssemblyContainer& assembly, size_t row)
{
    const auto placement = assembly.placement(row);
    if (!placement || !placement->source) {
        return MeshAssemblyRowKind::Joint;
    }
    if (assembly.mesh(*placement->source)) {
        return MeshAssemblyRowKind::Mesh;
    }
    if (assembly.lens(*placement->source)) {
        return MeshAssemblyRowKind::Camera;
    }
    if (assembly.light(*placement->source)) {
        return MeshAssemblyRowKind::Light;
    }
    if (const auto* spatial = assembly.spatial(*placement->source)) {
        return spatial->topology == Portal::Graphics::PrimitiveTopology::POINT_LIST
            ? MeshAssemblyRowKind::Points
            : MeshAssemblyRowKind::Curves;
    }
    return MeshAssemblyRowKind::Joint;
}

namespace {

    /** Which input points make an output point, and how much each counts. */
    using Blend = std::vector<std::pair<size_t, float>>;

    /** One output point of a curve: what shapes it, and what its per span end values are read from. */
    struct CurveSample {
        Blend shape;
        size_t span {};
        float along {};
    };

    std::array<float, 4> cubic_weights(MeshAssemblyCurveBasis basis, float t)
    {
        const float t2 = t * t;
        const float t3 = t2 * t;
        const float s = 1.0F - t;
        switch (basis) {
        case MeshAssemblyCurveBasis::Bezier:
            return { s * s * s, 3.0F * s * s * t, 3.0F * s * t2, t3 };
        case MeshAssemblyCurveBasis::Bspline:
            return { s * s * s / 6.0F, (3.0F * t3 - 6.0F * t2 + 4.0F) / 6.0F,
                (-3.0F * t3 + 3.0F * t2 + 3.0F * t + 1.0F) / 6.0F, t3 / 6.0F };
        case MeshAssemblyCurveBasis::CatmullRom:
            return { 0.5F * (-t3 + 2.0F * t2 - t), 0.5F * (3.0F * t3 - 5.0F * t2 + 2.0F),
                0.5F * (-3.0F * t3 + 4.0F * t2 + t), 0.5F * (t3 - t2) };
        case MeshAssemblyCurveBasis::Hermite:
            return { 2.0F * t3 - 3.0F * t2 + 1.0F, t3 - 2.0F * t2 + t, -2.0F * t3 + 3.0F * t2, t3 - t2 };
        default:
            return { t3, t2, t, 1.0F };
        }
    }

    /** The nonzero B-spline basis functions of a knot span at @p u, by the Cox and de Boor recurrence. */
    std::vector<float> knot_weights(std::span<const float> knots, size_t span, size_t degree, float u)
    {
        std::vector<float> weights(degree + 1, 0.0F);
        std::vector<float> left(degree + 1, 0.0F);
        std::vector<float> right(degree + 1, 0.0F);
        weights[0] = 1.0F;
        for (size_t j = 1; j <= degree; ++j) {
            left[j] = u - knots[span + 1 - j];
            right[j] = knots[span + j] - u;
            float saved = 0.0F;
            for (size_t r = 0; r < j; ++r) {
                const float width = right[r + 1] + left[j - r];
                const float share = width != 0.0F ? weights[r] / width : 0.0F;
                weights[r] = saved + right[r + 1] * share;
                saved = left[j - r] * share;
            }
            weights[j] = saved;
        }
        return weights;
    }

    /** The output points of one curve, empty for one that keeps its own. */
    std::vector<CurveSample> samples_of(const MeshAssemblyCurveForm& form, size_t first, size_t count,
        size_t order, std::span<const float> knots, uint32_t segments)
    {
        std::vector<CurveSample> out;
        if (form.type == MeshAssemblyCurveType::VariableOrder) {
            if (order < 2 || count < order) {
                return out;
            }
            const size_t degree = order - 1;
            /** Curves that state no knots take even ones: ending at the end points, or going round. */
            std::vector<float> even;
            size_t reach = count;
            if (knots.size() < count + order) {
                reach = form.periodic ? count + degree : count;
                for (size_t k = 0; k < reach + order; ++k) {
                    even.push_back(form.periodic
                            ? static_cast<float>(k)
                            : static_cast<float>(std::clamp(k, degree, reach) - degree));
                }
                knots = even;
            }
            for (size_t span = degree; span < reach; ++span) {
                const size_t steps = span + 1 == reach ? segments + 1 : segments;
                for (size_t step = 0; step < steps; ++step) {
                    const float along = static_cast<float>(step) / static_cast<float>(segments);
                    const float u = knots[span] + along * (knots[span + 1] - knots[span]);
                    const auto weights = knot_weights(knots, span, degree, u);
                    CurveSample sample { .shape = {}, .span = span - degree, .along = along };
                    for (size_t k = 0; k <= degree; ++k) {
                        sample.shape.emplace_back(first + (span - degree + k) % count, weights[k]);
                    }
                    out.push_back(std::move(sample));
                }
            }
            return out;
        }

        using Basis = MeshAssemblyCurveBasis;
        if (form.type == MeshAssemblyCurveType::Linear || form.basis == Basis::None || count < 4) {
            return out;
        }
        size_t spans = 0;
        size_t stride = 1;
        switch (form.basis) {
        case Basis::Bezier:
            stride = 3;
            spans = form.periodic ? count / 3 : (count - 1) / 3;
            break;
        case Basis::Hermite:
            stride = 2;
            spans = form.periodic ? count / 2 : count / 2 - 1;
            break;
        case Basis::Power:
            stride = 4;
            spans = count / 4;
            break;
        default:
            spans = form.periodic ? count : count - 3;
            break;
        }
        for (size_t span = 0; span < spans; ++span) {
            const size_t steps = span + 1 == spans ? segments + 1 : segments;
            for (size_t step = 0; step < steps; ++step) {
                const float along = static_cast<float>(step) / static_cast<float>(segments);
                const auto weights = cubic_weights(form.basis, along);
                CurveSample sample { .shape = {}, .span = span, .along = along };
                for (size_t k = 0; k < 4; ++k) {
                    sample.shape.emplace_back(first + (span * stride + k) % count, weights[k]);
                }
                out.push_back(std::move(sample));
            }
        }
        return out;
    }

    template <typename T>
    T blended(const std::vector<T>& values, const Blend& blend)
    {
        if constexpr (std::is_same_v<T, float> || std::is_same_v<T, glm::vec2> || std::is_same_v<T, glm::vec3>
            || std::is_same_v<T, glm::vec4>) {
            T sum {};
            for (const auto& [index, weight] : blend) {
                sum += values[index] * weight;
            }
            return sum;
        } else {
            return values[std::ranges::max_element(blend, {}, &std::pair<size_t, float>::second)->first];
        }
    }

}

SpatialData trace_curves(const SpatialData& frame, const MeshAssemblyCurveForm& form, uint32_t segments)
{
    if (form.type == MeshAssemblyCurveType::Linear || segments == 0) {
        return frame;
    }

    SpatialData out;
    out.topology = frame.topology;
    out.layout = frame.layout;
    const auto positions = frame.vertices | std::views::transform(&Vertex::position) | std::ranges::to<std::vector>();
    const size_t points = positions.size();

    /** Per output point: its shape, and where among the span end values it reads. */
    std::vector<Blend> shape;
    std::vector<Blend> ends;
    size_t first = 0;
    size_t knot = 0;
    size_t end_values = 0;
    for (size_t curve = 0; curve < frame.vertex_counts_per_curve.size(); ++curve) {
        const auto count = static_cast<size_t>(std::max(frame.vertex_counts_per_curve[curve], 0));
        if (first + count > points) {
            break;
        }
        const size_t order = curve < form.orders.size() ? form.orders[curve] : 0;
        const auto knots = order > 0 && knot + count + order <= form.knots.size()
            ? std::span<const float>(form.knots).subspan(knot, count + order)
            : std::span<const float> {};
        const auto samples = samples_of(form, first, count, order, knots, segments);

        if (samples.empty()) {
            for (size_t i = 0; i < count; ++i) {
                shape.push_back({ { first + i, 1.0F } });
                ends.push_back({ { end_values + i, 1.0F } });
            }
            end_values += count;
        } else {
            const size_t spans = samples.back().span + 1;
            const size_t held = form.periodic ? spans : spans + 1;
            for (const auto& sample : samples) {
                shape.push_back(sample.shape);
                ends.push_back({ { end_values + sample.span, 1.0F - sample.along },
                    { end_values + (sample.span + 1) % held, sample.along } });
            }
            end_values += held;
        }
        out.vertex_counts_per_curve.push_back(static_cast<int32_t>(samples.empty() ? count : samples.size()));
        first += count;
        knot += count + order;
    }

    /**
     * What a point's values are read with. A Hermite curve's odd points are tangents and carry
     * none, and power coefficients are not points, so a span's first and last stand for it.
     */
    const bool cubic = form.type == MeshAssemblyCurveType::Cubic;
    const auto carried = [&](size_t at) -> Blend {
        const Blend& held = shape[at];
        if (!cubic || held.size() != 4) {
            return held;
        }
        if (form.basis == MeshAssemblyCurveBasis::Hermite) {
            return { held[0], held[2] };
        }
        if (form.basis == MeshAssemblyCurveBasis::Power) {
            const float along = held[2].second;
            return { { held[0].first, 1.0F - along }, { held[3].first, along } };
        }
        return held;
    };

    std::vector<std::pair<const Vertex*, float>> sources;
    for (size_t at = 0; at < shape.size(); ++at) {
        sources.clear();
        for (const auto& [index, weight] : carried(at)) {
            sources.emplace_back(&frame.vertices[index], weight);
        }
        Vertex vertex = blend_spatial_columns(frame.layout, blended(frame.vertices, shape[at]), sources);
        vertex.position = blended(positions, shape[at]);
        out.vertices.push_back(vertex);
        if (frame.velocities.size() == points) {
            out.velocities.push_back(blended(frame.velocities, shape[at]));
        }
    }

    for (const auto& attribute : frame.attributes) {
        std::visit(
            [&](const auto& values) {
                using Held = std::remove_cvref_t<decltype(values)>;
                if (attribute.scope != SpatialScope::Varying) {
                    out.attributes.push_back(attribute);
                    return;
                }
                const bool per_point = values.size() == points;
                if (!per_point && values.size() != end_values) {
                    return;
                }
                Held traced;
                traced.reserve(shape.size());
                for (size_t at = 0; at < shape.size(); ++at) {
                    traced.push_back(blended(values, per_point ? carried(at) : ends[at]));
                }
                out.attributes.push_back({ .name = attribute.name, .scope = attribute.scope,
                    .values = DataVariant { std::move(traced) } });
            },
            attribute.values);
    }
    return out;
}

namespace {

    std::vector<MeshVertex> vertices_of(const MeshData& mesh)
    {
        const auto* bytes = std::get_if<std::vector<uint8_t>>(&mesh.vertex_variant);
        if (!bytes || mesh.layout.stride_bytes != sizeof(MeshVertex)) {
            return {};
        }
        std::vector<MeshVertex> out(bytes->size() / sizeof(MeshVertex));
        std::memcpy(out.data(), bytes->data(), out.size() * sizeof(MeshVertex));
        return out;
    }

    bool regroup(MeshData& mesh, const MeshAssemblyFaceSets& held)
    {
        auto* bytes = std::get_if<std::vector<uint8_t>>(&mesh.vertex_variant);
        if (!bytes || mesh.layout.stride_bytes != sizeof(MeshVertex)) {
            return false;
        }

        for (size_t at = 0; at + sizeof(MeshVertex) <= bytes->size(); at += sizeof(MeshVertex)) {
            uint32_t group = 0;
            std::memcpy(&group, bytes->data() + at + offsetof(MeshVertex, group), sizeof(group));
            if (group == 0) {
                continue;
            }
            const auto material = group <= held.sets.size() ? held.sets[group - 1].material : std::nullopt;
            group = material ? static_cast<uint32_t>(*material) + 1 : 0;
            std::memcpy(bytes->data() + at + offsetof(MeshVertex, group), &group, sizeof(group));
        }
        return true;
    }

    Kinesis::SubdivisionRules shape_rules(const MeshAssemblySubdivision& rules)
    {
        Kinesis::SubdivisionRules shape;
        if (rules.scheme == "loop") {
            shape.scheme = Kinesis::SubdivisionScheme::Loop;
        } else if (rules.scheme == "bilinear") {
            shape.scheme = Kinesis::SubdivisionScheme::Bilinear;
        }
        shape.boundary = rules.boundary == 1 ? Kinesis::BoundaryRule::PinnedCorners : Kinesis::BoundaryRule::Curved;
        shape.holes.assign(rules.holes.begin(), rules.holes.end());
        for (size_t i = 0; i < std::min(rules.corner_indices.size(), rules.corner_sharpness.size()); ++i) {
            shape.corners.push_back({ static_cast<uint32_t>(rules.corner_indices[i]), rules.corner_sharpness[i] });
        }

        /** A sharpness is given for each chain of creased edges, or for each edge of them. */
        size_t edges = 0;
        for (const int32_t length : rules.crease_lengths) {
            edges += static_cast<size_t>(std::max(length - 1, 0));
        }
        const bool per_edge = rules.crease_sharpness.size() == edges
            && rules.crease_sharpness.size() != rules.crease_lengths.size();
        size_t at = 0;
        size_t edge = 0;
        for (size_t chain = 0; chain < rules.crease_lengths.size(); ++chain) {
            const auto length = static_cast<size_t>(std::max(rules.crease_lengths[chain], 0));
            for (size_t i = 0; i + 1 < length && at + i + 1 < rules.crease_indices.size(); ++i, ++edge) {
                const size_t held = per_edge ? edge : chain;
                if (held < rules.crease_sharpness.size()) {
                    shape.creases.push_back({ static_cast<uint32_t>(rules.crease_indices[at + i]),
                        static_cast<uint32_t>(rules.crease_indices[at + i + 1]), rules.crease_sharpness[held] });
                }
            }
            at += length;
        }
        return shape;
    }

    Kinesis::SubdivisionRules surface_rules(
        const MeshAssemblySubdivision& rules, const Kinesis::SubdivisionRules& shape)
    {
        Kinesis::SubdivisionRules surface { .scheme = shape.scheme, .boundary = Kinesis::BoundaryRule::Curved,
            .creases = {}, .corners = {}, .holes = shape.holes };
        switch (rules.face_varying_boundary) {
        case 1:
            surface.boundary = Kinesis::BoundaryRule::PinnedCorners;
            break;
        case 2:
            break;
        case 3:
            surface.boundary = Kinesis::BoundaryRule::Pinned;
            break;
        default:
            surface.scheme = shape.scheme == Kinesis::SubdivisionScheme::Loop
                ? Kinesis::SubdivisionScheme::Loop
                : Kinesis::SubdivisionScheme::Bilinear;
            surface.boundary = Kinesis::BoundaryRule::Pinned;
            break;
        }
        return surface;
    }

    bool holds_heights(const MeshAssemblyTexture& texture)
    {
        const auto& image = texture.image;
        const auto* values = image ? image->as_float() : nullptr;
        return values && image->width > 0 && image->height > 0 && image->channels == 1
            && values->size() >= static_cast<size_t>(image->width) * image->height;
    }

    /** The height at a coordinate, between the four nearest texels, wrapped as the texture says. */
    float height_at(const MeshAssemblyTexture& texture, glm::vec2 uv)
    {
        if (texture.transform) {
            uv = texture.transform->linear * uv + texture.transform->offset;
        }
        const auto& image = *texture.image;
        const auto& values = *image.as_float();
        const auto texel = [](int64_t at, uint32_t extent, MeshAssemblyWrap wrap) -> std::optional<size_t> {
            const auto size = static_cast<int64_t>(extent);
            switch (wrap) {
            case MeshAssemblyWrap::Repeat:
                return static_cast<size_t>(((at % size) + size) % size);
            case MeshAssemblyWrap::Mirror: {
                const int64_t period = 2 * size;
                const int64_t turned = ((at % period) + period) % period;
                return static_cast<size_t>(turned < size ? turned : period - 1 - turned);
            }
            case MeshAssemblyWrap::Decal:
                if (at < 0 || at >= size) {
                    return std::nullopt;
                }
                return static_cast<size_t>(at);
            default:
                return static_cast<size_t>(std::clamp<int64_t>(at, 0, size - 1));
            }
        };
        const float x = uv.x * static_cast<float>(image.width) - 0.5F;
        const float y = uv.y * static_cast<float>(image.height) - 0.5F;
        const auto left = static_cast<int64_t>(std::floor(x));
        const auto top = static_cast<int64_t>(std::floor(y));
        const auto read = [&](int64_t column, int64_t row) {
            const auto c = texel(column, image.width, texture.wrap_u);
            const auto r = texel(row, image.height, texture.wrap_v);
            return c && r ? values[*r * image.width + *c] : 0.0F;
        };
        const float across = x - static_cast<float>(left);
        const float down = y - static_cast<float>(top);
        return glm::mix(glm::mix(read(left, top), read(left + 1, top), across),
            glm::mix(read(left, top + 1), read(left + 1, top + 1), across), down);
    }

}

std::shared_ptr<const MeshRefinement> MeshRefinement::create(
    const MeshAssemblyContainer& assembly, size_t source, uint32_t levels, std::optional<uint64_t> material)
{
    const auto& data = assembly.get_data();
    if (levels == 0 || source >= data.sources.size()) {
        return nullptr;
    }
    const auto* rules = data.sources[source].facets.get<MeshAssemblySubdivision>();
    const auto* mesh = assembly.mesh(source);
    if (!mesh || (rules && !mesh->faces)) {
        return nullptr;
    }
    const auto coarse = vertices_of(*mesh);
    if (coarse.empty()) {
        return nullptr;
    }

    /** The displacement of each coarse vertex, by the material its face shows. */
    MeshData grouped = *mesh;
    const auto* face_sets = data.sources[source].facets.get<MeshAssemblyFaceSets>();
    const bool sorted = face_sets && regroup(grouped, *face_sets);
    const auto shown = vertices_of(grouped);
    const auto displacement_of = [&](size_t vertex) -> const MeshAssemblyDisplacement* {
        const auto held = sorted && shown[vertex].group != 0
            ? std::optional<uint64_t> { shown[vertex].group - 1 }
            : material;
        if (!held || *held >= data.materials.size()) {
            return nullptr;
        }
        const auto* found = data.materials[*held].facets.get<MeshAssemblyDisplacement>();
        return found && found->scale != 0.0F && holds_heights(found->heights) ? found : nullptr;
    };
    bool displaced = false;
    for (size_t v = 0; v < coarse.size() && !displaced; ++v) {
        displaced = displacement_of(v) != nullptr;
    }
    if (!rules && !displaced) {
        return nullptr;
    }

    FaceList faces;
    if (mesh->faces) {
        faces = *mesh->faces;
    } else {
        const auto* indices = std::get_if<std::vector<uint32_t>>(&mesh->index_variant);
        if (!indices || indices->empty() || indices->size() % 3 != 0) {
            return nullptr;
        }
        faces.sizes.assign(indices->size() / 3, 3U);
        faces.corners = *indices;
    }

    auto made = std::shared_ptr<MeshRefinement>(new MeshRefinement());
    Tables& tables = made->m_tables;
    tables.coarse_count = static_cast<uint32_t>(coarse.size());
    tables.smooth_normals = !rules;
    if (const auto* indices = std::get_if<std::vector<uint32_t>>(&mesh->index_variant)) {
        tables.coarse_triangles = *indices;
    }

    const auto* map = data.sources[source].facets.get<MeshAssemblyPointMap>();
    const bool mapped = map && map->of_vertex.size() == coarse.size()
        && std::ranges::all_of(map->of_vertex, [map](uint32_t p) { return p < map->point_count; });
    std::vector<uint32_t> point_of(coarse.size());
    size_t points = coarse.size();
    if (mapped) {
        point_of = map->of_vertex;
        points = map->point_count;
    } else if (!rules) {
        /** A triangle import splits a point into vertices, which are one again where they coincide. */
        std::map<std::array<float, 3>, uint32_t> placed;
        for (size_t v = 0; v < coarse.size(); ++v) {
            const auto& at = coarse[v].position;
            point_of[v] = placed.try_emplace({ at.x, at.y, at.z }, static_cast<uint32_t>(placed.size())).first->second;
        }
        points = placed.size();
    } else {
        std::iota(point_of.begin(), point_of.end(), 0U);
    }

    /** Vertices that agree on point, colour and coordinates are one to the surface values. */
    using Value = std::tuple<uint32_t, float, float, float, float, float, float, float, float, float, float>;
    std::map<Value, uint32_t> value_of;
    std::vector<uint32_t> welded(coarse.size());
    std::vector<uint32_t> value_vertex;
    std::vector<uint32_t> point_vertex(points, 0);
    for (size_t v = 0; v < coarse.size(); ++v) {
        const auto& held = coarse[v];
        const glm::vec3 facing = rules ? glm::vec3(0.0F) : held.normal;
        const Value key { point_of[v], held.uv.x, held.uv.y, held.color.x, held.color.y, held.color.z,
            held.color.w, held.weight, facing.x, facing.y, facing.z };
        const auto [it, added] = value_of.try_emplace(key, static_cast<uint32_t>(value_vertex.size()));
        if (added) {
            value_vertex.push_back(static_cast<uint32_t>(v));
        }
        welded[v] = it->second;
        point_vertex[point_of[v]] = static_cast<uint32_t>(v);
    }

    Kakshya::FaceList point_faces = faces;
    Kakshya::FaceList value_faces = faces;
    for (size_t c = 0; c < faces.corners.size(); ++c) {
        const uint32_t v = faces.corners[c];
        if (v >= coarse.size()) {
            return nullptr;
        }
        point_faces.corners[c] = point_of[v];
        value_faces.corners[c] = welded[v];
    }

    Kinesis::SubdivisionRules shape { .scheme = Kinesis::SubdivisionScheme::Bilinear,
        .boundary = Kinesis::BoundaryRule::Pinned, .creases = {}, .corners = {}, .holes = {} };
    Kinesis::SubdivisionRules surface = shape;
    if (rules) {
        shape = shape_rules(*rules);
        surface = surface_rules(*rules, shape);
    }

    const auto positions = Kinesis::subdivide_faces(point_faces, points, shape, levels);
    const auto values = Kinesis::subdivide_faces(value_faces, value_vertex.size(), surface, levels);
    if (!positions || !values || positions->faces.corners.size() != values->faces.corners.size()) {
        return nullptr;
    }

    const auto append = [](const Kinesis::VertexWeights& from, uint32_t vertex,
                            const std::vector<uint32_t>& stands_for, Kinesis::VertexWeights& to) {
        for (uint32_t i = from.offsets[vertex]; i < from.offsets[vertex + 1]; ++i) {
            to.sources.push_back(stands_for[from.sources[i]]);
            to.weights.push_back(from.weights[i]);
        }
        to.offsets.push_back(static_cast<uint32_t>(to.sources.size()));
    };

    /** A coarse vertex of each coarse face, whose group the face's vertices take. */
    std::vector<uint32_t> first_of(faces.sizes.size());
    for (size_t f = 0, begin = 0; f < faces.sizes.size(); begin += faces.sizes[f], ++f) {
        first_of[f] = faces.corners[begin];
    }

    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, uint32_t> vertex_of;
    tables.faces = positions->faces;
    /** The refined point of each finer vertex. */
    std::vector<uint32_t> point_at;
    size_t corner = 0;
    for (size_t f = 0; f < positions->faces.sizes.size(); ++f) {
        for (uint32_t k = 0; k < positions->faces.sizes[f]; ++k, ++corner) {
            const uint32_t point = positions->faces.corners[corner];
            const uint32_t value = values->faces.corners[corner];
            const uint32_t member = first_of[positions->parents[f]];
            const auto [it, added] = vertex_of.try_emplace(
                { point, value, coarse[member].group }, static_cast<uint32_t>(point_at.size()));
            if (added) {
                point_at.push_back(point);
                tables.face_vertex.push_back(member);
                append(positions->vertices, point, point_vertex, tables.shape);
                append(values->vertices, value, value_vertex, tables.surface);
            }
            tables.faces.corners[corner] = it->second;
        }
    }

    /**
     * What a normal is shared by: the point, and where the shape is kept as it was, the coarse
     * normal too, so that a hard edge stays hard.
     */
    using Facing = std::tuple<uint32_t, long, long, long>;
    std::vector<Facing> facing(point_at.size());
    std::vector<glm::vec3> coarse_normals(coarse.size());
    std::ranges::transform(coarse, coarse_normals.begin(), &MeshVertex::normal);
    for (size_t v = 0; v < point_at.size(); ++v) {
        const glm::vec3 held = rules ? glm::vec3(0.0F) : tables.surface.blend<glm::vec3>(coarse_normals, v);
        constexpr float k_apart = 1.0e4F;
        facing[v] = { point_at[v], std::lround(held.x * k_apart), std::lround(held.y * k_apart),
            std::lround(held.z * k_apart) };
    }
    std::map<Facing, std::vector<std::pair<uint32_t, uint32_t>>> round;
    corner = 0;
    for (const uint32_t size : tables.faces.sizes) {
        const size_t begin = corner;
        for (uint32_t k = 0; k < size; ++k, ++corner) {
            round[facing[tables.faces.corners[corner]]].emplace_back(
                tables.faces.corners[begin + (k + 1) % size], tables.faces.corners[begin + (k + size - 1) % size]);
        }
    }
    for (const auto& held : facing) {
        for (const auto& [next, before] : round[held]) {
            tables.pairs.neighbours.push_back(next);
            tables.pairs.neighbours.push_back(before);
        }
        tables.pairs.offsets.push_back(static_cast<uint32_t>(tables.pairs.neighbours.size() / 2));
    }

    if (!displaced) {
        return made;
    }

    std::vector<std::vector<uint32_t>> members(positions->vertices.size());
    for (size_t v = 0; v < point_at.size(); ++v) {
        members[point_at[v]].push_back(static_cast<uint32_t>(v));
    }

    const auto* sets = data.sources[source].facets.get<MeshAssemblyVertexSets>();
    std::vector<glm::vec2> first_uv(coarse.size());
    std::ranges::transform(coarse, first_uv.begin(), &MeshVertex::uv);
    std::vector<float> own(point_at.size(), 0.0F);
    for (size_t v = 0; v < point_at.size(); ++v) {
        const auto* held = displacement_of(tables.face_vertex[v]);
        if (!held) {
            continue;
        }
        const uint32_t set = held->heights.uv_set;
        const bool further = set > 0 && sets && set <= sets->uvs.size() && sets->uvs[set - 1].size() == coarse.size();
        const std::span<const glm::vec2> uvs = further ? std::span<const glm::vec2>(sets->uvs[set - 1]) : first_uv;
        own[v] = height_at(held->heights, tables.surface.blend<glm::vec2>(uvs, v)) * held->scale;
    }

    tables.heights.resize(point_at.size());
    for (size_t v = 0; v < point_at.size(); ++v) {
        const auto& shared = members[point_at[v]];
        float sum = 0.0F;
        for (const uint32_t member : shared) {
            sum += own[member];
            tables.around.sources.push_back(member);
            tables.around.weights.push_back(1.0F / static_cast<float>(shared.size()));
        }
        tables.heights[v] = sum / static_cast<float>(shared.size());
        tables.around.offsets.push_back(static_cast<uint32_t>(tables.around.sources.size()));
    }
    return made;
}

std::shared_ptr<const MeshRefinement> MeshRefinement::restore(Tables tables)
{
    const size_t vertices = tables.shape.size();
    const auto covers = [](const Kinesis::VertexWeights& weights, size_t count, size_t over) {
        return weights.size() == count && weights.sources.size() == weights.weights.size()
            && weights.offsets.back() == weights.sources.size() && std::ranges::is_sorted(weights.offsets)
            && std::ranges::all_of(weights.sources, [over](uint32_t v) { return v < over; });
    };
    const bool fits = vertices > 0
        && covers(tables.shape, vertices, tables.coarse_count)
        && covers(tables.surface, vertices, tables.coarse_count)
        && tables.face_vertex.size() == vertices
        && std::ranges::all_of(tables.face_vertex, [&](uint32_t v) { return v < tables.coarse_count; })
        && tables.pairs.size() == vertices && std::ranges::is_sorted(tables.pairs.offsets)
        && static_cast<size_t>(tables.pairs.offsets.back()) * 2 == tables.pairs.neighbours.size()
        && std::ranges::all_of(tables.pairs.neighbours, [vertices](uint32_t v) { return v < vertices; })
        && std::ranges::all_of(tables.faces.corners, [vertices](uint32_t v) { return v < vertices; })
        && (tables.heights.empty()
            || (tables.heights.size() == vertices && covers(tables.around, vertices, vertices)));
    if (!fits) {
        return nullptr;
    }
    auto made = std::shared_ptr<MeshRefinement>(new MeshRefinement());
    made->m_tables = std::move(tables);
    return made;
}

std::optional<MeshData> MeshRefinement::apply(const MeshData& coarse) const
{
    const auto held = vertices_of(coarse);
    if (held.size() != coarse_vertex_count()) {
        return std::nullopt;
    }

    std::vector<glm::vec3> position(held.size());
    std::vector<glm::vec3> normal(held.size());
    std::vector<glm::vec4> color(held.size());
    std::vector<glm::vec2> uv(held.size());
    std::vector<float> weight(held.size());
    for (size_t v = 0; v < held.size(); ++v) {
        position[v] = held[v].position;
        normal[v] = held[v].normal;
        color[v] = held[v].color;
        uv[v] = held[v].uv;
        weight[v] = held[v].weight;
    }

    std::vector<MeshVertex> out(vertex_count());
    std::vector<glm::vec3> placed(vertex_count());
    for (size_t v = 0; v < out.size(); ++v) {
        out[v].position = m_tables.shape.blend<glm::vec3>(position, v);
        out[v].color = m_tables.surface.blend<glm::vec4>(color, v);
        out[v].uv = m_tables.surface.blend<glm::vec2>(uv, v);
        out[v].weight = m_tables.surface.blend<float>(weight, v);
        out[v].group = held[m_tables.face_vertex[v]].group;
        placed[v] = out[v].position;
    }
    for (size_t v = 0; v < out.size(); ++v) {
        if (m_tables.smooth_normals) {
            const auto blended_normal = m_tables.surface.blend<glm::vec3>(normal, v);
            if (glm::dot(blended_normal, blended_normal) > 0.0F) {
                out[v].normal = glm::normalize(blended_normal);
            }
        } else if (const auto made = Kinesis::corner_pair_normal(placed, m_tables.pairs, v)) {
            out[v].normal = *made;
        }
    }

    auto made = MeshData::from_vertices(out, m_tables.faces);
    if (made && std::ranges::any_of(uv, [](const glm::vec2& held_uv) { return held_uv != glm::vec2(0.0F); })) {
        (void)Kinesis::write_vertex_tangents(*made);
    }
    return made;
}

MeshAssemblyVertexSets MeshRefinement::apply(const MeshAssemblyVertexSets& coarse) const
{
    const auto refined = [this](const auto& values) {
        using Held = std::remove_cvref_t<decltype(values[0])>;
        std::vector<Held> out;
        if (values.size() != coarse_vertex_count()) {
            return out;
        }
        out.reserve(vertex_count());
        for (size_t v = 0; v < vertex_count(); ++v) {
            out.push_back(m_tables.surface.blend<Held>(values, v));
        }
        return out;
    };

    MeshAssemblyVertexSets out;
    for (const auto& set : coarse.uvs) {
        out.uvs.push_back(refined(set));
    }
    for (const auto& set : coarse.colors) {
        out.colors.push_back(refined(set));
    }
    return out;
}

bool groups_to_materials(const MeshAssemblyContainer& assembly, size_t source, MeshData& mesh)
{
    const auto& sources = assembly.get_data().sources;
    const auto* held = source < sources.size() ? sources[source].facets.get<MeshAssemblyFaceSets>() : nullptr;
    return held && regroup(mesh, *held);
}

std::function<MeshData(const MeshData&)> drawn_mesh(
    const MeshAssemblyContainer& assembly, size_t source, std::shared_ptr<const MeshRefinement> refinement)
{
    const auto& sources = assembly.get_data().sources;
    const auto* held = source < sources.size() ? sources[source].facets.get<MeshAssemblyFaceSets>() : nullptr;
    if (!held && !refinement) {
        return {};
    }
    return [sets = held ? std::optional { *held } : std::nullopt, refinement = std::move(refinement)](
               const MeshData& shot) {
        MeshData out = shot;
        if (sets) {
            (void)regroup(out, *sets);
        }
        if (auto finer = refinement ? refinement->apply(out) : std::nullopt) {
            out = std::move(*finer);
        }
        return out;
    };
}

std::vector<MeshAssemblyPart> partition_assembly(
    const MeshAssemblyContainer& assembly, const MeshAssemblyPartition& partition)
{
    const size_t total = assembly.get_total_elements();

    MeshAssemblyPartContext context { .assembly = assembly, .groups = assembly.groups(), .group_of = {} };
    context.group_of.assign(total, std::nullopt);
    for (size_t group = 0; group < context.groups.size(); ++group) {
        for (const uint64_t row : context.groups[group].rows) {
            if (row < total) {
                context.group_of[row] = group;
            }
        }
    }

    std::vector<MeshAssemblyPart> parts;
    std::map<std::tuple<uint8_t, uint64_t, bool>, size_t> found;

    for (size_t row = 0; row < total; ++row) {
        const auto kind = row_kind(assembly, row);
        if (kind == MeshAssemblyRowKind::Joint || kind == MeshAssemblyRowKind::Light) {
            continue;
        }

        MeshAssemblyPartKey key = partition ? partition(context, row) : MeshAssemblyPartKey {};
        if (kind != MeshAssemblyRowKind::Mesh && kind != MeshAssemblyRowKind::Points) {
            key.instanced = false;
        }

        const auto id = std::tuple { static_cast<uint8_t>(kind), key.key, key.instanced };
        auto it = found.find(id);
        if (it == found.end()) {
            it = found.emplace(id, parts.size()).first;
            parts.push_back({ .kind = kind, .key = key, .rows = {} });
        }
        parts[it->second].rows.push_back(row);
    }
    return parts;
}

} // namespace MayaFlux::Kakshya
