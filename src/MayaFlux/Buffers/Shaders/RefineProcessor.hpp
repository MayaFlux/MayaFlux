#pragma once

#include "ComputeProcessor.hpp"

#include "MayaFlux/Kinesis/Polyhedral/Normals.hpp"
#include "MayaFlux/Kinesis/Polyhedral/Subdivision.hpp"

namespace MayaFlux::Buffers {

class SkinProcessor;
class StateFieldBuffer;

/**
 * @class RefineProcessor
 * @brief Compute pass that makes a finer mesh's vertices from the deformed coarse ones.
 *
 * Added after the SkinProcessor that writes the coarse records into a state field
 * (SkinProcessor::set_output_state). On every cycle that pass ran, each finer vertex's
 * position, normal and tangent become the weighted sum of the coarse records, written into the
 * attached buffer's MeshVertex records, every other word left as the producer uploaded it.
 */
class MAYAFLUX_API RefineProcessor : public ComputeProcessor {
public:
    /**
     * @param deformer The pass that writes the coarse records.
     * @param field The state field it writes them to.
     * @param weights Each finer vertex over the coarse ones. Throws std::invalid_argument when
     *        there is none, or there is no deformer.
     */
    RefineProcessor(
        std::shared_ptr<SkinProcessor> deformer,
        std::string field,
        const Kinesis::VertexWeights& weights);

    ~RefineProcessor() override = default;

    /**
     * @brief Ask for the index of the first vertex each cycle, for a buffer whose ranges move.
     * @param source Called on the graphics thread before each dispatch. Null writes from record zero.
     */
    void set_first_vertex_source(std::function<uint32_t()> source);

protected:
    void on_attach(const std::shared_ptr<Buffer>& buffer) override;

    bool on_before_execute(
        Portal::Graphics::CommandBufferID cmd_id,
        const std::shared_ptr<VKBuffer>& buffer) override;

    void on_commands_begin(
        Portal::Graphics::CommandBufferID cmd_id,
        const std::shared_ptr<VKBuffer>& buffer) override;

    [[nodiscard]] bool waits_on_submit() const override { return false; }

    std::array<uint32_t, 3> calculate_dispatch_size(const std::shared_ptr<VKBuffer>& buffer) override;

    void collect_push_writes(
        const std::shared_ptr<VKBuffer>& buffer,
        std::vector<Portal::Graphics::PushDescriptorWrite>& writes) override;

private:
    struct PushBlock {
        uint32_t first_vertex {};
        uint32_t vertex_count {};
        uint32_t stride_words {};
        uint32_t source_stride_words {};
    };

    static_assert(sizeof(PushBlock) == 16);

    std::shared_ptr<SkinProcessor> m_deformer;
    std::string m_field;
    Kinesis::VertexWeights m_weights;
    PushBlock m_params;
    std::function<uint32_t()> m_first_source;

    std::shared_ptr<StateFieldBuffer> m_state_buffer;
    std::shared_ptr<VKBuffer> m_staging;
    std::array<uint32_t, 5> m_binding_index {};
    bool m_declared {};

    [[nodiscard]] std::string field_name(std::string_view role) const;
};

/**
 * @class DisplaceProcessor
 * @brief Compute pass that moves vertices along the surface normal by a height each.
 *
 * Added after the node's upload, and after the RefineProcessor of a deformed mesh. Every cycle
 * each vertex's position becomes that of its source record, moved by its height along the mean
 * of the source normals of the vertices that share its point. The source is the attached
 * buffer's own records on a cycle the deforming pass wrote them, and otherwise the rest
 * records kept as a state field, so a displacement never builds on itself. Only positions are
 * written: add a SurfaceNormalProcessor after it for the normals.
 */
class MAYAFLUX_API DisplaceProcessor : public ComputeProcessor {
public:
    /**
     * @param deformer The pass whose cycles leave deformed records in the buffer, or null.
     * @param tag Name that keeps this processor's state fields apart from another's on the same buffer.
     * @param around For each vertex, the vertices that share its point.
     * @param heights How far each vertex moves. Throws std::invalid_argument when there are
     *        none, or around does not cover as many vertices.
     * @param rest_vertices The undisplaced records, MeshVertex after MeshVertex.
     */
    DisplaceProcessor(
        std::shared_ptr<SkinProcessor> deformer,
        std::string tag,
        const Kinesis::VertexWeights& around,
        std::vector<float> heights,
        std::span<const uint8_t> rest_vertices);

    ~DisplaceProcessor() override = default;

    /**
     * @brief Replace the rest records, as a producer of new geometry does.
     *
     * For the thread that processes the buffer. Records of another vertex count than the heights
     * cover suspend the pass until the count fits again, so the buffer shows them as given.
     */
    void set_rest(std::span<const uint8_t> rest_vertices);

    /**
     * @brief Ask for the index of the first vertex each cycle, for a buffer whose ranges move.
     * @param source Called on the graphics thread before each dispatch. Null starts at record zero.
     */
    void set_first_vertex_source(std::function<uint32_t()> source);

    /** @brief Whether the last cycle wrote the displaced positions. For the processing thread. */
    [[nodiscard]] bool is_active() const noexcept { return m_active; }

protected:
    void on_attach(const std::shared_ptr<Buffer>& buffer) override;

    bool on_before_execute(
        Portal::Graphics::CommandBufferID cmd_id,
        const std::shared_ptr<VKBuffer>& buffer) override;

    void on_commands_begin(
        Portal::Graphics::CommandBufferID cmd_id,
        const std::shared_ptr<VKBuffer>& buffer) override;

    [[nodiscard]] bool waits_on_submit() const override { return false; }

    std::array<uint32_t, 3> calculate_dispatch_size(const std::shared_ptr<VKBuffer>& buffer) override;

    void collect_push_writes(
        const std::shared_ptr<VKBuffer>& buffer,
        std::vector<Portal::Graphics::PushDescriptorWrite>& writes) override;

private:
    struct PushBlock {
        uint32_t first_vertex {};
        uint32_t vertex_count {};
        uint32_t stride_words {};
        uint32_t source_first {};
        uint32_t source_stride_words {};
    };

    static_assert(sizeof(PushBlock) == 20);

    std::shared_ptr<SkinProcessor> m_deformer;
    std::string m_tag;
    Kinesis::VertexWeights m_around;
    std::vector<float> m_heights;
    std::vector<uint8_t> m_rest;
    PushBlock m_params;
    std::function<uint32_t()> m_first_source;

    std::shared_ptr<StateFieldBuffer> m_state_buffer;
    std::shared_ptr<VKBuffer> m_staging;
    std::array<uint32_t, 5> m_binding_index {};
    bool m_declared {};
    bool m_rest_pending {};
    bool m_rest_fits { true };
    bool m_from_deformed {};
    bool m_active {};

    [[nodiscard]] std::string field_name(std::string_view role) const;
};

/**
 * @class SurfaceNormalProcessor
 * @brief Compute pass that gives moved vertices the normals of the surface they now make.
 *
 * Added after the pass that moves them. On every cycle that pass ran, each vertex's normal
 * becomes the one Kinesis::corner_pair_normal takes from the positions in the attached buffer,
 * and its tangent is turned perpendicular to it. A vertex whose corners give no direction
 * keeps its normal.
 */
class MAYAFLUX_API SurfaceNormalProcessor : public ComputeProcessor {
public:
    /**
     * @param deformer The pass that deforms the mesh.
     * @param tag Name that keeps this processor's state fields apart from another's on the same buffer.
     * @param pairs Each vertex's corners, indexed from the first vertex. Throws
     *        std::invalid_argument when there are none, or there is no deformer.
     */
    SurfaceNormalProcessor(
        std::shared_ptr<SkinProcessor> deformer,
        std::string tag,
        const Kinesis::CornerPairs& pairs);

    /**
     * @param displacer The pass that displaces the mesh.
     * @param tag As above.
     * @param pairs As above.
     */
    SurfaceNormalProcessor(
        std::shared_ptr<DisplaceProcessor> displacer,
        std::string tag,
        const Kinesis::CornerPairs& pairs);

    ~SurfaceNormalProcessor() override = default;

    /**
     * @brief Ask for the index of the first vertex each cycle, for a buffer whose ranges move.
     * @param source Called on the graphics thread before each dispatch. Null starts at record zero.
     */
    void set_first_vertex_source(std::function<uint32_t()> source);

protected:
    void on_attach(const std::shared_ptr<Buffer>& buffer) override;

    bool on_before_execute(
        Portal::Graphics::CommandBufferID cmd_id,
        const std::shared_ptr<VKBuffer>& buffer) override;

    void on_commands_begin(
        Portal::Graphics::CommandBufferID cmd_id,
        const std::shared_ptr<VKBuffer>& buffer) override;

    [[nodiscard]] bool waits_on_submit() const override { return false; }

    std::array<uint32_t, 3> calculate_dispatch_size(const std::shared_ptr<VKBuffer>& buffer) override;

    void collect_push_writes(
        const std::shared_ptr<VKBuffer>& buffer,
        std::vector<Portal::Graphics::PushDescriptorWrite>& writes) override;

private:
    struct PushBlock {
        uint32_t first_vertex {};
        uint32_t vertex_count {};
        uint32_t stride_words {};
    };

    static_assert(sizeof(PushBlock) == 12);

    SurfaceNormalProcessor(std::function<bool()> moved, std::string tag, const Kinesis::CornerPairs& pairs);

    std::function<bool()> m_moved; ///< Whether the pass before wrote positions this cycle.
    std::string m_tag;
    Kinesis::CornerPairs m_pairs;
    PushBlock m_params;
    std::function<uint32_t()> m_first_source;

    std::shared_ptr<StateFieldBuffer> m_state_buffer;
    std::shared_ptr<VKBuffer> m_staging;
    std::array<uint32_t, 3> m_binding_index {};
    bool m_declared {};

    [[nodiscard]] std::string field_name(std::string_view role) const;
};

} // namespace MayaFlux::Buffers
