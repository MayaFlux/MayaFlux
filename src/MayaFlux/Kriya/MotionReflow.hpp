#pragma once

#include "MayaFlux/Kakshya/Semantic/MeshAssemblyMotionFrames.hpp"
#include "MayaFlux/Kinesis/Tendency/Tendency.hpp"
#include "MayaFlux/Kinesis/Viewport/Frustum.hpp"
#include "MayaFlux/Kriya/Reflow.hpp"
#include "MayaFlux/Transitive/Memory/OwnedCell.hpp"

namespace MayaFlux::Nodes::Network {
class MeshNetwork;
class InstanceNetwork;
enum class MeshPartPlacement : uint8_t;
}

namespace MayaFlux::Buffers {
class RecordedGeometryBuffer;
}



namespace MayaFlux::Kriya {

/** @brief A reflow of the local placements of an assembly's rows, such as a MeshAssemblyMotionFrames plays. */
using MotionReflow = Reflow<Kakshya::MeshAssemblyLocals>;

/** @brief Describes a MotionReflow. */
using MotionReflowBuilder = ReflowBuilder<Kakshya::MeshAssemblyLocals>;

/**
 * @brief Edits the local placements of a frame, one matrix per row, before the world is resolved from them.
 *
 * Changes the matrices in place. The edit is called every cycle with the reflow's context, so it may
 * read a field of space or time, a cell a Nexus influence writes, or another course.
 */
using PlacementEdit = std::function<void(std::span<glm::mat4> locals, const FrameContext& context)>;

/**
 * @brief An operation that applies an edit to the local placements of every frame and resolves the
 *        world placements again through the assembly's parents.
 *
 * This is the additive layer on a motion: the motion places the rows, the edit adds a wind, a ripple,
 * an attractor or a hand's reach on top, and every part, flat or chained, sees the one result, since a
 * moved joint moves its children. Over a MeshAssemblyRestFrames the edit alone places the assembly.
 * An empty edit or a null assembly returns a frame unchanged.
 */
[[nodiscard]] MAYAFLUX_API FrameOperation<Kakshya::MeshAssemblyLocals> placement_edit(
    const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly, PlacementEdit edit);

/**
 * @brief An operation that gives every row its own playhead, from where the row is placed.
 *
 * The offset field is sampled at each row's composed placement in the frame and answers clock
 * seconds. A row with a nonzero answer takes its local placement and morph weights from @p sampled
 * at Course::time_at of that offset, so the course's edge and time map apply to it, and the world
 * placements are resolved again. A wave of delay then crosses a segmented asset, or a region of the
 * field holds its rows behind the rest. Rows answering zero keep the frame's own.
 *
 * Needs the frame to come from one course: where several have been mixed it is returned unchanged,
 * so give it to the route or the single course it belongs to. Each distinct offset costs one sample
 * of the whole source per cycle.
 *
 * @param assembly Resolves the world placements.
 * @param sampled Source of the rows at other times, usually the one the course plays.
 * @param offset Clock seconds by position. Null or empty arguments return frames unchanged.
 */
[[nodiscard]] MAYAFLUX_API FrameOperation<Kakshya::MeshAssemblyLocals> placement_time_offset(
    const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly,
    const std::shared_ptr<const Kakshya::SampledFrames<Kakshya::MeshAssemblyLocals>>& sampled,
    Kinesis::SpatialField offset);

/**
 * @brief A sink that writes each frame's placements into the slots of a MeshNetwork.
 *
 * Matrix i of a frame becomes the local transform of slot i and the slot is marked dirty, so
 * the network propagates the hierarchy and uploads the change on its next cycle. The network
 * must be one whose slot i is row i of the assembly the frames come from, as
 * Nodes::Network::make_mesh_network builds it. A frame with more matrices than the network
 * has slots, or fewer, writes the slots both have, and says so once.
 *
 * This sets what a slot's transform is, so a MeshTransformOperator that binds the same slot
 * writes it again on its own cycle. The network is held weakly, so a reflow never keeps it
 * alive, and a network that is gone ends the writes quietly. The sink runs where the reflow
 * does, on the graphics frame clock when started.
 *
 * @param network The network to move.
 */
[[nodiscard]] MAYAFLUX_API MotionReflow::Sink slot_sink(const std::shared_ptr<Nodes::Network::MeshNetwork>& network);

/**
 * @brief A sink that writes the placements of some rows into the slots of a network that shows them.
 * @param network The network, such as the one of a Nodes::Network::MeshNetworkPart.
 * @param rows rows[i] is the row slot i shows, as MeshNetworkPart::rows gives it.
 * @param placement Flat reads each row's world placement (MeshAssemblyLocals::world) and writes it
 *        as the slot's transform. Chained reads the local placement (matrices) and leaves the
 *        network to propagate the hierarchy.
 *
 * A slot is marked dirty only when its transform changes. A frame that does not have the
 * placements the part needs, or too few of them, writes the rows it has and says so once. The
 * network is held weakly, as for slot_sink, and a flat part's slots are written again by any
 * operator that binds them, so an operator on a flat part moves that slot alone.
 */
[[nodiscard]] MAYAFLUX_API MotionReflow::Sink slot_sink(
    const std::shared_ptr<Nodes::Network::MeshNetwork>& network, std::vector<uint64_t> rows,
    Nodes::Network::MeshPartPlacement placement);

/**
 * @brief A sink that places the instances of an InstanceNetwork at the world placements of their rows.
 * @param instances The network, such as one made by Nodes::Network::make_instance_network.
 * @param rows rows[i] is the row instance slot i shows, in the order of the group the network was made from.
 *
 * Marks an instance dirty only when its transform or morph weights change. The network is held weakly.
 */
[[nodiscard]] MAYAFLUX_API MotionReflow::Sink instance_sink(
    const std::shared_ptr<Nodes::Network::InstanceNetwork>& instances, std::vector<uint64_t> rows);

/**
 * @brief A sink that places a buffer that shows points or curves at the world placement of a row.
 * @param buffer The buffer, given each placement by set_placement(), so a transform its
 *        renderers already have stays and applies outside the placement.
 * @param row The row the buffer shows.
 *
 * For the graphics thread. The buffer is held weakly.
 */
[[nodiscard]] MAYAFLUX_API MotionReflow::Sink placement_sink(
    const std::shared_ptr<Buffers::RecordedGeometryBuffer>& buffer, uint64_t row);

/**
 * @brief A sink that drives a viewpoint cell with a camera row of an assembly.
 * @param view The viewpoint, held weakly.
 * @param driver An id the cell's join() gave. Nothing is written until the cell is handed to it.
 * @param row The row that places the camera. The frame needs its world placements, whose scale
 *        is left out.
 * @param assembly When given and the row's lens has no frames of its own, that lens's frustum is
 *        written with each placement. A frame that holds the row's lens has its frustum written.
 *        Otherwise only the placement is, and frustum_sink writes the frustum.
 *
 * @code
 * const auto path = view->join();
 * builder.sink(viewpoint_sink(view, path, camera_row, assembly));
 * view->hand_to(path);
 * @endcode
 */
[[nodiscard]] MAYAFLUX_API MotionReflow::Sink viewpoint_sink(
    const std::shared_ptr<Memory::OwnedCell<Kinesis::Viewpoint>>& view, uint32_t driver, uint64_t row,
    const std::shared_ptr<const Kakshya::MeshAssemblyContainer>& assembly = nullptr);

/**
 * @brief A sink that writes the frustum of each frame of a camera's lens into a viewpoint cell,
 *        such as an assembly's lens_frames played by a Reflow<Kakshya::MeshAssemblyLens>.
 * @param view The viewpoint, held weakly.
 * @param driver The id that drives it, the one its viewpoint_sink was given.
 */
[[nodiscard]] MAYAFLUX_API Reflow<Kakshya::MeshAssemblyLens>::Sink frustum_sink(
    const std::shared_ptr<Memory::OwnedCell<Kinesis::Viewpoint>>& view, uint32_t driver);

} // namespace MayaFlux::Kriya
