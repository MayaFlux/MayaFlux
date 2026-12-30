#pragma once

#include "MayaFlux/Kakshya/NDData/MeshData.hpp"
#include "MayaFlux/Kakshya/NDData/MeshSkin.hpp"
#include "MayaFlux/Nodes/Graphics/GeometryWriterNode.hpp"

namespace MayaFlux::Kakshya {
struct MeshAssemblyVertexSets;
class MeshRefinement;
}

namespace MayaFlux::Nodes::Network {

/**
 * @struct GeometrySlot
 * @brief Peer unit within an InstanceNetwork.
 *
 * Holds any GeometryWriterNode subclass. All per-vertex data (color, normals,
 * UVs, tangents) lives in the node's vertex buffer. The slot carries the
 * per-instance world transform and a small payload, driven by operators or set
 * directly. dirty signals the buffer layer that the SSBO entries for this slot
 * need re-upload.
 *
 * The payload is what makes instances of one template differ besides where they
 * are. tint multiplies the template's vertex colour, texture picks one of the
 * buffer's instance textures and must stay below their count, and scalar is a free parameter: instance_point.vert scales the point
 * size by it and every instance vertex shader passes it on to the fragment
 * stage. The defaults (white, 0, 1) leave a template as authored.
 *
 * A mesh template with a skin or morph targets is deformed instance by instance: skin and morphs
 * are the template's, read from the first slot like its node, and palette and morph_weights are
 * each instance's own. palette holds one matrix per joint in the space of the template, and an
 * instance with another count is drawn unskinned. vertex_sets holds the template's UV sets past
 * the first, read from the first slot like its node. An instance that is not visible is not drawn.
 */
struct GeometrySlot {
    uint32_t index {};
    std::string name;
    std::shared_ptr<GpuSync::GeometryWriterNode> node;
    glm::mat4 transform { 1.0F };
    glm::vec3 tint { 1.0F };
    float scalar { 1.0F };
    uint32_t texture {};
    std::shared_ptr<const Kakshya::MeshSkin> skin;
    std::shared_ptr<const Kakshya::MeshMorphTargets> morphs;
    std::vector<glm::mat4> palette;
    std::vector<float> morph_weights;
    std::shared_ptr<const Kakshya::MeshAssemblyVertexSets> vertex_sets;

    /// @brief What a frame written to the template node goes through first. Empty writes it as given.
    /// The sink reads slot 0's.
    std::function<Kakshya::MeshData(const Kakshya::MeshData&)> conform;
    /// @brief Set where the template is a finer split of a coarse mesh. A displaced one is
    /// displaced by the buffer. Read from the first slot.
    std::shared_ptr<const Kakshya::MeshRefinement> refinement;
    bool visible { true };
    bool dirty { true };
};

MF_DESCRIBE(GeometrySlot)

} // namespace MayaFlux::Nodes::Network
#include "GeometrySlot.describe.hpp"
