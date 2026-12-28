#pragma once

#include "ComputeProcessor.hpp"

#include "MayaFlux/Kinesis/Tendency/Tendency.hpp"

namespace MayaFlux::Buffers {

/**
 * @class SDFMeshProcessor
 * @brief ComputeProcessor that dispatches mc_emit.comp directly into the
 *        owning VKBuffer (Usage::VERTEX), bypassing all CPU readback.
 *
 * Binding layout (matches mc_emit.comp):
 *   set=0, binding=0  SDF corner grid        STORAGE (host-visible, written each dirty frame)
 *   set=0, binding=1  Edge table             STORAGE (uploaded once at init)
 *   set=0, binding=2  Tri table              STORAGE (uploaded once at init)
 *   set=0, binding=3  Vertex output          STORAGE (the VKBuffer this processor is attached to)
 *   set=0, binding=4  Atomic vertex counter  STORAGE (host-visible, read back after dispatch)
 *
 * The SDF grid is evaluated on CPU via a parallel for_each into the grid
 * buffer's mapped pointer each dirty frame. No staging or upload call is
 * needed: the buffer is eHostVisible | eHostCoherent.
 *
 * After dispatch, the counter buffer's mapped pointer is read to obtain the
 * actual vertex count, which is forwarded to the owner via the callback
 * supplied at construction.
 *
 * Dirtiness is managed by the owner. on_before_execute returns false when
 * not dirty, suppressing dispatch for that frame.
 */
class MAYAFLUX_API SDFMeshProcessor : public ComputeProcessor {
public:
    /**
     * @param field      SpatialField evaluated on CPU each dirty frame.
     * @param bounds_min World-space minimum corner.
     * @param bounds_max World-space maximum corner.
     * @param res_x      Cell count along X (minimum 1).
     * @param res_y      Cell count along Y (minimum 1).
     * @param res_z      Cell count along Z (minimum 1).
     * @param iso_level  Isosurface threshold.
     */
    SDFMeshProcessor(
        Kinesis::SpatialField field,
        const glm::vec3& bounds_min,
        const glm::vec3& bounds_max,
        uint32_t res_x,
        uint32_t res_y,
        uint32_t res_z,
        float iso_level);

    /**
     * @brief Construct in GPU-field mode with externally owned buffers.
     *
     * @p grid_buf and @p counter_buf are owned by SdfPrepProcessor and
     * pre-zeroed before this processor runs.  evaluate_grid() is never
     * called in this mode.
     *
     * @param grid_buf    Corner grid buffer written by SdfFieldProcessor.
     * @param counter_buf Atomic vertex counter buffer, zeroed by SdfPrepProcessor.
     * @param bounds_min  World-space minimum corner.
     * @param bounds_max  World-space maximum corner.
     * @param res_x       Cell count along X.
     * @param res_y       Cell count along Y.
     * @param res_z       Cell count along Z.
     * @param iso_level   Isosurface threshold.
     */
    SDFMeshProcessor(
        std::shared_ptr<VKBuffer> grid_buf,
        std::shared_ptr<VKBuffer> counter_buf,
        const glm::vec3& bounds_min,
        const glm::vec3& bounds_max,
        uint32_t res_x,
        uint32_t res_y,
        uint32_t res_z,
        float iso_level);

    ~SDFMeshProcessor() override = default;

    /** @brief Replace the scalar field and mark dirty. */
    void set_field(Kinesis::SpatialField field);

    /** @brief Replace the evaluation volume and mark dirty. */
    void set_bounds(const glm::vec3& bounds_min, const glm::vec3& bounds_max);

    /**
     * @brief Replace the grid resolution and mark dirty.
     *
     * Recreates and rebinds the grid and counter in CPU-field mode.
     */
    void set_resolution(uint32_t res_x, uint32_t res_y, uint32_t res_z);

    /** @brief Replace the shared grid and counter in GPU-field mode. */
    void set_external_buffers(std::shared_ptr<VKBuffer> grid_buf,
        std::shared_ptr<VKBuffer> counter_buf);

    /** @brief Replace the iso_level threshold and mark dirty. */
    void set_iso_level(float iso_level);

    /** @brief Force a re-dispatch on the next frame. */
    void set_dirty() { m_dirty = true; }

    [[nodiscard]] bool is_dirty() const { return m_dirty; }

    /**
     * @brief Color each triangle by the dominant axis of its surface normal.
     * @param x Color for surfaces facing along X.
     * @param y Color for surfaces facing along Y.
     * @param z Color for surfaces facing along Z.
     *
     * Selection is a hard choice rather than a blend, so the surface
     * resolves into flat regions that switch as the geometry turns.
     * Three identical colors give a flat surface, which is what the
     * default reproduces. Takes effect next cycle.
     */
    void set_axis_palette(const glm::vec3& x, const glm::vec3& y, const glm::vec3& z);

    /** @brief The three axis colors currently written into vertex color. */
    [[nodiscard]] const std::array<glm::vec3, 3>& get_axis_palette() const { return m_palette; }

    /**
     * @brief Atomic vertex counter buffer, host-visible in both construction
     *        modes: owned and zeroed here when this processor evaluates its
     *        own field, or owned by SDFPrepProcessor and passed in for the
     *        GPU-field construction mode. Read via get_mapped_ptr() for the
     *        true live vertex count after a dispatch, which is the count a
     *        readback of the owning VKBuffer must be sized to rather than
     *        the buffer's own worst-case allocated capacity.
     */
    [[nodiscard]] std::shared_ptr<VKBuffer> counter_buf() const { return m_counter_buf; }

    /** @brief Vertices the last dispatch extracted, as the draw uses them. Never waits. Nothing before the first. */
    [[nodiscard]] std::optional<uint32_t> extracted_vertex_count() const { return m_extracted; }

    /**
     * @brief The live vertex count the most recent dispatch produced.
     *
     * Read from counter_buf()'s host mapping with no transfer. The owning
     * buffer's allocation is worst-case capacity, not this count.
     *
     * @return The count, or nullopt when the counter buffer is not allocated and mapped.
     */
    [[nodiscard]] std::optional<uint32_t> live_vertex_count() const;

protected:
    void on_attach(const std::shared_ptr<Buffer>& buffer) override;
    void on_descriptors_created() override;
    bool on_before_execute(
        Portal::Graphics::CommandBufferID cmd_id,
        const std::shared_ptr<VKBuffer>& buffer) override;
    void on_after_execute(
        Portal::Graphics::CommandBufferID cmd_id,
        const std::shared_ptr<VKBuffer>& buffer) override;

private:
    Kinesis::SpatialField m_field;
    glm::vec3 m_bounds_min;
    glm::vec3 m_bounds_max;
    uint32_t m_res_x;
    uint32_t m_res_y;
    uint32_t m_res_z;
    float m_iso_level;
    bool m_dirty { true };
    bool m_empty_suppressed {}; ///< Set while this processor suppresses the draw of an empty surface.
    bool m_owns_buffers { true }; ///< false in GPU-field mode; buffers owned by SdfPrepProcessor.
    std::array<glm::vec3, 3> m_palette { glm::vec3(1.0F), glm::vec3(1.0F), glm::vec3(1.0F) };

    std::shared_ptr<VKBuffer> m_grid_buf;
    std::shared_ptr<VKBuffer> m_edge_buf;
    std::shared_ptr<VKBuffer> m_tri_buf;
    std::shared_ptr<VKBuffer> m_counter_buf;
    std::optional<uint32_t> m_extracted;

    struct McPC {
        glm::vec3 bounds_min;
        float iso_level;
        glm::vec3 step;
        uint32_t res_x;
        uint32_t res_y;
        uint32_t res_z;
        uint32_t _pad {};
        alignas(16) glm::vec4 palette[3] {}; ///< Axis-selected vertex colors, X then Y then Z.
    };
    static_assert(sizeof(McPC) % 16 == 0);

    void rebuild_owned_buffers();
    void evaluate_grid();
    void rebuild_lookup_buffers();

    [[nodiscard]] uint32_t corner_count() const noexcept
    {
        return (m_res_x + 1) * (m_res_y + 1) * (m_res_z + 1);
    }

    [[nodiscard]] uint32_t voxel_count() const noexcept
    {
        return m_res_x * m_res_y * m_res_z;
    }

    [[nodiscard]] uint32_t worst_case_vertices() const noexcept
    {
        return voxel_count() * 15U;
    }
};

} // namespace MayaFlux::Buffers
