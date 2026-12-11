#pragma once

#include "SpatialData.hpp"
#include "VertexAccess.hpp"

namespace MayaFlux::Kakshya {

/**
 * @brief Whole 72-byte vertex records of one spatial frame, ready to upload.
 *
 * The records start as the frame's own vertices. Each column then comes from the
 * first of: the attribute of its name, where one fits the frame; the vertex, where
 * the frame's layout lists the column; @p config. Attributes are matched by the
 * names the spatial capture writes: "color" (vec3 or vec4), "scalar" (float), "uv"
 * (vec2), "normal" (vec3), "tangent" (vec3 or vec4) and "group" (uint32). Without a
 * usable "scalar", "width" (float) fills it, see spatial_widths_are_extents(). A
 * Constant attribute gives every vertex its value, a Uniform one gives every vertex
 * of a curve its curve's value, and a Varying one is read per vertex. An attribute
 * under another name, of another type, or whose size does not match its scope is
 * not a column of the vertex and is left out.
 *
 * Curve frames use the line vertex defaults and layout, point frames the point ones.
 *
 * @param frame  Frame to read.
 * @param config Values for every column the frame does not carry.
 * @return The records and their layout, or nullopt for a frame with no vertices.
 */
[[nodiscard]] MAYAFLUX_API std::optional<VertexAccess> as_spatial_vertex_access(
    const SpatialData& frame,
    const VertexAccessConfig& config = {});

/**
 * @brief Write each attribute that fits the frame into its vertex column and list
 *        the column in the frame's layout.
 *
 * The names and types are those of as_spatial_vertex_access(). The attributes stay.
 */
MAYAFLUX_API void fill_spatial_columns(SpatialData& frame);

/**
 * @brief The frame's attributes, followed by one Varying attribute for each listed
 *        column that no attribute names.
 *
 * What a writer needs so that a column held only by the vertices is not lost.
 */
[[nodiscard]] MAYAFLUX_API std::vector<SpatialAttribute> spatial_attributes(const SpatialData& frame);

/**
 * @brief A vertex with each of the layout's float columns replaced by the weighted
 *        sum of the sources' values.
 *
 * Position and group, and every column the layout does not list, are left as
 * @p into has them.
 *
 * @param layout  Columns to blend.
 * @param into    Vertex the result starts from.
 * @param sources Vertices and their weights.
 */
[[nodiscard]] MAYAFLUX_API Vertex blend_spatial_columns(
    const VertexLayout& layout,
    Vertex into,
    std::span<const std::pair<const Vertex*, float>> sources);

/**
 * @brief Whether a frame's vertex scalars are widths, each the full size of a point
 *        or curve in the positions' own units.
 *
 * True where they come from a "width" attribute or a listed "width" column. False
 * where the frame has a usable "scalar", which as_spatial_vertex_access() takes first.
 */
[[nodiscard]] MAYAFLUX_API bool spatial_widths_are_extents(const SpatialData& frame);

/**
 * @brief The cluster id of every vertex of a spatial frame.
 *
 * Read from the attribute named "cluster" (uint32, any scope), the one the spatial
 * capture writes from a buffer's cluster ids. A frame without a usable one gives
 * every vertex cluster 0.
 *
 * @return One id per position.
 */
[[nodiscard]] MAYAFLUX_API std::vector<uint32_t> spatial_cluster_ids(const SpatialData& frame);

} // namespace MayaFlux::Kakshya
