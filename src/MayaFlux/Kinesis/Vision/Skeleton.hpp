#pragma once

/**
 * @file Skeleton.hpp
 * @brief The body joints a pose names, the bones between them and the angles measured at them.
 */

namespace MayaFlux::Kinesis::Vision {

/** Joints of a pose, the 17 of COCO. */
inline constexpr size_t joint_count = 17;

/** Those ahead of the shoulders: the nose, the eyes and the ears. */
inline constexpr size_t face_joint_count = 5;

/**
 * Points of a whole body pose, the 133 of COCO-WholeBody. The first joint_count are the joints above,
 * then 17 to 22 are the feet, 23 to 90 the face, 91 to 111 the left hand and 112 to 132 the right.
 * A hand is its wrist, then thumb to little finger, four points each from the base out.
 */
inline constexpr size_t wholebody_joint_count = 133;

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

/** @brief The bones a whole body pose has beside bones: the feet and the two hands. The face has none. */
inline constexpr std::array<std::array<uint8_t, 2>, 46> wholebody_bones { {
    { 15, 17 }, { 15, 18 }, { 15, 19 }, { 16, 20 }, { 16, 21 }, { 16, 22 },
    { 91, 92 }, { 92, 93 }, { 93, 94 }, { 94, 95 }, { 91, 96 }, { 96, 97 }, { 97, 98 }, { 98, 99 },
    { 91, 100 }, { 100, 101 }, { 101, 102 }, { 102, 103 }, { 91, 104 }, { 104, 105 }, { 105, 106 }, { 106, 107 },
    { 91, 108 }, { 108, 109 }, { 109, 110 }, { 110, 111 },
    { 112, 113 }, { 113, 114 }, { 114, 115 }, { 115, 116 }, { 112, 117 }, { 117, 118 }, { 118, 119 }, { 119, 120 },
    { 112, 121 }, { 121, 122 }, { 122, 123 }, { 123, 124 }, { 112, 125 }, { 125, 126 }, { 126, 127 }, { 127, 128 },
    { 112, 129 }, { 129, 130 }, { 130, 131 }, { 131, 132 }
} };

/**
 * @brief The parent of every joint in the hierarchy a person is held as, -1 for the nose, its one root.
 *
 * The first joint_count are the hierarchy of a body alone. A parent always has a smaller index.
 */
inline constexpr std::array<int16_t, wholebody_joint_count> joint_parents = [] {
    constexpr std::array<int16_t, joint_count> body { -1, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 5, 6, 11, 12, 13, 14 };
    std::array<int16_t, wholebody_joint_count> parents {};
    for (size_t i = 0; i < joint_count; ++i) {
        parents[i] = body[i];
    }
    for (size_t i = 17; i < 23; ++i) {
        parents[i] = i < 20 ? 15 : 16;
    }
    for (size_t i = 23; i < 91; ++i) {
        parents[i] = 0;
    }
    for (const size_t wrist : { 91U, 112U }) {
        parents[wrist] = wrist == 91U ? 9 : 10;
        for (size_t finger = 0; finger < 5; ++finger) {
            for (size_t point = 0; point < 4; ++point) {
                const size_t joint = wrist + 1 + finger * 4 + point;
                parents[joint] = static_cast<int16_t>(point == 0 ? wrist : joint - 1);
            }
        }
    }
    return parents;
}();

/** @brief The name of a joint: joint_names for a body, then the feet, the face and each hand. */
[[nodiscard]] inline std::string joint_name(size_t joint)
{
    constexpr std::array<std::string_view, 6> feet { "L_BigToe", "L_SmallToe", "L_Heel", "R_BigToe", "R_SmallToe", "R_Heel" };
    if (joint < joint_count) {
        return std::string(joint_names[joint]);
    }
    if (joint < 23) {
        return std::string(feet[joint - joint_count]);
    }
    if (joint < 91) {
        return "Face_" + std::to_string(joint - 23);
    }
    return (joint < 112 ? "L_Hand_" : "R_Hand_") + std::to_string((joint - 91) % 21);
}

/** @brief The three joints of every angle, the middle one being where it is measured. */
inline constexpr std::array<std::array<uint8_t, 3>, angle_count> angle_joints { {
    { 5, 7, 9 }, { 6, 8, 10 }, { 7, 5, 11 }, { 8, 6, 12 }, { 5, 11, 13 }, { 6, 12, 14 }, { 11, 13, 15 }, { 12, 14, 16 }
} };

/** Angles measured on a whole body pose: angle_count, then three on each of its ten fingers. */
inline constexpr size_t wholebody_angle_count = angle_count + 30;

/**
 * @brief The angles a whole body pose has beside angle_joints: the bend at each of the three joints of a
 *        finger, from the base out, thumb to little finger, the left hand and then the right.
 */
inline constexpr std::array<std::array<uint8_t, 3>, wholebody_angle_count - angle_count> wholebody_angle_joints = [] {
    std::array<std::array<uint8_t, 3>, wholebody_angle_count - angle_count> joints {};
    size_t at = 0;
    for (const size_t wrist : { 91U, 112U }) {
        for (size_t finger = 0; finger < 5; ++finger) {
            const size_t base = wrist + 1 + finger * 4;
            const std::array<size_t, 5> chain { wrist, base, base + 1, base + 2, base + 3 };
            for (size_t bend = 0; bend < 3; ++bend) {
                joints[at++] = { static_cast<uint8_t>(chain[bend]), static_cast<uint8_t>(chain[bend + 1]), static_cast<uint8_t>(chain[bend + 2]) };
            }
        }
    }
    return joints;
}();

/** @brief Name of every angle, in the order of angle_joints. */
inline constexpr std::array<std::string_view, angle_count> angle_names {
    "left_elbow", "right_elbow", "left_shoulder", "right_shoulder", "left_hip", "right_hip", "left_knee", "right_knee"
};

} // namespace MayaFlux::Kinesis::Vision
