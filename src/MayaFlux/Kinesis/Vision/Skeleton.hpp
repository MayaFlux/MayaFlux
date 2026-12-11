#pragma once

/**
 * @file Skeleton.hpp
 * @brief The body joints a pose names, the bones between them and the angles measured at them.
 */

namespace MayaFlux::Kinesis::Vision {

/** Joints of a pose, the 17 of COCO. */
inline constexpr size_t joint_count = 17;

/** Angles measured on a pose. */
inline constexpr size_t angle_count = 8;

/** @brief Name of every joint, as the checkpoint's config writes them, in index order. */
inline constexpr std::array<std::string_view, joint_count> joint_names {
    "Nose", "L_Eye", "R_Eye", "L_Ear", "R_Ear", "L_Shoulder", "R_Shoulder", "L_Elbow", "R_Elbow",
    "L_Wrist", "R_Wrist", "L_Hip", "R_Hip", "L_Knee", "R_Knee", "L_Ankle", "R_Ankle"
};

/** @brief The pairs of joints a skeleton is drawn between. */
inline constexpr std::array<std::array<uint8_t, 2>, 19> bones { {
    { 15, 13 }, { 13, 11 }, { 16, 14 }, { 14, 12 }, { 11, 12 }, { 5, 11 }, { 6, 12 }, { 5, 6 }, { 5, 7 }, { 6, 8 },
    { 7, 9 }, { 8, 10 }, { 1, 2 }, { 0, 1 }, { 0, 2 }, { 1, 3 }, { 2, 4 }, { 3, 5 }, { 4, 6 }
} };

/**
 * @brief The parent of every joint in the hierarchy a person is held as, -1 for the nose, its one root.
 *
 * A parent always has a smaller index.
 */
inline constexpr std::array<int16_t, joint_count> joint_parents { -1, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 5, 6, 11, 12, 13, 14 };

/** @brief The name of a joint, as joint_names has it. */
[[nodiscard]] inline std::string joint_name(size_t joint)
{
    return std::string(joint_names[joint]);
}

/** @brief The three joints of every angle, the middle one being where it is measured. */
inline constexpr std::array<std::array<uint8_t, 3>, angle_count> angle_joints { {
    { 5, 7, 9 }, { 6, 8, 10 }, { 7, 5, 11 }, { 8, 6, 12 }, { 5, 11, 13 }, { 6, 12, 14 }, { 11, 13, 15 }, { 12, 14, 16 }
} };

/** @brief Name of every angle, in the order of angle_joints. */
inline constexpr std::array<std::string_view, angle_count> angle_names {
    "left_elbow", "right_elbow", "left_shoulder", "right_shoulder", "left_hip", "right_hip", "left_knee", "right_knee"
};

} // namespace MayaFlux::Kinesis::Vision
