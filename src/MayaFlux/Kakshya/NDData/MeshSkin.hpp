#pragma once

namespace MayaFlux::Kakshya {

/** @brief How the joints of a vertex are combined. */
enum class MeshSkinBlend : uint8_t {
    Linear, ///< Their matrices, summed by weight.
    DualQuaternion, ///< Their rotations and translations as dual quaternions, their stretch by matrix sum.
    Mixed ///< Both, each vertex taking its share of the second from MeshSkin::dual_shares.
};

/**
 * @struct MeshSkin
 * @brief How the vertices of a mesh follow joints: how each joint starts relative to the mesh,
 *        and the joints and weights of every vertex.
 *
 * Kept in the facets of the source whose mesh it skins, as a shared pointer to a whole struct, so the vertex stays the
 * engine's one 72 byte record. It says nothing of which things the joints are: a joint is a number, and
 * whatever shows the mesh names them, as a MeshAssemblyPlacement does through its skeleton.
 * inverse_bind[j] takes a point of the mesh as it was bound to joint j's own space.
 *
 * Vertex v is influenced by any number of joints: the entries of influence_joints and
 * influence_weights from influence_offsets[v] up to influence_offsets[v + 1], which is one longer
 * than the vertices. The weights of a vertex sum to one, or it has none and the joints do not move
 * it. add_vertex() builds the three together.
 */
struct MeshSkin {
    std::vector<glm::mat4> inverse_bind;
    std::vector<uint32_t> influence_offsets;
    std::vector<uint32_t> influence_joints;
    std::vector<float> influence_weights;
    MeshSkinBlend blend { MeshSkinBlend::Linear };
    std::vector<float> dual_shares; ///< One per vertex under MeshSkinBlend::Mixed, zero for linear.

    /** @brief Joints the skin is bound to. */
    [[nodiscard]] size_t joint_count() const noexcept { return inverse_bind.size(); }

    /** @brief Vertices the skin covers. */
    [[nodiscard]] size_t vertex_count() const noexcept
    {
        return influence_offsets.empty() ? 0 : influence_offsets.size() - 1;
    }

    /** @brief Append a vertex influenced by each joint with its weight. Weights of zero are left out. */
    void add_vertex(std::span<const std::pair<uint32_t, float>> influences)
    {
        if (influence_offsets.empty()) {
            influence_offsets.push_back(0);
        }
        for (const auto& [joint, weight] : influences) {
            if (weight != 0.0F) {
                influence_joints.push_back(joint);
                influence_weights.push_back(weight);
            }
        }
        influence_offsets.push_back(static_cast<uint32_t>(influence_joints.size()));
    }

    /** @brief Append count vertices that share their influences. */
    void add_vertices(size_t count, std::initializer_list<std::pair<uint32_t, float>> influences)
    {
        for (size_t v = 0; v < count; ++v) {
            add_vertex({ influences.begin(), influences.size() });
        }
    }

    /** @brief The joints of a vertex, none past the last one. */
    [[nodiscard]] std::span<const uint32_t> joints_of(size_t vertex) const noexcept
    {
        if (vertex >= vertex_count()) {
            return {};
        }
        return std::span(influence_joints)
            .subspan(influence_offsets[vertex], influence_offsets[vertex + 1] - influence_offsets[vertex]);
    }

    /** @brief The weights of a vertex, matching joints_of(). */
    [[nodiscard]] std::span<const float> weights_of(size_t vertex) const noexcept
    {
        if (vertex >= vertex_count()) {
            return {};
        }
        return std::span(influence_weights)
            .subspan(influence_offsets[vertex], influence_offsets[vertex + 1] - influence_offsets[vertex]);
    }

    /**
     * @brief Whether the arrays agree and every weighted entry names a joint.
     * @param vertices Vertex count of the mesh the skin is for, or 0 to skip that check.
     */
    [[nodiscard]] bool valid(size_t vertices = 0) const noexcept
    {
        if (inverse_bind.empty() || influence_offsets.empty() || influence_offsets.front() != 0
            || influence_offsets.back() != influence_joints.size()
            || influence_joints.size() != influence_weights.size()
            || (vertices != 0 && vertex_count() != vertices)
            || (blend == MeshSkinBlend::Mixed && dual_shares.size() != vertex_count())
            || !std::ranges::is_sorted(influence_offsets)) {
            return false;
        }
        for (size_t i = 0; i < influence_joints.size(); ++i) {
            if (influence_weights[i] != 0.0F && influence_joints[i] >= inverse_bind.size()) {
                return false;
            }
        }
        return true;
    }
};

} // namespace MayaFlux::Kakshya
