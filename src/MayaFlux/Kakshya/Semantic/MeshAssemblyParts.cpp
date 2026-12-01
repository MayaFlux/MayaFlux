#include "MeshAssemblyParts.hpp"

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
    const size_t points = frame.positions.size();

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

    for (size_t at = 0; at < shape.size(); ++at) {
        out.positions.push_back(blended(frame.positions, shape[at]));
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

}

std::shared_ptr<const MeshRefinement> MeshRefinement::create(
    const MeshAssemblyContainer& assembly, size_t source, uint32_t levels)
{
    const auto& sources = assembly.get_data().sources;
    const auto* rules = source < sources.size() ? sources[source].facets.get<MeshAssemblySubdivision>() : nullptr;
    const auto* mesh = assembly.mesh(source);
    if (levels == 0 || !rules || !mesh || !mesh->faces) {
        return nullptr;
    }
    const auto coarse = vertices_of(*mesh);
    if (coarse.empty()) {
        return nullptr;
    }

    auto made = std::shared_ptr<MeshRefinement>(new MeshRefinement());
    made->m_coarse_count = coarse.size();

    const auto* map = sources[source].facets.get<MeshAssemblyPointMap>();
    const bool mapped = map && map->of_vertex.size() == coarse.size()
        && std::ranges::all_of(map->of_vertex, [map](uint32_t p) { return p < map->point_count; });
    std::vector<uint32_t> point_of(coarse.size());
    if (mapped) {
        point_of = map->of_vertex;
    } else {
        std::iota(point_of.begin(), point_of.end(), 0U);
    }
    const size_t points = mapped ? map->point_count : coarse.size();

    /** Vertices that agree on point, colour and coordinates are one to the surface values. */
    using Value = std::tuple<uint32_t, float, float, float, float, float, float, float>;
    std::map<Value, uint32_t> value_of;
    std::vector<uint32_t> welded(coarse.size());
    std::vector<uint32_t> value_vertex;
    std::vector<uint32_t> point_vertex(points, 0);
    for (size_t v = 0; v < coarse.size(); ++v) {
        const auto& held = coarse[v];
        const Value key { point_of[v], held.uv.x, held.uv.y, held.color.x, held.color.y, held.color.z,
            held.color.w, held.weight };
        const auto [it, added] = value_of.try_emplace(key, static_cast<uint32_t>(value_vertex.size()));
        if (added) {
            value_vertex.push_back(static_cast<uint32_t>(v));
        }
        welded[v] = it->second;
        point_vertex[point_of[v]] = static_cast<uint32_t>(v);
    }

    Kakshya::FaceList point_faces = *mesh->faces;
    Kakshya::FaceList value_faces = *mesh->faces;
    for (size_t c = 0; c < mesh->faces->corners.size(); ++c) {
        const uint32_t v = mesh->faces->corners[c];
        if (v >= coarse.size()) {
            return nullptr;
        }
        point_faces.corners[c] = point_of[v];
        value_faces.corners[c] = welded[v];
    }

    Kinesis::SubdivisionRules shape;
    if (rules->scheme == "loop") {
        shape.scheme = Kinesis::SubdivisionScheme::Loop;
    } else if (rules->scheme == "bilinear") {
        shape.scheme = Kinesis::SubdivisionScheme::Bilinear;
    }
    shape.boundary = rules->boundary == 1 ? Kinesis::BoundaryRule::PinnedCorners : Kinesis::BoundaryRule::Curved;
    shape.holes.assign(rules->holes.begin(), rules->holes.end());
    for (size_t i = 0; i < std::min(rules->corner_indices.size(), rules->corner_sharpness.size()); ++i) {
        shape.corners.push_back({ static_cast<uint32_t>(rules->corner_indices[i]), rules->corner_sharpness[i] });
    }

    /** A sharpness is given for each chain of creased edges, or for each edge of them. */
    size_t edges = 0;
    for (const int32_t length : rules->crease_lengths) {
        edges += static_cast<size_t>(std::max(length - 1, 0));
    }
    const bool per_edge = rules->crease_sharpness.size() == edges
        && rules->crease_sharpness.size() != rules->crease_lengths.size();
    size_t at = 0;
    size_t edge = 0;
    for (size_t chain = 0; chain < rules->crease_lengths.size(); ++chain) {
        const auto length = static_cast<size_t>(std::max(rules->crease_lengths[chain], 0));
        for (size_t i = 0; i + 1 < length && at + i + 1 < rules->crease_indices.size(); ++i, ++edge) {
            const size_t held = per_edge ? edge : chain;
            if (held < rules->crease_sharpness.size()) {
                shape.creases.push_back({ static_cast<uint32_t>(rules->crease_indices[at + i]),
                    static_cast<uint32_t>(rules->crease_indices[at + i + 1]), rules->crease_sharpness[held] });
            }
        }
        at += length;
    }

    Kinesis::SubdivisionRules surface { .scheme = shape.scheme, .boundary = Kinesis::BoundaryRule::Curved,
        .creases = {}, .corners = {}, .holes = shape.holes };
    switch (rules->face_varying_boundary) {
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
    std::vector<uint32_t> first_of(mesh->faces->sizes.size());
    for (size_t f = 0, begin = 0; f < mesh->faces->sizes.size(); begin += mesh->faces->sizes[f], ++f) {
        first_of[f] = mesh->faces->corners[begin];
    }

    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, uint32_t> vertex_of;
    made->m_faces = positions->faces;
    /** The refined point of each finer vertex, and the finer corners round each point. */
    std::vector<uint32_t> point_at;
    std::vector<std::vector<std::pair<uint32_t, uint32_t>>> round(positions->vertices.size());
    size_t corner = 0;
    for (size_t f = 0; f < positions->faces.sizes.size(); ++f) {
        const size_t begin = corner;
        for (uint32_t k = 0; k < positions->faces.sizes[f]; ++k, ++corner) {
            const uint32_t point = positions->faces.corners[corner];
            const uint32_t value = values->faces.corners[corner];
            const uint32_t member = first_of[positions->parents[f]];
            const auto [it, added] = vertex_of.try_emplace(
                { point, value, coarse[member].group }, static_cast<uint32_t>(point_at.size()));
            if (added) {
                point_at.push_back(point);
                made->m_face_vertex.push_back(member);
                append(positions->vertices, point, point_vertex, made->m_shape);
                append(values->vertices, value, value_vertex, made->m_surface);
            }
            made->m_faces.corners[corner] = it->second;
        }
        const size_t size = corner - begin;
        for (size_t k = 0; k < size; ++k) {
            round[positions->faces.corners[begin + k]].emplace_back(
                made->m_faces.corners[begin + (k + 1) % size], made->m_faces.corners[begin + (k + size - 1) % size]);
        }
    }

    for (const uint32_t point : point_at) {
        for (const auto& [next, before] : round[point]) {
            made->m_pairs.neighbours.push_back(next);
            made->m_pairs.neighbours.push_back(before);
        }
        made->m_pairs.offsets.push_back(static_cast<uint32_t>(made->m_pairs.neighbours.size() / 2));
    }
    return made;
}

std::optional<MeshData> MeshRefinement::apply(const MeshData& coarse) const
{
    const auto held = vertices_of(coarse);
    if (held.size() != coarse_vertex_count()) {
        return std::nullopt;
    }

    std::vector<glm::vec3> position(held.size());
    std::vector<glm::vec4> color(held.size());
    std::vector<glm::vec2> uv(held.size());
    std::vector<float> weight(held.size());
    for (size_t v = 0; v < held.size(); ++v) {
        position[v] = held[v].position;
        color[v] = held[v].color;
        uv[v] = held[v].uv;
        weight[v] = held[v].weight;
    }

    std::vector<MeshVertex> out(vertex_count());
    std::vector<glm::vec3> placed(vertex_count());
    for (size_t v = 0; v < out.size(); ++v) {
        out[v].position = m_shape.blend<glm::vec3>(position, v);
        out[v].color = m_surface.blend<glm::vec4>(color, v);
        out[v].uv = m_surface.blend<glm::vec2>(uv, v);
        out[v].weight = m_surface.blend<float>(weight, v);
        out[v].group = held[m_face_vertex[v]].group;
        placed[v] = out[v].position;
    }
    for (size_t v = 0; v < out.size(); ++v) {
        if (const auto normal = Kinesis::corner_pair_normal(placed, m_pairs, v)) {
            out[v].normal = *normal;
        }
    }

    auto made = MeshData::from_vertices(out, m_faces);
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
            out.push_back(m_surface.blend<Held>(values, v));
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
