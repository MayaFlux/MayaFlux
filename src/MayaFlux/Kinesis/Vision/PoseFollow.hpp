#pragma once

#include "VisionContext.hpp"

#include "MayaFlux/Kakshya/NDData/SpatialData.hpp"

/**
 * @file PoseFollow.hpp
 * @brief Where to look for a person in each frame: the box a pose model reads, and following people by their own joints.
 */

namespace MayaFlux::Kinesis::Vision {

/** @brief The rectangle of a frame a pose model reads, in source pixels. It may reach past the frame. */
struct CropRect {
    glm::vec2 centre {};
    glm::vec2 size {};
};

/**
 * @brief The crop for a person's box: widened or heightened to 3 by 4 about its centre, then grown by 1.25,
 *        as the network was trained.
 * @param box Normalised box.
 * @param frame Width and height of the frame in pixels.
 */
[[nodiscard]] MAYAFLUX_API CropRect pose_crop(const AABB2D& box, glm::uvec2 frame);

/**
 * @brief A joint's normalised position in the frame, from its place on the 48 by 64 heatmap of a crop.
 */
[[nodiscard]] MAYAFLUX_API glm::vec2 pose_to_frame(const CropRect& crop, glm::vec2 cell, glm::uvec2 frame);

/**
 * @brief Upright 3 by 4 windows of the frame's full height, evenly spaced, that together cover it.
 *        A portrait frame is one window.
 */
[[nodiscard]] MAYAFLUX_API std::vector<AABB2D> search_windows(glm::uvec2 frame);

/**
 * @brief The box around the visible joints, grown on every side by @p margin of its own extent.
 * @return Nothing when the visible joints enclose no area.
 */
[[nodiscard]] MAYAFLUX_API std::optional<AABB2D> joint_bounds(const Kakshya::SpatialData& person, float margin);

/** @brief One box to run a pose model on. id 0 stands for someone not yet known. */
struct PoseCandidate {
    AABB2D box {};
    uint32_t id {};
    bool named {};
};

/**
 * @class PoseFollower
 * @brief Chooses the boxes of each frame and remembers who was in them.
 *
 * choose() gives the first of these that has any: the boxes the caller named,
 * every one of them; the boxes offered from other results; the people followed
 * from the last frame, in the box of their own joints; and one search window,
 * the next each time. accept() takes the joints read from those boxes, gives
 * the people their ids and remembers them. A box that is not finite, has no
 * area or lies outside the frame is ignored.
 */
class MAYAFLUX_API PoseFollower {
public:
    /**
     * @brief The boxes to run for one frame.
     * @param named Boxes the caller names. All are run.
     * @param offered Boxes from other results, the most wanted first.
     * @param frame Width and height of the frame in pixels. A change forgets everyone followed.
     * @param max_people Most boxes taken from offered or followed.
     */
    [[nodiscard]] std::vector<PoseCandidate> choose(std::span<const AABB2D> named,
        std::span<const AABB2D> offered, glm::uvec2 frame, uint32_t max_people);

    /**
     * @brief The people found in the chosen boxes.
     *
     * A box with fewer than @p min_joints visible joints holds nobody, counting only the first
     * joint_count, so the face and hands of a whole body pose do not make a person. Nor do the
     * nose, eyes and ears alone: one joint below them has to be visible too. Two people
     * not named, whose joints cover nearly the same area, are one: the more
     * confident is kept.
     *
     * @param candidates As choose() gave them.
     * @param joints The joints read from each candidate, in the same order.
     * @param min_joints Visible joints a person needs. 0 takes every box.
     * @param follow_margin Growth of the joints' box for the next frame, as joint_bounds takes it.
     */
    [[nodiscard]] std::vector<Kakshya::SpatialData> accept(std::span<const PoseCandidate> candidates,
        std::span<const Kakshya::SpatialData> joints, uint32_t min_joints, float follow_margin);

    /** @brief Forget everyone, and start ids and the search again. */
    void reset();

private:
    struct Remembered {
        uint32_t id {};
        AABB2D box {};
        std::optional<AABB2D> follow;
    };

    std::vector<Remembered> m_previous;
    glm::uvec2 m_frame {};
    size_t m_search { 0 };
    uint32_t m_last_id { 0 };
};

} // namespace MayaFlux::Kinesis::Vision
