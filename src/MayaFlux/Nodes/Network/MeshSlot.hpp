#pragma once

#include "MayaFlux/Kakshya/NDData/MeshData.hpp"
#include "MayaFlux/Kakshya/NDData/MeshSkin.hpp"
#include "MayaFlux/Nodes/Graphics/MeshWriterNode.hpp"

namespace MayaFlux::Core {
class VKImage;
}

namespace MayaFlux::Kakshya {
struct MeshAssemblyVertexSets;
}

namespace MayaFlux::Kakshya {
class MeshRefinement;
}

namespace MayaFlux::Nodes::Network {

/**
 * @struct MeshSlot
 * @brief Named, independently transformable mesh unit within a MeshNetwork.
 *
 * Each slot owns a MeshWriterNode holding its CPU-side geometry and carries
 * a local-space transform. Parent indices form a DAG; MeshNetwork resolves
 * topological order so parents are always processed before children.
 *
 * World transform composes as: world = parent_world * local.
 *
 * slot.dirty tells the buffer layer to look at this slot after a change to
 * its transform or configuration (local_transform, texture binding, parent
 * reassignment), independently of whether the node's vertex data changed. The
 * processor checks both:
 *   slot.dirty || slot.node->needs_gpu_update()
 * and works out what to upload. Only a change to a node's geometry, to which
 * nodes supply geometry, or to the vertex layout re-uploads the geometry. A
 * transform change uploads only the model matrices, and none at all when the
 * composed matrices are the ones already uploaded, so setting dirty after
 * writing local_transform is cheap. The flag is still needed: a transform
 * written without it is not looked at.
 *
 * skin, when set before the buffer's setup_rendering, makes MeshNetworkBuffer deform the
 * node's vertices by it. joints names the slot that is each of the skin's joints, and the
 * buffer then recomputes the palette from those slots' world transforms every cycle, so
 * moving a joint slot bends the mesh. With joints empty the buffer starts from palette and
 * then draws whatever is published with MeshNetworkBuffer::set_slot_palette. morphs likewise
 * gives the slot a pass that blends its targets by morph_weights, or by the file's weights
 * while that is empty.
 *
 * diffuse_texture is optional. When set, MeshNetworkBuffer binds it to the
 * shader's diffuse slot for this slot's draw range. Slots sharing the same
 * texture share one descriptor. Slots with distinct textures require the
 * texture array path (deferred).
 */
struct MeshSlot {
    /// @brief Position of this slot in MeshNetwork::m_slots. Stable after insertion.
    uint32_t index {};

    /// @brief Logical name. Used for lookup and logging only.
    std::string name;

    /// @brief Geometry node for this slot.
    std::shared_ptr<GpuSync::MeshWriterNode> node;

    /// @brief Local-space transform relative to parent (or world if root).
    glm::mat4 local_transform { 1.0F };

    /// @brief World-space transform, recomputed each cycle from the DAG.
    glm::mat4 world_transform { 1.0F };

    /// @brief Index of the parent slot, or nullopt for a root slot.
    std::optional<uint32_t> parent_index;

    /// @brief Indices of child slots. Populated by MeshNetwork::add_slot().
    std::vector<uint32_t> child_indices;

    /// @brief Optional skin of the node's mesh, read when the buffer sets up rendering.
    std::shared_ptr<const Kakshya::MeshSkin> skin;

    /// @brief Slot indices of the skin's joints, in the skin's order, or empty.
    std::vector<uint32_t> joints;

    /// @brief The palette a skin without joint slots starts from, read when the buffer sets up rendering.
    std::vector<glm::mat4> palette;

    /// @brief Optional morph targets of the node's mesh, read when the buffer sets up rendering.
    std::shared_ptr<const Kakshya::MeshMorphTargets> morphs;

    /// @brief Weight of each morph target, read every cycle. Written by slot_sink from a motion.
    std::vector<float> morph_weights;

    /// @brief Set when local_transform or slot config changes since last upload.
    bool dirty { true };

    /// @brief Optional diffuse texture. Null means untextured. Set it with MeshNetwork::set_slot_texture so the network holds it.
    std::shared_ptr<Core::VKImage> diffuse_texture;

    /// @brief Entry of the buffer's LayerTable this slot shows. Set it with MeshNetwork::set_slot_entry.
    uint32_t entry {};

    /// @brief Whether the slot is drawn. Set dirty after a change. Its children are not affected.
    bool visible { true };

    /// @brief Optional UV sets past the first of the node's mesh, read by a layered buffer.
    std::shared_ptr<const Kakshya::MeshAssemblyVertexSets> vertex_sets;

    /// @brief Set where the node's mesh is a finer split of a coarse one, which a skin and morph targets cover.
    std::shared_ptr<const Kakshya::MeshRefinement> refinement;

    /// @brief The coarse mesh's rest vertices, with a refinement: what the skin and morph targets cover.
    std::shared_ptr<const std::vector<Kakshya::MeshVertex>> coarse_rest;

    /// @brief What a frame written to this slot goes through before it is the node's mesh. Empty writes it as given.
    std::function<Kakshya::MeshData(const Kakshya::MeshData&)> conform;
};

MF_DESCRIBE(MeshSlot)

} // namespace MayaFlux::Nodes::Network
#include "MeshSlot.describe.hpp"
