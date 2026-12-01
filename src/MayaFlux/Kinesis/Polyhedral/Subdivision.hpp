#pragma once

#include "MayaFlux/Kakshya/NDData/FaceList.hpp"

namespace MayaFlux::Kinesis {

/** @brief How a face is split and where its new vertices lie. */
enum class SubdivisionScheme : uint8_t {
    CatmullClark, ///< Any polygons become quads, approaching a smooth surface.
    Loop, ///< Triangles become triangles, approaching a smooth surface.
    Bilinear ///< Any polygons become quads on the surface they already have.
};

/** @brief What holds the vertices on a surface's open edges. An edge with one face is always sharp. */
enum class BoundaryRule : uint8_t {
    Curved, ///< A boundary becomes a smooth curve.
    PinnedCorners, ///< A smooth curve that passes through every vertex with a single face.
    Pinned ///< Every boundary vertex stays where it is.
};

/** @brief An edge kept sharp. One level takes one from the sharpness; below one it is partly smooth. */
struct EdgeSharpness {
    uint32_t first {};
    uint32_t second {};
    float sharpness {};
};

/** @brief A vertex kept in place, as EdgeSharpness keeps an edge. */
struct VertexSharpness {
    uint32_t vertex {};
    float sharpness {};
};

struct SubdivisionRules {
    SubdivisionScheme scheme { SubdivisionScheme::CatmullClark };
    BoundaryRule boundary { BoundaryRule::PinnedCorners };
    std::vector<EdgeSharpness> creases;
    std::vector<VertexSharpness> corners;
    std::vector<uint32_t> holes; ///< Faces that shape the surface and are left out of the result.
};

/**
 * @struct VertexWeights
 * @brief Each of a set of vertices as a weighted sum of source vertices.
 *
 * Vertex v sums sources[i] by weights[i] for i from offsets[v] up to offsets[v + 1].
 */
struct VertexWeights {
    std::vector<uint32_t> offsets { 0 };
    std::vector<uint32_t> sources;
    std::vector<float> weights;

    [[nodiscard]] size_t size() const noexcept { return offsets.size() - 1; }

    /** @brief The sum for one vertex over @p values, indexed by source. */
    template <typename T>
    [[nodiscard]] T blend(std::span<const T> values, size_t vertex) const
    {
        T sum {};
        for (uint32_t i = offsets[vertex]; i < offsets[vertex + 1]; ++i) {
            sum += values[sources[i]] * weights[i];
        }
        return sum;
    }
};

/** @brief A refined surface: its faces, its vertices over the coarse ones, and where each face came from. */
struct Subdivision {
    Kakshya::FaceList faces;
    VertexWeights vertices;
    std::vector<uint32_t> parents; ///< For each face, the coarse face it is part of.
};

/**
 * @brief Split every face of a surface a number of times.
 * @param faces The coarse polygons.
 * @param vertex_count Vertices the corners index.
 * @param rules The scheme and what stays sharp.
 * @param levels Times to split, at least one. Each multiplies the faces by about four.
 * @return nullopt for no levels, a corner out of range, a face of fewer than three corners, or
 *         a face that is not a triangle under Loop.
 *
 * Every level applies the scheme's rules to the level before it; no vertex is moved on to the
 * limit surface. An edge with other than two faces is treated as a boundary.
 */
[[nodiscard]] MAYAFLUX_API std::optional<Subdivision> subdivide_faces(
    const Kakshya::FaceList& faces,
    size_t vertex_count,
    const SubdivisionRules& rules,
    uint32_t levels);

} // namespace MayaFlux::Kinesis
