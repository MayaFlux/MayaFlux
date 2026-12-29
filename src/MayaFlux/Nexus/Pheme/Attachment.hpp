#pragma once

#include "Influence.hpp"

namespace MayaFlux::Buffers {
class VKBuffer;
class RenderProcessor;
}

namespace MayaFlux::Nexus {

class Agent;
class Emitter;

/** @brief The entity another one is attached to. Held weakly. */
using AttachmentHolder = std::variant<std::weak_ptr<Agent>, std::weak_ptr<Emitter>>;

/**
 * @struct AttachConfig
 * @brief How an Agent attaches to a buffer that already exists, or to another entity.
 */
struct AttachConfig {
    /**
     * @brief What a move of the Agent from outside does to the attachment.
     *
     * A step it takes while perceiving, as a walking Locus does, is such a move.
     * Attached to an entity, a move always becomes the offset.
     */
    enum class OnMove : uint8_t {
        Offset, ///< The move becomes the Agent's new offset from the buffer.
        Carry, ///< The buffer is moved along with the Agent.
    };

    /**
     * @brief Vertex whose position anchors the Agent. Unset anchors at the
     *        surface centroid, or the vertex mean for a mesh without faces.
     *
     * The geometry is read once, when attaching and on recenter(), by
     * read_anchor. A buffer it cannot read anchors at its local origin.
     */
    std::optional<uint32_t> index;

    /**
     * @brief Slot of a mesh or instance network the anchor is read from, as read_anchor takes it.
     *
     * Chooses the anchor only: the attachment still moves the whole buffer.
     */
    std::optional<uint32_t> slot;

    /**
     * @brief Offset of the Agent from the anchor, in the Agent's own frame.
     *
     * Rotated by the Agent's orientation, so a look that sits in front of its
     * Agent stays in front as the Agent turns. Without an orientation it is a
     * world-space offset. Attached to an entity it is in the frame of what that
     * entity holds instead, and the Agent's own orientation does not turn it.
     */
    glm::vec3 offset {};

    OnMove on_move { OnMove::Offset };

    /**
     * @brief Whether the buffer and the offset turn with the Agent.
     *
     * Without it the buffer keeps the turn it has and the offset is in world space, as
     * for a Locus that looks around from a thing it carries. An attachment to an entity
     * never turns anything.
     */
    bool turns { true };
};

/**
 * @struct PlacementStack
 * @brief The placements layered on one render processor, kept by its geometry transform source.
 */
struct PlacementStack;

/**
 * @struct Attachment
 * @brief State of one Agent attached to an existing buffer, or to an entity.
 *
 * With a holder there is no buffer and no placement: pivot is where the holder has
 * the anchor, and turn how what it holds is turned.
 *
 * The transform is applied to every render processor the buffer has, outside
 * whatever geometry transform that processor already had, which is kept
 * beside it and restored when the last placement on the processor is released.
 * Placements on one processor stack, later ones outside earlier ones, and each
 * is released on its own. Nothing is registered with a manager and nothing is
 * written to the buffer.
 *
 * The Agent keeps to where the anchor is drawn: what the processor's own transform,
 * the placements inside this one and the named slot do to it is read at every follow.
 */
struct Attachment {
    std::shared_ptr<Buffers::VKBuffer> buf;
    AttachConfig config;
    std::shared_ptr<glm::mat4> transform;
    std::vector<std::pair<std::shared_ptr<Buffers::RenderProcessor>, std::shared_ptr<PlacementStack>>> followed;
    glm::vec3 anchor {}; ///< In the coordinates read_anchor answers in.
    glm::vec3 pivot {}; ///< The anchor as it reaches transform, at the last follow.
    glm::vec3 applied {};
    std::optional<AttachmentHolder> holder;
    glm::quat turn { 1.0F, 0.0F, 0.0F, 0.0F };
    std::weak_ptr<Buffers::VKBuffer> tracked; ///< The holder's buffer that track answers for.
    std::function<std::optional<glm::vec3>()> track;
};

/**
 * @brief Build an attachment to @p buf.
 * @param buf         Buffer to attach to. Must not be null.
 * @param config      Anchor vertex, offset and move behaviour.
 * @param orientation Orientation of the Agent, if it has one.
 */
MAYAFLUX_API Attachment make_attachment(
    std::shared_ptr<Buffers::VKBuffer> buf,
    const AttachConfig& config,
    const std::optional<glm::quat>& orientation);

/**
 * @brief Build an attachment to another entity.
 *
 * The anchor is read from the buffer the holder is attached to, as track_anchor
 * reads it, and is taken where that buffer is drawn. A holder with no buffer is
 * followed by its own position and orientation. Nothing is placed.
 *
 * @param holder Entity to follow. While it is gone the last place is kept.
 * @param config Anchor vertex and offset.
 */
MAYAFLUX_API Attachment make_attachment(const AttachmentHolder& holder, const AttachConfig& config);

/** @brief Whether @p holder is @p entity, or is attached to it through any number of others. */
MAYAFLUX_API bool leads_to(const AttachmentHolder& holder, const Agent& entity);
MAYAFLUX_API bool leads_to(const AttachmentHolder& holder, const Emitter& entity);

/**
 * @brief Set @p position from the buffer, or fold an outside move into the attachment.
 *
 * Keeps the last pivot while the buffer is hidden by a zero transform.
 *
 * @param attachment  Attachment to follow.
 * @param position    Position of the Agent. Set if empty.
 * @param orientation Orientation of the Agent, if it has one.
 */
MAYAFLUX_API void follow_attachment(
    Attachment& attachment,
    std::optional<glm::vec3>& position,
    const std::optional<glm::quat>& orientation);

/**
 * @brief Read the buffer's geometry again and move the anchor to match.
 *
 * The Agent stays where it is: its offset from the new anchor absorbs the
 * difference. Blocks for a ComputeMeshBuffer, so call it off the graphics thread.
 *
 * @param attachment  Attachment to recenter.
 * @param position    Position of the Agent. Set if empty.
 * @param orientation Orientation of the Agent, if it has one.
 */
MAYAFLUX_API void recenter_attachment(
    Attachment& attachment,
    std::optional<glm::vec3>& position,
    const std::optional<glm::quat>& orientation);

/**
 * @brief Rebuild the transform from @p ctx and place every render processor of the buffer.
 * @param attachment Attachment to apply.
 * @param ctx        Current InfluenceContext.
 */
MAYAFLUX_API void apply_attachment(
    Attachment& attachment,
    const InfluenceContext& ctx);

/**
 * @brief Place every render processor of the buffer that is not placed yet.
 *
 * For an attachment whose transform is set by the caller. Processors already
 * followed are left alone; they read the same transform.
 * @param attachment Attachment to place.
 */
MAYAFLUX_API void place_attachment(Attachment& attachment);

/**
 * @brief What reaches the attachment's transform on the buffer's primary render processor:
 *        the transform the processor had, and the placements inside this one.
 * @param attachment Attachment to read, placed or not.
 */
MAYAFLUX_API glm::mat4 read_inner_placement(const Attachment& attachment);

/**
 * @brief Give every placed render processor back the geometry transform it had.
 * @param attachment Attachment to release.
 */
MAYAFLUX_API void release_attachment(Attachment& attachment);

} // namespace MayaFlux::Nexus
