#pragma once

#include "MayaFlux/Kinesis/Polyhedral/Normals.hpp"
#include "MayaFlux/Kinesis/Polyhedral/Subdivision.hpp"
#include "MeshAssemblyContainer.hpp"

namespace MayaFlux::Kakshya {

class MeshRefinement;

/**
 * @enum MeshAssemblyRowKind
 * @brief What a placement row shows.
 */
enum class MeshAssemblyRowKind : uint8_t {
    Joint, ///< Nothing: the row only carries a placement for its children.
    Mesh, ///< A mesh.
    Points, ///< A set of points.
    Curves, ///< Curves, as lines.
    Camera, ///< A camera's lens: nothing to draw, a view to look through.
    Light ///< A light source: nothing to draw, and no part is made for it.
};

/** @brief What the row shows, Joint for a row with no source or a source out of range. */
[[nodiscard]] MAYAFLUX_API MeshAssemblyRowKind row_kind(const MeshAssemblyContainer& assembly, size_t row);

/**
 * @brief Turn the vertex groups of a source's mesh from face sets into materials, as the layered shaders read them.
 * @param assembly The assembly that holds the source.
 * @param source The source the mesh is a frame or the first shot of.
 * @param mesh A copy of it, whose vertex groups count the source's face sets from one, zero in none.
 * @return Whether the source has face sets. Each grouped vertex's group becomes its set's
 *         material plus one, and zero, drawing with the row's own material, where the set
 *         names none.
 *
 * Call once on each copy.
 */
MAYAFLUX_API bool groups_to_materials(const MeshAssemblyContainer& assembly, size_t source, MeshData& mesh);

/**
 * @brief What a shot of a source's mesh goes through before it is drawn: its face set groups
 *        turned into materials, then its refinement.
 * @param assembly The assembly that holds the source. Nothing of it is referred to afterwards.
 * @param source The source.
 * @param refinement The source's refinement, or null.
 * @return Empty where a shot is drawn as it is. A shot the refinement does not fit keeps its
 *         coarse mesh.
 */
[[nodiscard]] MAYAFLUX_API std::function<MeshData(const MeshData&)> drawn_mesh(
    const MeshAssemblyContainer& assembly, size_t source, std::shared_ptr<const MeshRefinement> refinement);

/**
 * @class MeshRefinement
 * @brief A coarse mesh split into a finer one, made once and applied to every shape it takes.
 */
class MAYAFLUX_API MeshRefinement {
public:
    /** @brief What a refinement is made of, which is all it takes to make one again. */
    struct Tables {
        Kinesis::VertexWeights shape; ///< Positions, over coarse vertices.
        Kinesis::VertexWeights surface; ///< Colours and coordinates, over coarse vertices.
        Kinesis::CornerPairs pairs;
        FaceList faces;
        std::vector<uint32_t> face_vertex; ///< For each finer vertex, a coarse vertex of its face.
        std::vector<uint32_t> coarse_triangles;
        uint32_t coarse_count {};
        bool smooth_normals {}; ///< Normals at rest are blended from the coarse ones.
        std::vector<float> heights; ///< How far each finer vertex is displaced, or empty.
        Kinesis::VertexWeights around; ///< With heights, the finer vertices that share each one's point.
    };

    /**
     * @brief The refinement of a source that is a subdivision surface or shows a displacement.
     * @param assembly The assembly that holds the source.
     * @param source The source.
     * @param levels Times to split each face.
     * @param material The material of the placing, which the faces in no face set show.
     * @return nullptr for no levels, a source that is neither, a subdivision surface that keeps
     *         no polygons, or rules its faces do not fit.
     *
     * A source that is no subdivision surface is split without changing its shape. Vertices at
     * one point are displaced by their mean height, so the surface stays closed across seams.
     */
    [[nodiscard]] static std::shared_ptr<const MeshRefinement> create(
        const MeshAssemblyContainer& assembly, size_t source, uint32_t levels,
        std::optional<uint64_t> material = std::nullopt);

    /** @brief A refinement from the tables of another, or nullptr where they do not fit each other. */
    [[nodiscard]] static std::shared_ptr<const MeshRefinement> restore(Tables tables);

    /**
     * @brief The finer mesh of one shape of the coarse one, before any displacement.
     * @param coarse The source's mesh, or a frame of it with the same vertices and faces.
     * @return Normals from normal_pairs() or blended from the coarse ones, tangents where there
     *         are texture coordinates, and the group of the face each vertex is part of; nullopt
     *         for a mesh of another vertex count.
     */
    [[nodiscard]] std::optional<MeshData> apply(const MeshData& coarse) const;

    /** @brief The further vertex sets of the coarse mesh, for the vertices of the finer one. */
    [[nodiscard]] MeshAssemblyVertexSets apply(const MeshAssemblyVertexSets& coarse) const;

    /** @brief Each finer vertex's position over the coarse vertices. */
    [[nodiscard]] const Kinesis::VertexWeights& shape() const noexcept { return m_tables.shape; }

    /**
     * @brief Each finer vertex's corners, over the finer vertices: what its normal is made from
     *        after the coarse mesh has been deformed or the finer one displaced.
     */
    [[nodiscard]] const Kinesis::CornerPairs& normal_pairs() const noexcept { return m_tables.pairs; }

    /** @brief Whether the finer vertices are to be displaced. */
    [[nodiscard]] bool displaced() const noexcept { return !m_tables.heights.empty(); }

    [[nodiscard]] const Tables& tables() const noexcept { return m_tables; }

    [[nodiscard]] size_t coarse_vertex_count() const noexcept { return m_tables.coarse_count; }
    [[nodiscard]] size_t vertex_count() const noexcept { return m_tables.shape.size(); }

private:
    MeshRefinement() = default;

    Tables m_tables;
};

/**
 * @brief The line strips that trace curves through their control points.
 * @param frame Curves, their control points the vertices' positions and their lengths in vertex_counts_per_curve.
 * @param form How the control points describe the curves.
 * @param segments Line segments for each span of a curve, at least one.
 * @return One strip for each curve. Velocities and per point attributes are carried along the
 *         curve, attributes given at span ends are read linearly between them, and ids are
 *         dropped. Linear curves, and a curve too short for one span, keep their points.
 *
 * Knotted curves are read as not rational.
 */
[[nodiscard]] MAYAFLUX_API SpatialData trace_curves(
    const SpatialData& frame, const MeshAssemblyCurveForm& form, uint32_t segments);

/**
 * @struct MeshAssemblyPartKey
 * @brief Which part a row belongs to, as a partition decides it.
 *
 * Rows of one kind with one key make one part. A part of meshes or points marked instanced is
 * drawn once and placed many times, so it is split further by source and material, and a part of
 * curves ignores the mark.
 */
struct MeshAssemblyPartKey {
    uint64_t key {};
    bool instanced {};

    auto operator<=>(const MeshAssemblyPartKey&) const = default;
};

/**
 * @struct MeshAssemblyPartContext
 * @brief What a partition may read about an assembly, worked out once for all rows.
 */
struct MeshAssemblyPartContext {
    const MeshAssemblyContainer& assembly;
    std::vector<MeshAssemblyGroup> groups; ///< assembly.groups().
    std::vector<std::optional<size_t>> group_of; ///< The group each row is in, if any, indexed by row.
};

/**
 * @brief Decides which part a row belongs to. Any callable will do; the parts of an
 *        assembly are whatever it says they are.
 */
using MeshAssemblyPartition = std::function<MeshAssemblyPartKey(const MeshAssemblyPartContext&, size_t row)>;

/**
 * @struct MeshAssemblyPart
 * @brief Rows of one kind that a partition put together, in row order.
 */
struct MeshAssemblyPart {
    MeshAssemblyRowKind kind {};
    MeshAssemblyPartKey key;
    std::vector<uint64_t> rows;
};

/**
 * @brief Sort the rows that show something into parts.
 * @param partition What decides a row's key. Empty keeps every row of a kind together.
 * @return The parts in the order their first rows appear. A joint or a light is in none.
 */
[[nodiscard]] MAYAFLUX_API std::vector<MeshAssemblyPart> partition_assembly(
    const MeshAssemblyContainer& assembly, const MeshAssemblyPartition& partition = {});

/** @brief Partitions that are ready to use. They are plain callables, and a partition of your own is as good. */
namespace Partitions {

    /** @brief All rows of a kind in one part. */
    [[nodiscard]] inline MeshAssemblyPartition together()
    {
        return [](const MeshAssemblyPartContext&, size_t) { return MeshAssemblyPartKey {}; };
    }

    /** @brief One part for each material, and one for the rows with none. */
    [[nodiscard]] inline MeshAssemblyPartition by_material()
    {
        return [](const MeshAssemblyPartContext& context, size_t row) {
            const auto placement = context.assembly.placement(row);
            return MeshAssemblyPartKey { .key = placement && placement->material ? *placement->material + 1 : 0 };
        };
    }

    /** @brief One part for each source, so every piece of geometry has its own target. */
    [[nodiscard]] inline MeshAssemblyPartition by_source()
    {
        return [](const MeshAssemblyPartContext& context, size_t row) {
            const auto placement = context.assembly.placement(row);
            return MeshAssemblyPartKey { .key = placement && placement->source ? *placement->source + 1 : 0 };
        };
    }

    /**
     * @brief Rows whose geometry has frames apart from rows whose geometry never changes.
     *
     * A target that takes new geometry uploads all of it, so keeping the one thing that animates
     * out of the static level means the level is never uploaded again.
     */
    [[nodiscard]] inline MeshAssemblyPartition by_geometry_change()
    {
        return [](const MeshAssemblyPartContext& context, size_t row) {
            const auto placement = context.assembly.placement(row);
            if (!placement || !placement->source) {
                return MeshAssemblyPartKey {};
            }
            const bool changes = context.assembly.mesh_frames(*placement->source)
                || context.assembly.spatial_frames(*placement->source);
            return MeshAssemblyPartKey { .key = changes ? 1U : 0U };
        };
    }

    /**
     * @brief Meshes and points shown in at least @p min_rows places go to an instanced part each.
     * @param min_rows Rows of one source and material at which they are instanced.
     */
    [[nodiscard]] inline MeshAssemblyPartition instanced(size_t min_rows = 2)
    {
        return [min_rows](const MeshAssemblyPartContext& context, size_t row) {
            const auto& group = context.group_of[row];
            if (!group || context.groups[*group].rows.size() < min_rows) {
                return MeshAssemblyPartKey {};
            }
            return MeshAssemblyPartKey { .key = *group + 1, .instanced = true };
        };
    }

} // namespace Partitions

} // namespace MayaFlux::Kakshya
