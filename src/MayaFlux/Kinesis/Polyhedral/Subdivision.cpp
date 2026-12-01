#include "Subdivision.hpp"

namespace MayaFlux::Kinesis {

namespace {

    constexpr float k_pinned = std::numeric_limits<float>::infinity();

    /** One level's surface: the state the rules of the next one read. */
    struct Level {
        Kakshya::FaceList faces;
        std::vector<uint32_t> parents;
        std::vector<uint8_t> holes;
        std::unordered_map<uint64_t, float> creases;
        std::vector<float> corners;
        size_t vertex_count {};
    };

    struct Edge {
        uint32_t a {};
        uint32_t b {};
        uint32_t face_count {};
        std::array<uint32_t, 2> faces {};
        float sharpness {};
    };

    uint64_t edge_key(uint32_t a, uint32_t b)
    {
        return (static_cast<uint64_t>(std::min(a, b)) << 32U) | std::max(a, b);
    }

    /** Weights over the level's vertices, gathered term by term. */
    using Terms = std::vector<std::pair<uint32_t, float>>;

    /** Adds the vertices of one level, as weights over the coarse ones, to the weights of the next. */
    class Composer {
    public:
        explicit Composer(size_t coarse)
            : m_sum(coarse, 0.0F)
            , m_seen(coarse, 0)
        {
        }

        void append(const VertexWeights& below, const Terms& terms, VertexWeights& out)
        {
            m_touched.clear();
            for (const auto& [vertex, weight] : terms) {
                for (uint32_t i = below.offsets[vertex]; i < below.offsets[vertex + 1]; ++i) {
                    const uint32_t source = below.sources[i];
                    if (!m_seen[source]) {
                        m_seen[source] = 1;
                        m_touched.push_back(source);
                    }
                    m_sum[source] += below.weights[i] * weight;
                }
            }
            for (const uint32_t source : m_touched) {
                out.sources.push_back(source);
                out.weights.push_back(m_sum[source]);
                m_sum[source] = 0.0F;
                m_seen[source] = 0;
            }
            out.offsets.push_back(static_cast<uint32_t>(out.sources.size()));
        }

    private:
        std::vector<float> m_sum;
        std::vector<uint8_t> m_seen;
        std::vector<uint32_t> m_touched;
    };

    /** @p smooth scaled to what is left after @p share of @p sharp. */
    Terms mixed(Terms smooth, const Terms& sharp, float share)
    {
        if (share >= 1.0F) {
            return sharp;
        }
        if (share <= 0.0F) {
            return smooth;
        }
        for (auto& term : smooth) {
            term.second *= 1.0F - share;
        }
        for (const auto& [vertex, weight] : sharp) {
            smooth.emplace_back(vertex, weight * share);
        }
        return smooth;
    }

    void refine(Level& level, VertexWeights& weights, Composer& composer, const SubdivisionRules& rules)
    {
        const size_t vertices = level.vertex_count;
        const size_t face_count = level.faces.sizes.size();
        const bool loop = rules.scheme == SubdivisionScheme::Loop;
        const bool bilinear = rules.scheme == SubdivisionScheme::Bilinear;

        std::vector<uint32_t> offsets(face_count + 1, 0);
        for (size_t f = 0; f < face_count; ++f) {
            offsets[f + 1] = offsets[f] + level.faces.sizes[f];
        }

        std::vector<Edge> edges;
        std::unordered_map<uint64_t, uint32_t> edge_of;
        std::vector<uint32_t> corner_edge(level.faces.corners.size());
        std::vector<std::vector<uint32_t>> vertex_edges(vertices);
        std::vector<std::vector<uint32_t>> vertex_faces(vertices);

        for (size_t f = 0; f < face_count; ++f) {
            const uint32_t size = level.faces.sizes[f];
            for (uint32_t k = 0; k < size; ++k) {
                const uint32_t a = level.faces.corners[offsets[f] + k];
                const uint32_t b = level.faces.corners[offsets[f] + (k + 1) % size];
                const auto [it, added] = edge_of.try_emplace(edge_key(a, b), static_cast<uint32_t>(edges.size()));
                if (added) {
                    const auto held = level.creases.find(it->first);
                    edges.push_back({ .a = a, .b = b, .sharpness = held == level.creases.end() ? 0.0F : held->second });
                    vertex_edges[a].push_back(it->second);
                    if (a != b) {
                        vertex_edges[b].push_back(it->second);
                    }
                }
                auto& edge = edges[it->second];
                if (edge.face_count < 2) {
                    edge.faces[edge.face_count] = static_cast<uint32_t>(f);
                }
                ++edge.face_count;
                corner_edge[offsets[f] + k] = it->second;
                vertex_faces[a].push_back(static_cast<uint32_t>(f));
            }
        }
        for (auto& edge : edges) {
            if (edge.face_count != 2) {
                edge.sharpness = k_pinned;
            }
        }

        const auto face_terms = [&](Terms& terms, uint32_t f, float share) {
            const uint32_t size = level.faces.sizes[f];
            for (uint32_t k = 0; k < size; ++k) {
                terms.emplace_back(level.faces.corners[offsets[f] + k], share / static_cast<float>(size));
            }
        };

        VertexWeights next;

        for (size_t v = 0; v < vertices; ++v) {
            const auto self = static_cast<uint32_t>(v);
            const Terms stay { { self, 1.0F } };
            float held = level.corners[v];

            std::vector<uint32_t> sharp;
            bool boundary = false;
            for (const uint32_t e : vertex_edges[v]) {
                if (edges[e].sharpness > 0.0F) {
                    sharp.push_back(e);
                }
                boundary = boundary || edges[e].face_count != 2;
            }
            if (boundary
                && (rules.boundary == BoundaryRule::Pinned
                    || (rules.boundary == BoundaryRule::PinnedCorners && vertex_faces[v].size() == 1))) {
                held = k_pinned;
            }

            if (bilinear || held >= 1.0F || vertex_edges[v].empty()) {
                composer.append(weights, stay, next);
                continue;
            }

            const auto other = [&](uint32_t e) { return edges[e].a == self ? edges[e].b : edges[e].a; };
            const auto n = static_cast<float>(vertex_edges[v].size());

            Terms terms;
            if (loop) {
                const float turn = 0.375F + 0.25F * std::cos(2.0F * std::numbers::pi_v<float> / n);
                const float beta = (0.625F - turn * turn) / n;
                terms.emplace_back(self, 1.0F - n * beta);
                for (const uint32_t e : vertex_edges[v]) {
                    terms.emplace_back(other(e), beta);
                }
            } else {
                terms.emplace_back(self, (n - 3.0F) / n);
                for (const uint32_t f : vertex_faces[v]) {
                    face_terms(terms, f, 1.0F / (n * static_cast<float>(vertex_faces[v].size())));
                }
                for (const uint32_t e : vertex_edges[v]) {
                    terms.emplace_back(self, 1.0F / (n * n));
                    terms.emplace_back(other(e), 1.0F / (n * n));
                }
            }

            if (sharp.size() >= 2) {
                float total = 0.0F;
                for (const uint32_t e : sharp) {
                    total += std::min(edges[e].sharpness, 1.0F);
                }
                const Terms creased = sharp.size() == 2
                    ? Terms { { self, 0.75F }, { other(sharp[0]), 0.125F }, { other(sharp[1]), 0.125F } }
                    : stay;
                terms = mixed(std::move(terms), creased, total / static_cast<float>(sharp.size()));
            }
            composer.append(weights, mixed(std::move(terms), stay, held), next);
        }

        for (const auto& edge : edges) {
            const Terms middle { { edge.a, 0.5F }, { edge.b, 0.5F } };
            if (bilinear || edge.sharpness >= 1.0F) {
                composer.append(weights, middle, next);
                continue;
            }
            Terms terms;
            if (loop) {
                terms = { { edge.a, 0.375F }, { edge.b, 0.375F } };
                for (const uint32_t f : edge.faces) {
                    for (uint32_t k = 0; k < 3; ++k) {
                        const uint32_t corner = level.faces.corners[offsets[f] + k];
                        if (corner != edge.a && corner != edge.b) {
                            terms.emplace_back(corner, 0.125F);
                        }
                    }
                }
            } else {
                terms = { { edge.a, 0.25F }, { edge.b, 0.25F } };
                face_terms(terms, edge.faces[0], 0.25F);
                face_terms(terms, edge.faces[1], 0.25F);
            }
            composer.append(weights, mixed(std::move(terms), middle, edge.sharpness), next);
        }

        if (!loop) {
            for (size_t f = 0; f < face_count; ++f) {
                Terms terms;
                face_terms(terms, static_cast<uint32_t>(f), 1.0F);
                composer.append(weights, terms, next);
            }
        }

        const auto edge_point = [&](uint32_t e) { return static_cast<uint32_t>(vertices + e); };

        Level finer;
        finer.vertex_count = next.size();
        const auto add_face = [&](size_t parent, std::initializer_list<uint32_t> corners) {
            finer.faces.sizes.push_back(static_cast<uint32_t>(corners.size()));
            finer.faces.corners.insert(finer.faces.corners.end(), corners);
            finer.parents.push_back(level.parents[parent]);
            finer.holes.push_back(level.holes[parent]);
        };

        for (size_t f = 0; f < face_count; ++f) {
            const uint32_t size = level.faces.sizes[f];
            const uint32_t at = offsets[f];
            if (loop) {
                const std::array<uint32_t, 3> v { level.faces.corners[at], level.faces.corners[at + 1],
                    level.faces.corners[at + 2] };
                const std::array<uint32_t, 3> e { edge_point(corner_edge[at]), edge_point(corner_edge[at + 1]),
                    edge_point(corner_edge[at + 2]) };
                add_face(f, { v[0], e[0], e[2] });
                add_face(f, { v[1], e[1], e[0] });
                add_face(f, { v[2], e[2], e[1] });
                add_face(f, { e[0], e[1], e[2] });
                continue;
            }
            const auto centre = static_cast<uint32_t>(vertices + edges.size() + f);
            for (uint32_t k = 0; k < size; ++k) {
                add_face(f, { level.faces.corners[at + k], edge_point(corner_edge[at + k]), centre,
                                edge_point(corner_edge[at + (k + size - 1) % size]) });
            }
        }

        for (size_t e = 0; e < edges.size(); ++e) {
            const auto held = level.creases.find(edge_key(edges[e].a, edges[e].b));
            if (held != level.creases.end() && held->second > 1.0F) {
                const uint32_t middle = edge_point(static_cast<uint32_t>(e));
                finer.creases.emplace(edge_key(edges[e].a, middle), held->second - 1.0F);
                finer.creases.emplace(edge_key(middle, edges[e].b), held->second - 1.0F);
            }
        }
        finer.corners.assign(finer.vertex_count, 0.0F);
        for (size_t v = 0; v < vertices; ++v) {
            finer.corners[v] = std::max(level.corners[v] - 1.0F, 0.0F);
        }

        level = std::move(finer);
        weights = std::move(next);
    }

}

std::optional<Subdivision> subdivide_faces(
    const Kakshya::FaceList& faces,
    size_t vertex_count,
    const SubdivisionRules& rules,
    uint32_t levels)
{
    if (levels == 0 || faces.sizes.empty()) {
        return std::nullopt;
    }
    size_t corners = 0;
    for (const uint32_t size : faces.sizes) {
        if (size < 3 || (rules.scheme == SubdivisionScheme::Loop && size != 3)) {
            return std::nullopt;
        }
        corners += size;
    }
    if (corners != faces.corners.size()
        || std::ranges::any_of(faces.corners, [vertex_count](uint32_t v) { return v >= vertex_count; })) {
        return std::nullopt;
    }

    Level level { .faces = faces, .parents = {}, .holes = {}, .creases = {}, .corners = {}, .vertex_count = vertex_count };
    level.parents.resize(faces.sizes.size());
    std::iota(level.parents.begin(), level.parents.end(), 0U);
    level.holes.assign(faces.sizes.size(), 0);
    for (const uint32_t face : rules.holes) {
        if (face < level.holes.size()) {
            level.holes[face] = 1;
        }
    }
    for (const auto& crease : rules.creases) {
        if (crease.first < vertex_count && crease.second < vertex_count && crease.sharpness > 0.0F) {
            level.creases.insert_or_assign(edge_key(crease.first, crease.second), crease.sharpness);
        }
    }
    level.corners.assign(vertex_count, 0.0F);
    for (const auto& corner : rules.corners) {
        if (corner.vertex < vertex_count) {
            level.corners[corner.vertex] = corner.sharpness;
        }
    }

    VertexWeights weights;
    weights.offsets.resize(vertex_count + 1);
    std::iota(weights.offsets.begin(), weights.offsets.end(), 0U);
    weights.sources.resize(vertex_count);
    std::iota(weights.sources.begin(), weights.sources.end(), 0U);
    weights.weights.assign(vertex_count, 1.0F);

    Composer composer(vertex_count);
    for (uint32_t i = 0; i < levels; ++i) {
        refine(level, weights, composer, rules);
    }

    Subdivision out;
    out.vertices = std::move(weights);
    size_t at = 0;
    for (size_t f = 0; f < level.faces.sizes.size(); ++f) {
        const uint32_t size = level.faces.sizes[f];
        if (!level.holes[f]) {
            out.faces.sizes.push_back(size);
            out.faces.corners.insert(out.faces.corners.end(),
                level.faces.corners.begin() + static_cast<std::ptrdiff_t>(at),
                level.faces.corners.begin() + static_cast<std::ptrdiff_t>(at + size));
            out.parents.push_back(level.parents[f]);
        }
        at += size;
    }
    return out;
}

} // namespace MayaFlux::Kinesis
