#pragma once

#include "MayaFlux/Kakshya/NDData/Tensor.hpp"
#include "MayaFlux/Kinesis/Vision/OpticalFlow.hpp"
#include "MayaFlux/Yantra/Executors/GpuResourceManager.hpp"

/**
 * @file TrackOnModel.hpp
 * @brief The Track-On2 online point tracker run on the GPU over a DINOv2 backbone.
 */

namespace MayaFlux::Kakshya {
class TensorContainer;
}

namespace MayaFlux::Yantra {

class DinoV2Model;

/**
 * @class TrackOnModel
 * @brief Follows chosen points through a stream of frames by what they look like.
 *
 * Built from the tensors of trackon2_dinov2_checkpoint.pt and a DinoV2Model of
 * the small checkpoint, whose weights it reads. A point is described by the
 * features at its place in the frame it joins, then found again in every later
 * frame from those features and a memory of what it looked like in the last
 * memory_frames frames. It is found again after being hidden, and each result
 * says whether it is visible. Only past frames are read.
 *
 * Every frame is image_width by image_height, whatever the source's aspect, as
 * the network was trained. The image is planar float32, red then green then
 * blue, normalised with the mean and standard deviation of DinoV2Model. The
 * backbone runs here with spatial features fed into it between its blocks, so
 * its tokens are not those of the same image run through DinoV2Model, and
 * nothing of that model's own state changes.
 *
 * Points attend to one another, so a point's result depends on which others are
 * tracked. A point on its own has nothing to say how its surroundings move, and
 * when the thing it is on leaves it can settle on something alike and report it
 * visible. set_support_grid adds points of the model's own that are tracked
 * with yours and never returned, as the network was published to be used with
 * few points. It records into the backbone's recording, one submission at a time,
 * runs on native float and must not run on the audio thread. A frame is tens of
 * milliseconds of device work, so give it a backbone with a recording of its
 * own: a DinoV2Model built without one records compute isolated, and work
 * submitted to a graphics queue then does not wait behind it. Rendering also
 * waits for compute work whose output it might read, so a live program marks
 * that recording with set_host_consumed.
 */
class MAYAFLUX_API TrackOnModel {
public:
    /** Pixels across the frame the network sees. */
    static constexpr uint32_t image_width = 512;
    /** Pixels down the frame the network sees. */
    static constexpr uint32_t image_height = 384;
    /** Most points tracked at once, not counting support points. */
    static constexpr uint32_t max_points = 256;
    /** Largest side of the grid of support points, the one the network was published with. */
    static constexpr uint32_t max_support_side = 20;
    /** Frames each point remembers. */
    static constexpr uint32_t memory_frames = 72;
    /** Feature planes features() gives: strides 4, 8, 16 and 32, then the merged stride 4. */
    static constexpr uint32_t feature_planes = 5;

    /**
     * @brief Check that a tensor set holds the tracker's weights.
     * @return Empty when usable, otherwise the first missing tensor or shape mismatch.
     */
    [[nodiscard]] static std::string diagnose(const Kakshya::TensorSet& weights);

    /**
     * @brief Upload the weights and prepare the GPU resources.
     * @param trunk The DINOv2 small backbone. Its weights are read where they lie and held by this model too, so it need not outlive it.
     * @param weights A set that diagnose accepts. Other element types than float32 are converted.
     * @throws std::invalid_argument When diagnose rejects the set or the backbone is not 384 wide with 12 blocks.
     * @throws std::runtime_error When no device is available.
     */
    TrackOnModel(const DinoV2Model& trunk, const Kakshya::TensorSet& weights);
    ~TrackOnModel();

    TrackOnModel(const TrackOnModel&) = delete;
    TrackOnModel& operator=(const TrackOnModel&) = delete;
    TrackOnModel(TrackOnModel&&) = delete;
    TrackOnModel& operator=(TrackOnModel&&) = delete;

    /**
     * @brief Add points to follow, each described by the next frame submitted after this call.
     * @param points Positions in that frame, normalised [0, 1].
     * @throws std::invalid_argument When more than max_points would be tracked.
     */
    void add_points(std::span<const glm::vec2> points);

    /**
     * @brief Side of a grid of support points, spread over the frame, that join with the first points.
     *
     * They are described by the same frame and cost what as many points of your
     * own would. 0, the default, adds none.
     *
     * @throws std::invalid_argument When side exceeds max_support_side.
     * @throws std::logic_error While points are tracked.
     */
    void set_support_grid(uint32_t side);

    /** @brief Number of points tracked, including those not yet seen by a frame. */
    [[nodiscard]] uint32_t point_count() const noexcept;

    /** @brief Forget every point and its memory. An outstanding submission is waited for and dropped. */
    void reset();

    /**
     * @brief Track every point into one frame and submit, without waiting.
     * @param pixels Planar normalised float32, 3 * image_width * image_height values.
     * @return False when an earlier submission has not been collected; nothing is then run.
     * @throws std::invalid_argument When pixels holds another count.
     */
    [[nodiscard]] bool submit(std::span<const float> pixels);

    /**
     * @brief As submit, for a frame already on the device.
     * @param frame Device address of 3 * image_width * image_height float32 values, laid out as submit takes
     *        them and readable by the recording's queue when its next submission runs.
     */
    [[nodiscard]] bool submit_resident(uint64_t frame);

    /** @brief True when nothing is outstanding or the submission has completed. Never waits. */
    [[nodiscard]] bool ready() const;

    /**
     * @brief The points in the submitted frame, once it has completed. Never waits.
     *
     * One result for each point tracked when the frame was submitted, in the
     * order they were added. id counts from 1 in that order, previous is the
     * position in the frame before when the point was visible in both, and
     * otherwise the position itself, a hidden point's guess being no motion, age
     * the number of earlier frames it was visible in, and error is 1 minus the
     * probability that it is visible. A hidden point keeps its estimated
     * position and stays tracked.
     *
     * @param visibility Least probability at which a point counts as tracked.
     * @return Nothing when nothing is outstanding or it has not completed.
     */
    [[nodiscard]] std::optional<std::vector<Kinesis::Vision::TrackResult>> collect(float visibility = 0.8F);

    /**
     * @brief One feature plane of the latest frame, 256 channels of rows of cells, channel after channel.
     * @param plane 0 to 3 for strides 4, 8, 16 and 32, 4 for the merged stride 4 plane points are described by.
     * @throws std::invalid_argument When plane is out of range.
     * @throws std::logic_error When no frame has been run.
     */
    [[nodiscard]] std::vector<float> features(uint32_t plane);

    /**
     * @brief The device buffer of the latest frame's feature planes, one after another.
     *
     * Every plane is 256 channels of rows of cells, channel after channel, float32. Planes 0 to 3 are strides
     * 4, 8, 16 and 32 and the last the merged stride 4 plane, as features() numbers them. It is overwritten
     * by the next frame.
     */
    [[nodiscard]] SharedSlot feature_buffer();

    /**
     * @brief One feature plane of the latest frame as a tensor held on the device.
     *
     * A float32 tensor named "features_" and the plane, of shape [256, rows, columns], so a plane of stride 4 is
     * 256 channels of the frame's quarter size. The planes are numbered as features() numbers them. It is a result of
     * its own, which the next frame does not write over, and another model on the same kind of queue takes it where it lies.
     *
     * @param plane 0 to 4.
     * @throws std::invalid_argument When plane is out of range.
     * @return Null before a frame has been run.
     */
    [[nodiscard]] std::shared_ptr<Kakshya::TensorContainer> feature_plane(uint32_t plane);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace MayaFlux::Yantra
