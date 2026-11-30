#pragma once

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/quaternion.hpp>

namespace MayaFlux::Kinesis {

/**
 * @brief For a blend of affine transforms over a point set: each transform's motion from where it
 *        was bound, expressed in the point set's own frame.
 * @param frame Composed placement of the point set.
 * @param transforms Composed placement of every transform blended.
 * @param bind_inverses For each, the matrix taking a point of the set into that transform's space
 *        as bound.
 * @return inverse(frame) * transforms[i] * bind_inverses[i]. Empty when the sizes differ or the
 *         frame cannot be inverted, so the caller keeps what it had.
 *
 * Because the result is in the set's own frame, it is drawn with the set's placement exactly as an
 * unblended set is, and the set's own transform cancels.
 */
[[nodiscard]] inline std::vector<glm::mat4> relative_transforms(
    const glm::mat4& frame,
    std::span<const glm::mat4> transforms,
    std::span<const glm::mat4> bind_inverses)
{
    if (transforms.size() != bind_inverses.size()) {
        return {};
    }

    const float determinant = glm::determinant(frame);
    if (!std::isfinite(determinant) || determinant == 0.0F) {
        return {};
    }

    const glm::mat4 into_frame = glm::inverse(frame);
    std::vector<glm::mat4> out;
    out.reserve(transforms.size());
    for (size_t i = 0; i < transforms.size(); ++i) {
        out.push_back(into_frame * transforms[i] * bind_inverses[i]);
    }
    return out;
}

/**
 * @brief Affine transforms split for dual quaternion blending, each as a stretch followed by a
 *        rotation and a translation.
 *
 * Each transform is factored by polar decomposition into R S, with R a rotation and S symmetric,
 * and packed into a matrix: S in the upper 3x3, the translation in the last row of the first three
 * columns and the quaternion of R, x y z w, in the fourth column. The identity packs to the
 * identity. A mirroring transform keeps a rotation by giving S a negative determinant. A singular
 * one keeps the identity rotation and puts all of its linear part in S.
 *
 * @param transforms Affine matrices; the last row is not read.
 */
[[nodiscard]] inline std::vector<glm::mat4> rotation_stretch_factors(std::span<const glm::mat4> transforms)
{
    constexpr int k_iterations = 20;
    constexpr float k_settled = 1e-6F;
    constexpr float k_flat = 1e-5F;

    std::vector<glm::mat4> out;
    out.reserve(transforms.size());
    for (const auto& transform : transforms) {
        const glm::mat3 linear(transform);
        const float determinant = glm::determinant(linear);

        const float reach = std::max({ glm::length(linear[0]), glm::length(linear[1]), glm::length(linear[2]) });

        glm::mat3 rotation(1.0F);
        if (std::isfinite(determinant) && std::abs(determinant) > k_flat * reach * reach * reach) {
            rotation = linear;
            for (int i = 0; i < k_iterations; ++i) {
                const glm::mat3 next = 0.5F * (rotation + glm::inverseTranspose(rotation));
                float moved = 0.0F;
                for (glm::length_t c = 0; c < 3; ++c) {
                    moved = std::max(moved, glm::length(next[c] - rotation[c]));
                }
                rotation = next;
                if (moved < k_settled) {
                    break;
                }
            }
            if (determinant < 0.0F) {
                rotation = -rotation;
            }
        }

        const glm::mat3 stretch = glm::transpose(rotation) * linear;
        const glm::quat turn = glm::normalize(glm::quat_cast(rotation));

        glm::mat4 packed(1.0F);
        for (glm::length_t c = 0; c < 3; ++c) {
            packed[c] = glm::vec4(stretch[c], transform[3][c]);
        }
        packed[3] = glm::vec4(turn.x, turn.y, turn.z, turn.w);
        out.push_back(packed);
    }
    return out;
}

} // namespace MayaFlux::Kinesis
