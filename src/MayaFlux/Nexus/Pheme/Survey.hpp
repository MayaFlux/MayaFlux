#pragma once

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Nexus/Quantity.hpp"

namespace MayaFlux::Buffers {
class VKBuffer;
}

namespace MayaFlux::Nexus {

/**
 * @brief Anchor of a buffer's geometry in its own stored coordinates.
 *
 * The position of the vertex at @p index, else the surface centroid, else the
 * vertex mean for a mesh without faces. A point or path buffer reports the mean of
 * its vertices; an InstanceNetworkBuffer, with no index, the centre of its bounds. A
 * MeshNetworkBuffer is read through its slots' transforms.
 *
 * With @p slot, one slot of a MeshNetworkBuffer or InstanceNetworkBuffer is read
 * in the slot's own coordinates, and @p index counts that slot's vertices;
 * read_placement with the same slot takes the result to where it is drawn.
 * Blocks for a ComputeMeshBuffer and for a buffer a field processor drives.
 *
 * @param buf   Buffer to read.
 * @param index Vertex to anchor at, if any.
 * @param slot  Slot of a mesh or instance network, if not all of it. Ignored for
 *              other buffers.
 * @return The anchor, or nullopt when no geometry can be read from the buffer,
 *         as for a slot out of range or a joint slot.
 */
MAYAFLUX_API std::optional<glm::vec3> read_anchor(
    const std::shared_ptr<Buffers::VKBuffer>& buf,
    const std::optional<uint32_t>& index,
    const std::optional<uint32_t>& slot = std::nullopt);

/**
 * @brief The anchor of a buffer or one slot of it, as it stands at each call.
 *
 * A skinned or morphed slot of a mesh or instance network, and a MeshBuffer with a
 * skin or morph targets of its own, answers the mean of its vertices under the
 * palette and morph weights it is drawn with, summed once from the rest vertices so
 * that a call costs the joints and targets and never reads the device. Before a
 * palette exists the vertices answer as bound. Anything else answers read_anchor, read at the first call that can read it.
 * What the device moves is then copied in the background, and each call answers from the
 * last copy that has arrived. What the CPU holds is read again at each call, in place, so
 * call from the thread that changes it. A mesh network with no slot named is held from the
 * first reading on, and so is the rest shape under a skin.
 * A skin that blends as dual quaternions is estimated as if its matrices were summed.
 *
 * @param buf  Buffer to follow. Not retained.
 * @param slot Slot of a mesh or instance network, if not all of it.
 * @param index Vertex to follow in place of the mean, counted as read_anchor counts it.
 * @return A callable answering the anchor in the coordinates read_anchor uses, or
 *         nullopt while nothing can be read.
 */
MAYAFLUX_API std::function<std::optional<glm::vec3>()> track_anchor(
    const std::shared_ptr<Buffers::VKBuffer>& buf,
    const std::optional<uint32_t>& slot = std::nullopt,
    const std::optional<uint32_t>& index = std::nullopt);

/**
 * @brief Bounds of a buffer's geometry in its own stored coordinates.
 *
 * A VolumeGridBuffer reports its lattice bounds. A NetworkGeometryBuffer reports
 * its vertices, or those of one collection. The primary operator only knows the
 * authored positions and the CPU updates it dispatched, so once the chain holds a
 * GpuFieldOperator the bytes are downloaded from the device instead, as the spatial
 * export does; before the device buffer exists the operator's bytes are used. A
 * GeometryBuffer on a node other than a MeshWriterNode, a point or path node for
 * example, reports the node's own vertices, downloaded from the device when a
 * VertexFieldProcessor is on the buffer. An InstanceNetworkBuffer reports the union
 * of its drawn geometry, the first slot's node, through each slot's transform as the CPU holds it; the eight
 * corners are placed, so a rotated slot is bounded loosely, and a transform a GPU
 * kernel drives is not seen. A MeshNetworkBuffer is read through its slots' transforms.
 * Other mesh buffers are read as read_anchor reads them.
 *
 * For a MeshNetworkBuffer or InstanceNetworkBuffer, @p collection is a slot, bounded
 * in the slot's own coordinates; a skinned instance covers its joints as well. An
 * instance with a weight for every morph target of the template is bounded with
 * those targets applied, at the cost of a pass over the template's vertices.
 * A linearly skinned or morphed mesh, or slot of a mesh network, is bounded where its
 * palette and weights put its vertices, without the device.
 * Blocks for a ComputeMeshBuffer and for a buffer a field processor drives. A FRAME_ACCURATE
 * metro runs on the graphics thread, so there use a BoundsReader.
 *
 * @param buf        Buffer to read.
 * @param collection Collection of a NetworkGeometryBuffer or RecordedGeometryBuffer,
 *                   or slot of a mesh or instance network, to bound, if not all of
 *                   it. Ignored for other buffers.
 * @return The bounds, or nullopt when no geometry can be read from the buffer.
 */
MAYAFLUX_API std::optional<Kinesis::AABB3D> read_bounds(
    const std::shared_ptr<Buffers::VKBuffer>& buf,
    const std::optional<uint32_t>& collection = std::nullopt);

/**
 * @brief Where a slot of a mesh or instance network sits inside its buffer.
 *
 * As the CPU holds it: a mesh network's as last propagated. Identity for another
 * buffer, no slot or one out of range.
 *
 * @param buf  Buffer to read.
 * @param slot Slot of a mesh or instance network, if any.
 */
MAYAFLUX_API glm::mat4 read_slot_placement(
    const std::shared_ptr<Buffers::VKBuffer>& buf,
    const std::optional<uint32_t>& slot);

/**
 * @brief Where a buffer is drawn: the geometry transform of its primary render processor.
 *
 * The transform source if it has one, else the static transform, else identity.
 * Takes stored coordinates to drawn coordinates. With @p slot, a slot of a mesh
 * or instance network, that slot's transform is applied inside it, as the CPU
 * holds it: a mesh network's as last propagated.
 *
 * @param buf  Buffer to read.
 * @param slot Slot of a mesh or instance network, if any. Ignored for other
 *             buffers and when out of range.
 */
MAYAFLUX_API glm::mat4 read_placement(
    const std::shared_ptr<Buffers::VKBuffer>& buf,
    const std::optional<uint32_t>& slot = std::nullopt);

/** @brief A read that may take a copy from the device and several calls to answer. */
struct DeferredRead;

/**
 * @class BoundsReader
 * @brief Reads a buffer's bounds again, when asked or when they are too old, and never waits for the device.
 *
 * What the CPU holds is read on the spot. What only the device holds is copied in the
 * background, and poll() answers once the copy has arrived. Readers of one buffer on one
 * thread share their copies.
 */
class MAYAFLUX_API BoundsReader {
public:
    /**
     * @param buf        Buffer to read.
     * @param collection As read_bounds takes it.
     */
    explicit BoundsReader(std::shared_ptr<Buffers::VKBuffer> buf, std::optional<uint32_t> collection = std::nullopt);

    /**
     * @brief Ask for the bounds as they are after this call. Safe from any thread.
     * @return The bounds when the CPU holds them, else nothing: a later poll() answers.
     */
    std::optional<Kinesis::AABB3D> request();

    /**
     * @brief The answer to the last request, or to a reading that is due. Call from one thread.
     *
     * Requests made while a reading is under way are answered together by the one after it.
     *
     * @param max_age Seconds after which the last reading is due again, or none.
     * @param time    Seconds now, on any one clock.
     * @return New bounds, once, or nothing.
     */
    std::optional<Kinesis::AABB3D> poll(std::optional<double> max_age, double time);

private:
    std::shared_ptr<Buffers::VKBuffer> m_buf;
    std::optional<uint32_t> m_collection;
    std::shared_ptr<DeferredRead> m_read;
    Quantity m_asked;
    std::vector<double> m_due; ///< A refractory_gate array.
};

} // namespace MayaFlux::Nexus
