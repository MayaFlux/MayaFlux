#pragma once

#include "InstanceSSBOProcessor.hpp"
#include "MayaFlux/Buffers/State/StateFieldBuffer.hpp"

namespace MayaFlux::Core {
class VKImage;
}

namespace MayaFlux::Nodes::Network {
class InstanceNetwork;
}

namespace MayaFlux::Buffers {

class RenderProcessor;
class LayerTable;

/**
 * @class InstanceNetworkBuffer
 * @brief StateFieldBuffer that renders an InstanceNetwork as a single instanced draw call.
 *
 * Template geometry (from slot 0's node) is uploaded once into the vertex buffer.
 * Per-slot transforms are packed into an SSBO at binding 1 by InstanceSSBOProcessor,
 * and per-slot payloads (tint, texture index, free scalar) into one at binding 8.
 * The shader reads gl_InstanceIndex to fetch the mat4 and transform position,
 * normal, and tangent, and the payload to tint the colour. instance_count on
 * RenderProcessor is set to slot_count() each cycle.
 *
 * bind_instance_textures() gives the instances a texture array: each slot's
 * texture index picks the image its instance samples, with instance_textured.frag
 * as the default fragment shader for a triangle template.
 *
 * Topology is taken from slot 0's node. All slots must carry geometry with the
 * same topology and vertex layout for the single draw call to be correct.
 *
 * When the render config triangulates, the template is milled once and the
 * vertex shader applies each instance transform to the milled position, then
 * expands point quads and ribbons toward the viewpoint, so every instance
 * faces the view whatever its rotation. This needs a tangent attribute in the
 * template layout. Ribbon::WorldPlane in the mill spec instead holds the
 * expansion in the template plane and the instance transform rotates it.
 *
 * A template whose first slot carries a displaced refinement is displaced on the GPU, once
 * for all instances.
 *
 * Usage:
 * @code
 * auto net = std::make_shared<InstanceNetwork>();
 * // ... add slots ...
 *
 * auto buf = std::make_shared<InstanceNetworkBuffer>(net);
 * buf->setup_processors(ProcessingToken::GRAPHICS_BACKEND);
 * buf->setup_rendering({ .target_window = window });
 * @endcode
 */
class MAYAFLUX_API InstanceNetworkBuffer : public StateFieldBuffer {
public:
    explicit InstanceNetworkBuffer(
        std::shared_ptr<Nodes::Network::InstanceNetwork> network,
        float over_allocate_factor = 1.5F);

    ~InstanceNetworkBuffer() override;

    void setup_processors(ProcessingToken token) override;
    void setup_rendering(const RenderConfig& config);

    /**
     * @brief Give the instances a texture array, one image per GeometrySlot::texture index.
     * @param images Images in index order. Must be set before setup_rendering() for the
     *        pipeline to include the array; a template that is not triangles ignores it.
     *
     * The array occupies descriptor bindings from 2 up, in front of any additional
     * textures, which are bound after it.
     */
    void bind_instance_textures(std::vector<std::shared_ptr<Core::VKImage>> images);

    [[nodiscard]] bool has_instance_textures() const noexcept { return !m_instance_textures.empty(); }

    /** @brief The images bind_instance_textures() gave, in order. */
    [[nodiscard]] const std::vector<std::shared_ptr<Core::VKImage>>& get_instance_textures() const noexcept
    {
        return m_instance_textures;
    }

    /**
     * @brief Draw the instances from a LayerTable, each showing the entry in GeometrySlot::texture.
     * @param table Table to draw from. Several buffers may share one.
     *
     * Call before setup_rendering(). With a table, instance textures are not drawn.
     * Points and lines show their entry's colour, alpha mode and emission without
     * light, sampled at each source vertex's coordinates, with
     * instance_point_line_layered shaders, and lines are milled. Position 0 of an entry is its colour,
     * tinted as the instance is; an entry without one shows the tinted vertex colour.
     * The sample is used as read, so give colour images in an sRGB format.
     *
     * The default and textured fragment shaders are replaced by
     * instance_layered.frag.spv, and the lit ones by instance_layered_lit.frag.spv.
     * Any other shader named in the config is kept.
     */
    void set_layer_table(const std::shared_ptr<LayerTable>& table);

    [[nodiscard]] const std::shared_ptr<LayerTable>& get_layer_table() const noexcept
    {
        return m_layer_table;
    }

    [[nodiscard]] std::shared_ptr<InstanceSSBOProcessor> get_ssbo_processor() const
    {
        return m_ssbo_processor;
    }

    /** @brief Return the live instance network driving this buffer. */
    [[nodiscard]] std::shared_ptr<Nodes::Network::InstanceNetwork> get_network() const
    {
        return m_network;
    }

private:
    void wire_displacement();

    std::shared_ptr<Nodes::Network::InstanceNetwork> m_network;
    std::shared_ptr<InstanceSSBOProcessor> m_ssbo_processor;
    std::vector<std::shared_ptr<Core::VKImage>> m_instance_textures;
    std::shared_ptr<LayerTable> m_layer_table;

    static size_t estimate_vertex_bytes(
        const std::shared_ptr<Nodes::Network::InstanceNetwork>& network,
        float factor);
};

} // namespace MayaFlux::Buffers
