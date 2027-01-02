#pragma once

#include "MayaFlux/Kakshya/NDData/Tensor.hpp"
#include "MayaFlux/Kinesis/Vision/Skeleton.hpp"
#include "MayaFlux/Yantra/Executors/GpuResourceManager.hpp"

/**
 * @file VitPoseModel.hpp
 * @brief The ViTPose++ small body pose network run on the GPU, 17 joints for each person crop.
 */

namespace MayaFlux::Kakshya {
class TensorContainer;
}

namespace MayaFlux::Yantra {

/**
 * @class VitPoseModel
 * @brief Finds the joints of the people already cut out of a frame.
 *
 * Built from the 355 tensors of vitpose_plus_small.safetensors. Each person is a
 * crop of input_width by input_height around them, planar float32, red then green
 * then blue, each normalised with mean 0.485, 0.456, 0.406 and standard deviation
 * 0.229, 0.224, 0.225. The network reads it as 16 pixel patches through 12
 * transformer blocks of width 384, and answers a heatmap_width by heatmap_height
 * map for each joint. The peak of each map is refined below its cell.
 *
 * Alone, the checkpoint takes the expert trained on COCO and answers the 17 joints
 * of Kinesis::Vision::joint_names. Given the whole body head as well, from
 * vitpose_plus_small_wholebody.pth, of which only the keypoint_head tensors are
 * read, it takes the expert trained on COCO-WholeBody and answers
 * wholebody_joint_count joints. One model does one or the other.
 *
 * Every person of a call goes in one submission, one after another, so the time
 * grows with the number of people. Nothing is carried between calls. It records
 * into a compute isolated recording of its own; a program that also draws marks
 * it with set_host_consumed so that rendering does not wait for it. It must not
 * run on the audio thread.
 */
class MAYAFLUX_API VitPoseModel {
public:
    /** Pixels across a person's crop. */
    static constexpr uint32_t input_width = 192;
    /** Pixels down a person's crop. */
    static constexpr uint32_t input_height = 256;
    /** Cells across a joint's heatmap. */
    static constexpr uint32_t heatmap_width = 48;
    /** Cells down a joint's heatmap. */
    static constexpr uint32_t heatmap_height = 64;

    /** @brief For each joint, its place in heatmap cells and the height of its peak. */
    using Joints = std::vector<glm::vec3>;

    /**
     * @brief Check that a tensor set holds the network's weights.
     * @param wholebody The set holding the whole body head, or null for the 17 joint network.
     * @return Empty when usable, otherwise the first missing tensor or shape mismatch.
     */
    [[nodiscard]] static std::string diagnose(const Kakshya::TensorSet& weights,
        const Kakshya::TensorSet* wholebody = nullptr);

    /**
     * @brief Upload the weights and prepare the GPU resources.
     * @param weights A set that diagnose accepts. Other element types than float32 are converted.
     * @param wholebody As for diagnose. Read here and not kept.
     * @throws std::invalid_argument When diagnose rejects the sets, raised before any device is touched.
     * @throws std::runtime_error When no device is available.
     */
    explicit VitPoseModel(const Kakshya::TensorSet& weights, const Kakshya::TensorSet* wholebody = nullptr);

    /** @brief Waits for an outstanding run. */
    ~VitPoseModel();

    VitPoseModel(const VitPoseModel&) = delete;
    VitPoseModel& operator=(const VitPoseModel&) = delete;
    VitPoseModel(VitPoseModel&&) = delete;
    VitPoseModel& operator=(VitPoseModel&&) = delete;

    /** @brief Joints this model answers for each person: 17, or 133 with the whole body head. */
    [[nodiscard]] uint32_t joint_count() const noexcept;

    /** @brief The recording the model records into. */
    [[nodiscard]] std::shared_ptr<GpuDispatchRecorder> recording() const noexcept;

    /**
     * @brief Run the crops of @p people and submit, without waiting.
     * @param pixels 3 * input_width * input_height * people values.
     * @return False when an earlier submission has not been collected; nothing is then run.
     * @throws std::invalid_argument When pixels holds another count.
     */
    [[nodiscard]] bool submit(std::span<const float> pixels, uint32_t people);

    /**
     * @brief As submit, for crops already on the device.
     * @param pixels Device address of the crops, readable by the recording's queue when its next submission runs.
     */
    [[nodiscard]] bool submit_resident(uint64_t pixels, uint32_t people);

    /** @brief True when nothing is outstanding or the submission has completed. Never waits. */
    [[nodiscard]] bool ready() const;

    /**
     * @brief The joints of every person of the outstanding run, in the order of the crops.
     * @return Nothing when nothing is outstanding or it has not completed. Never waits.
     */
    [[nodiscard]] std::optional<std::vector<Joints>> collect();

    /**
     * @brief The heatmaps of one person of the latest run, joint after joint, each in rows from the top left.
     * @throws std::out_of_range When the latest run had no such person.
     */
    [[nodiscard]] std::vector<float> heatmaps(uint32_t person);

    /**
     * @brief The heatmaps of the latest run as a tensor on the device, [people, joints, rows, columns].
     *
     * It is a result of its own, which later runs do not write over, and another model on the same kind of
     * queue takes it where it lies.
     *
     * @param person One person alone, [1, joints, rows, columns]. Everybody when left out.
     * @return Null when the latest run had nobody.
     * @throws std::out_of_range When there is no such person.
     */
    [[nodiscard]] std::shared_ptr<Kakshya::TensorContainer> heatmap_tensor(std::optional<uint32_t> person = std::nullopt);

    /**
     * @brief The device buffer of the latest run's heatmaps, every person's in turn.
     *
     * Each person has joint_count maps of heatmap_height rows of heatmap_width cells, float32, joint
     * after joint. It follows the model when the number of people grows and is overwritten by the next run.
     */
    [[nodiscard]] SharedSlot heatmap_buffer();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace MayaFlux::Yantra
