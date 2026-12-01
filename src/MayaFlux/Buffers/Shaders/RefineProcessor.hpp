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
 * @class SurfaceNormalProcessor
 * @brief Compute pass that gives deformed vertices the normals of the surface they now make.
 *
 * Added after the RefineProcessor. On every cycle the deforming pass ran, each vertex's normal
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

    std::shared_ptr<SkinProcessor> m_deformer;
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
