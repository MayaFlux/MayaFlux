#pragma once

#include "MayaFlux/Buffers/VKBuffer.hpp"

namespace MayaFlux::Nodes::GpuSync {
class GeometryWriterNode;
}

namespace MayaFlux::Buffers {

/**
 * @class GeometryBindingsProcessor
 * @brief BufferProcessor that uploads geometry node data to GPU vertex buffers
 *
 * Manages bindings between GeometryWriterNode instances (CPU-side) and GPU
 * vertex buffers. Each frame, reads vertex data from nodes and uploads to
 * corresponding GPU buffers via staging buffers.
 *
 * Behavior:
 * - Uploads ALL bound geometries to their target vertex buffers
 * - Uploads index data to a separate Usage::INDEX VKBuffer when the node
 *   carries indices; index buffer is created lazily on first appearance.
 * - Staging buffers are created automatically for device-local targets
 *   (both vertex and index paths).
 * - If target is device-local: uses staging buffer (auto-created)
 * - If target is host-visible: direct upload (no staging)
 * - If attached buffer is one of the targets: uploads its geometry
 * - If attached buffer is NOT a target: uploads first geometry to it
 *
 * Usage:
 *   auto vertex_buffer = std::make_shared<VKBuffer>(
 *       1000 * sizeof(Vertex),
 *       VKBuffer::Usage::VERTEX_BUFFER);
 *
 *   auto processor = std::make_shared<GeometryBindingsProcessor>();
 *   processor->bind_geometry_node("particles", particle_node, vertex_buffer);
 *
 *   vertex_buffer->set_default_processor(processor);
 *   vertex_buffer->process_default();  // Uploads geometry
 */
class MAYAFLUX_API GeometryBindingsProcessor : public VKBufferProcessor {
public:
    GeometryBindingsProcessor();
    ~GeometryBindingsProcessor() override;

    /**
     * @struct GeometryBinding
     * @brief Holds GPU resources for one GeometryWriterNode binding.
     *
     * Index buffer and its staging are created lazily in bind_geometry_node()
     * when the node already carries index data, and in processing_function()
     * on the first frame that index data appears. Both are null for non-indexed
     * geometry; RenderProcessor queries has_index_buffer() before deciding
     * which draw path to use.
     */
    struct GeometryBinding {
        std::shared_ptr<Nodes::GpuSync::GeometryWriterNode> node;
        std::shared_ptr<VKBuffer> gpu_vertex_buffer;
        std::shared_ptr<VKBuffer> staging_buffer;
        std::shared_ptr<VKBuffer> gpu_index_buffer;
        std::shared_ptr<VKBuffer> index_staging_buffer;
    };

    /**
     * @brief Bind a geometry node to a GPU vertex buffer
     * @param name Logical name for this binding
     * @param node GeometryWriterNode to read vertices from
     * @param vertex_buffer GPU vertex buffer to upload to
     *
     * If vertex_buffer is device-local, a staging buffer is automatically created.
     * If vertex_buffer is host-visible, no staging is needed.
     */
    void bind_geometry_node(
        const std::string& name,
        const std::shared_ptr<Nodes::GpuSync::GeometryWriterNode>& node,
        const std::shared_ptr<VKBuffer>& vertex_buffer);

    /**
     * @brief Remove a geometry binding
     * @param name Name of binding to remove
     */
    void unbind_geometry_node(const std::string& name);

    /**
     * @brief Check if a binding exists
     * @param name Binding name
     * @return True if binding exists
     */
    [[nodiscard]] bool has_binding(const std::string& name) const;

    /**
     * @brief Get all binding names
     * @return Vector of binding names
     */
    [[nodiscard]] std::vector<std::string> get_binding_names() const;

    /**
     * @brief Get number of active bindings
     * @return Binding count
     */
    [[nodiscard]] size_t get_binding_count() const;

    /**
     * @brief Get a specific binding
     * @param name Binding name
     * @return Optional containing binding if exists
     */
    [[nodiscard]] std::optional<GeometryBinding> get_binding(const std::string& name) const;

    /**
     * @brief Supply a texture to bind on the next graphics tick.
     *
     * Mirrors FormaProcessor::set_texture. Stores the image and binding name
     * behind an atomic dirty flag; processing_function binds it to the buffer's
     * RenderProcessor on the next cycle. The descriptor slot must already exist
     * in the pipeline (declared by GeometryBuffer::setup_rendering). Calling
     * again replaces the pending binding before it is consumed.
     *
     * @param image   GPU image. nullptr clears the binding.
     * @param binding Descriptor name matching the fragment shader.
     */
    void set_texture(std::shared_ptr<Core::VKImage> image, std::string binding);

    /**
     * @brief BufferProcessor interface - uploads all bound geometries
     * @param buffer The buffer this processor is attached to
     *
     * Uploads all geometry nodes to their target vertex buffers.
     * Uses staging buffers for device-local targets.
     */
    void processing_function(const std::shared_ptr<Buffer>& buffer) override;

private:
    std::unordered_map<std::string, GeometryBinding> m_bindings;

    /**
     * @brief Upload index data for one binding, creating or growing the
     *        GPU index buffer as needed.
     * @param name    Logical binding name (for diagnostics only).
     * @param binding Binding to operate on.
     */
    void upload_index_data(const std::string& name, GeometryBinding& binding);

    struct PendingTexture {
        std::shared_ptr<Core::VKImage> image;
        std::string binding;
    };

    std::optional<PendingTexture> m_pending_texture;

    /** @brief Release and drop a texture that has not been bound. */
    void release_pending_texture();
    std::atomic_flag m_texture_dirty;
};

} // namespace MayaFlux::Buffers
