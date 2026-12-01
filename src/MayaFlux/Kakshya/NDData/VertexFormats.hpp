#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "VertexLayout.hpp"

namespace MayaFlux::Kakshya {

/**
 * @struct Vertex
 * @brief Type-neutral vertex carrying the universal 72-byte attribute layout.
 *
 * The common substrate for geometry construction and spatial sampling before
 * a concrete vertex type is chosen. Shares the exact byte layout of
 * PointVertex, LineVertex, and MeshVertex so a Vertex byte buffer is a drop-in
 * for any of them: position, color, scalar, uv, normal, tangent at identical
 * offsets. Callers project into the concrete type via to_point_vertex(),
 * to_line_vertex(), to_mesh_vertex() when the field semantics (size vs
 * thickness vs weight) matter, but the raw bytes are already pipeline-ready.
 *
 * scalar maps to size (PointVertex), thickness (LineVertex), or weight
 * (MeshVertex) at offset 28. uv defaults to zero and is overridden by UV
 * generation (UVFieldProcessor, FieldOperator UV fields). normal and tangent
 * default to the canonical Z-up / X-right frame; tangent.w is the bitangent handedness sign (+1 or -1).
 *
 * group says which group of the geometry a vertex belongs to, zero where nothing is grouped.
 * It means only that: what a group stands for, such as a cluster, a curve, a part, a material
 * or a texture, is in a table its consumer keeps.
 *
 * Layout (72 bytes):
 *   offset  0  position  vec3   (12)
 *   offset 12  color     vec4   (16)
 *   offset 28  scalar    float   (4)
 *   offset 32  uv        vec2    (8)
 *   offset 40  normal    vec3   (12)
 *   offset 52  tangent   vec4   (16)
 *   offset 68  group     uint    (4)
 */
struct Vertex {
    glm::vec3 position;
    glm::vec4 color { 1.0F };
    float scalar { 1.0F }; ///< Normalised scalar; maps to size / thickness / weight at offset 28
    glm::vec2 uv { 0.0F }; ///< Texture coordinates; zero unless set by UV generation
    glm::vec3 normal { 0.0F, 0.0F, 1.0F };
    glm::vec4 tangent { 1.0F, 0.0F, 0.0F, 1.0F };
    uint32_t group {}; ///< Which group of the geometry the vertex belongs to
};

MF_DESCRIBE(Vertex)

static_assert(sizeof(Vertex) == 72,
    "Vertex layout changed — must match VertexLayout::for_raw() stride and the other 72-byte vertex types");

static_assert(offsetof(Vertex, position) == 0, "position must be at offset 0");
static_assert(offsetof(Vertex, color) == 12, "color must be at offset 12");
static_assert(offsetof(Vertex, scalar) == 28, "scalar must be at offset 28");
static_assert(offsetof(Vertex, uv) == 32, "uv must be at offset 32");
static_assert(offsetof(Vertex, normal) == 40, "normal must be at offset 40");
static_assert(offsetof(Vertex, tangent) == 52, "tangent must be at offset 52");
static_assert(offsetof(Vertex, group) == 68, "group must be at offset 68");

/**
 * @struct PointVertex
 * @brief Vertex type for point primitives (POINT_LIST topology)
 *
 * Layout (72 bytes):
 *   offset  0 — position  vec3  (12)
 *   offset 12 — color     vec4  (16)
 *   offset 28 — size      float  (4)
 *   offset 32 — uv        vec2   (8)
 *   offset 40 — normal    vec3  (12)
 *   offset 52 — tangent   vec4  (16)
 *   offset 68 — group     uint   (4)
 */
struct PointVertex {
    glm::vec3 position;
    glm::vec4 color = glm::vec4(1.0F);
    float size = 10.0F;
    glm::vec2 uv = glm::vec2(0.0F);
    glm::vec3 normal = glm::vec3(0.0F, 0.0F, 1.0F);
    glm::vec4 tangent = glm::vec4(1.0F, 0.0F, 0.0F, 1.0F);
    uint32_t group = 0;
};

/**
 * @struct LineVertex
 * @brief Vertex type for line primitives (LINE_LIST / LINE_STRIP topology)
 *
 * Layout (72 bytes):
 *   offset  0 — position  vec3  (12)
 *   offset 12 — color     vec4  (16)
 *   offset 28 — thickness float  (4)
 *   offset 32 — uv        vec2   (8)
 *   offset 40 — normal    vec3  (12)
 *   offset 52 — tangent   vec4  (16)
 *   offset 68 — group     uint   (4)
 */
struct LineVertex {
    glm::vec3 position;
    glm::vec4 color = glm::vec4(1.0F);
    float thickness = 2.0F;
    glm::vec2 uv = glm::vec2(0.0F);
    glm::vec3 normal = glm::vec3(0.0F, 0.0F, 1.0F);
    glm::vec4 tangent = glm::vec4(1.0F, 0.0F, 0.0F, 1.0F);
    uint32_t group = 0;
};

/**
 * @struct MeshVertex
 * @brief Vertex type for indexed triangle mesh primitives (TRIANGLE_LIST topology)
 *
 * Shares the universal 72-byte layout with PointVertex and LineVertex.
 * The scalar field at offset 28 is interpreted as a per-vertex weight
 * (displacement magnitude, blend factor, or any user-defined scalar).
 * FieldOperator works identically on MeshVertex data: same stride,
 * same offsets, same raw byte buffer approach.
 *
 * Layout (72 bytes):
 *   offset  0  position  vec3  (12)
 *   offset 12  color     vec4  (16)
 *   offset 28  weight    float  (4)
 *   offset 32  uv        vec2   (8)
 *   offset 40  normal    vec3  (12)
 *   offset 52  tangent   vec4  (16)
 *   offset 68  group     uint   (4)
 *
 * Intended for use with an external index buffer (uint32_t).
 * GeometryWriterNode::set_vertices<MeshVertex>() populates vertex data.
 * Index data is stored separately (see GeometryBuffer index support).
 */
struct MeshVertex {
    glm::vec3 position;
    glm::vec4 color = glm::vec4(1.0F);
    float weight = 0.0F;
    glm::vec2 uv = glm::vec2(0.0F);
    glm::vec3 normal = glm::vec3(0.0F, 0.0F, 1.0F);
    glm::vec4 tangent = glm::vec4(1.0F, 0.0F, 0.0F, 1.0F);
    uint32_t group = 0;
};

static_assert(sizeof(PointVertex) == 72,
    "PointVertex layout changed — update VertexLayout::for_points(), VertexAccess write helpers, and shaders");
static_assert(sizeof(LineVertex) == 72,
    "LineVertex layout changed — update VertexLayout::for_lines(), VertexAccess write helpers, and shaders");
static_assert(sizeof(MeshVertex) == 72,
    "MeshVertex layout changed — must match PointVertex/LineVertex stride for FieldOperator compatibility");

static_assert(offsetof(MeshVertex, position) == 0, "position must be at offset 0");
static_assert(offsetof(MeshVertex, color) == 12, "color must be at offset 12");
static_assert(offsetof(MeshVertex, weight) == 28, "weight must be at offset 28");
static_assert(offsetof(MeshVertex, uv) == 32, "uv must be at offset 32");
static_assert(offsetof(MeshVertex, normal) == 40, "normal must be at offset 40");
static_assert(offsetof(MeshVertex, tangent) == 52, "tangent must be at offset 52");
static_assert(offsetof(MeshVertex, group) == 68, "group must be at offset 68");
static_assert(offsetof(PointVertex, group) == 68, "group must be at offset 68");
static_assert(offsetof(LineVertex, group) == 68, "group must be at offset 68");

/**
 * @struct TextureQuadVertex
 * @brief Vertex layout for textured quad geometry (position + UV).
 *
 * Matches the vertex input expected by texture.vert.spv:
 * location 0 → vec3 position, location 1 → vec2 texcoord.
 */
struct TextureQuadVertex {
    glm::vec3 position;
    glm::vec2 texcoord;
};

/**
 * @concept CanonicalVertex
 * @brief One of the four vertex structs that share the 72 byte record layout: Vertex,
 *        PointVertex, LineVertex and MeshVertex.
 *
 * Their bytes are interchangeable, so a contiguous range of any of them can be read as
 * interleaved records with VertexLayout::for_raw().
 */
template <typename V>
concept CanonicalVertex = std::same_as<V, Vertex> || std::same_as<V, PointVertex>
    || std::same_as<V, LineVertex> || std::same_as<V, MeshVertex>;

/**
 * @brief Deduce a VertexLayout from a vertex struct type.
 */
template <typename T>
VertexLayout vertex_layout_for()
{
    if constexpr (std::is_same_v<T, PointVertex>) {
        return VertexLayout::for_points();
    } else if constexpr (std::is_same_v<T, LineVertex>) {
        return VertexLayout::for_lines();
    } else if constexpr (std::is_same_v<T, MeshVertex>) {
        return VertexLayout::for_meshes();
    } else if constexpr (std::is_same_v<T, Vertex>) {
        return VertexLayout::for_raw();
    } else {
        static_assert(!std::is_same_v<T, T>,
            "vertex_layout_for: unrecognised vertex type");
    }
}

//-----------------------------------------------------------------------------
// Vertex projection — convert raw Vertex to concrete vertex types.
// These are the ONLY places that touch PointVertex / LineVertex fields.
// Adding a new vertex type means adding one function here, nothing else.
//-----------------------------------------------------------------------------

/**
 * @brief Project raw Vertex to PointVertex.
 * @param s          Source vertex
 * @param size_range Min/max point size; scalar linearly interpolates within it
 * @return PointVertex with all fields populated from vertex
 */
[[nodiscard]] inline PointVertex to_point_vertex(
    const Vertex& s,
    glm::vec2 size_range = { 8.0F, 12.0F }) noexcept
{
    return {
        .position = s.position,
        .color = s.color,
        .size = glm::mix(size_range.x, size_range.y, s.scalar),
        .uv = glm::vec2(0.0F),
        .normal = s.normal,
        .tangent = s.tangent,
        .group = s.group,
    };
}

/**
 * @brief Project raw Vertex to LineVertex.
 * @param s               Source vertex
 * @param thickness_range Min/max line thickness; scalar linearly interpolates within it
 * @return LineVertex with all fields populated from vertex
 */
[[nodiscard]] inline LineVertex to_line_vertex(
    const Vertex& s,
    glm::vec2 thickness_range = { 1.0F, 2.0F }) noexcept
{
    return {
        .position = s.position,
        .color = s.color,
        .thickness = glm::mix(thickness_range.x, thickness_range.y, s.scalar),
        .uv = glm::vec2(0.0F),
        .normal = s.normal,
        .tangent = s.tangent,
        .group = s.group,
    };
}

/**
 * @brief Project raw Vertex to MeshVertex.
 * @param s Source vertex
 * @return MeshVertex with all fields populated from vertex
 *
 * MeshVertex doesn't have a size/thickness field, so scalar is passed through
 * as weight for potential use in shader-based deformation or other effects.
 */
[[nodiscard]] inline MeshVertex to_mesh_vertex(
    const Vertex& s,
    glm::vec2 weight_range = { 0.0F, 1.0F }) noexcept
{
    return {
        .position = s.position,
        .color = s.color,
        .weight = glm::mix(weight_range.x, weight_range.y, s.scalar),
        .uv = glm::vec2(0.0F),
        .normal = s.normal,
        .tangent = s.tangent,
        .group = s.group,
    };
}

/**
 * @brief Batch-project raw Vertex vector to PointVertex.
 * @param vertices    Source vertices
 * @param size_range Size range passed to to_point_vertex
 * @return PointVertex vector of equal length
 */
[[nodiscard]] MAYAFLUX_API std::vector<PointVertex> to_point_vertices(
    std::span<const Vertex> vertices,
    glm::vec2 size_range = { 8.0F, 12.0F });

/**
 * @brief Batch-project raw Vertex vector to LineVertex.
 * @param vertices         Source vertices
 * @param thickness_range Thickness range passed to to_line_vertex
 * @return LineVertex vector of equal length
 */
[[nodiscard]] MAYAFLUX_API std::vector<LineVertex> to_line_vertices(
    std::span<const Vertex> vertices,
    glm::vec2 thickness_range = { 1.0F, 2.0F });

/**
 * @brief Batch-project raw Vertex vector to MeshVertex.
 * @param vertices Source vertices
 * @param weight_range Weight range passed to to_mesh_vertex (for potential shader use)
 * @return MeshVertex vector of equal length
 */
[[nodiscard]] MAYAFLUX_API std::vector<MeshVertex> to_mesh_vertices(
    std::span<const Vertex> vertices,
    glm::vec2 weight_range = { 0.0F, 1.0F });

} // namespace MayaFlux::Kakshya
#include "VertexFormats.describe.hpp"
