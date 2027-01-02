#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "Analyzer.hpp"
#include "MayaFlux/Kinesis/Vision/PoseFollow.hpp"
#include "MayaFlux/Kinesis/Vision/VisionInsight.hpp"
#include "MayaFlux/Yantra/Executors/TextureExecutionContext.hpp"
#include "MayaFlux/Yantra/Inference/Models/VitPoseModel.hpp"

/**
 * @file PoseAnalyzer.hpp
 * @brief Body pose of the people in a frame, as a Vision operation that adds to a VisionAnalysis.
 */

namespace MayaFlux::Kakshya {
class MeshAssemblyContainer;
}

namespace MayaFlux::Yantra {

/**
 * @struct PoseAnalyzerConfig
 * @brief Settings of PoseAnalyzer, stored whole in the operation's facets.
 *
 * A person's box is taken from the first of these that has one: boxes, which the
 * caller names; with from_analysis, what the analysis so far found; the people
 * followed from the last frame; and otherwise a search that covers the frame
 * with upright windows, one each frame. The search follows one person: for more,
 * name boxes or take them from the analysis.
 */
struct PoseAnalyzerConfig : AnalyzerConfig {
    /** Network weights, read on the first run. */
    std::string weights_path { "data/tensors/vitpose_plus_small/vitpose_plus_small.safetensors" };
    /**
     * The whole body head, read with the weights on the first run. Empty finds the 17 body joints of a
     * person; the vitpose_plus_small_wholebody asset's .pth finds 133, with feet, face and hands. Its
     * body joints come from the network's whole body expert, not the one the 17 come from.
     */
    std::string wholebody_head_path;
    /** Boxes to read, normalised, every one of them each frame. */
    std::vector<Kinesis::AABB2D> boxes;
    /** Take boxes from the incoming analysis: find_elements, largest first, else the bounds of track_objects. */
    bool from_analysis { false };
    /** Most people taken from the analysis or followed. Named boxes all run. */
    uint32_t max_people { 1 };
    /** Least confidence at which a joint is visible. */
    float min_confidence { 0.3F };
    /** Visible joints a box needs to hold a person, at least one of them below the face. 0 takes every box. */
    uint32_t min_joints { 4 };
    /** Growth of a person's joint bounds, on each side, for the next frame's box. */
    float follow_margin { 0.1F };
    /** Layer of a texture container the operation path analyzes when the analysis names none. */
    size_t frame_index { 0 };
};

MF_DESCRIBE(PoseAnalyzerConfig)

/**
 * @class PoseAnalyzer
 * @brief Cuts each person out of the frame, runs VitPoseModel on them, adds them to
 *        VisionAnalysis::assembly and sets VisionAnalysis::pose.
 *
 * As an operation it takes the assembly as data and answers a new one holding
 * the same things with the people added, so it chains after VisionAnalyzer and
 * before VisionExtractor. The frame is the Datum's signal container, which
 * TextureContainer::holding makes of an image. On its own it takes a Datum with no assembly. The
 * model records on the compute queue, apart from rendering; the crop is cut on
 * the graphics queue and handed over on the device.
 */
class PoseAnalyzer
    : public Analyzer<std::shared_ptr<Kakshya::MeshAssemblyContainer>, std::shared_ptr<Kakshya::MeshAssemblyContainer>> {
public:
    using supports = Supports<PoseAnalyzerConfig>;

    /** @brief Runs on the GPU through Vulkan compute. */
    static constexpr Target target = targets::vulkan;

    /** @brief People are followed between calls, so a grammar keeps this candidate. */
    static constexpr bool stateful = true;

    MAYAFLUX_API explicit PoseAnalyzer(PoseAnalyzerConfig config = {});
    MAYAFLUX_API ~PoseAnalyzer() override;

    PoseAnalyzer(const PoseAnalyzer&) = delete;
    PoseAnalyzer& operator=(const PoseAnalyzer&) = delete;

    [[nodiscard]] ConfigRefs configs() const override
    {
        return stored_configs(supports {});
    }

    [[nodiscard]] AnalysisType get_analysis_type() const override
    {
        return AnalysisType::SPATIAL;
    }

    /**
     * @brief Find the people in @p image and wait for the answer.
     * @param image The frame. Null returns @p analysis as given.
     * @param analysis What is already known of the frame.
     * @return @p analysis with the people in a new assembly, replacing any it had, and pose set.
     * @throws std::runtime_error When the weights are not there.
     */
    [[nodiscard]] MAYAFLUX_API Kinesis::Vision::VisionAnalysis analyze_pose(const std::shared_ptr<Core::VKImage>& image,
        Kinesis::Vision::VisionAnalysis analysis = {});

    /**
     * @brief As analyze_pose, without waiting.
     *
     * The first call cuts the crops and submits. Later calls poll and ignore
     * their arguments until the run completes. The very first run also reads
     * the weights and uploads them before returning.
     *
     * @return Nothing while the model runs, then the analysis the run was given, as analyze_pose answers it.
     * @throws std::runtime_error When the weights are not there.
     */
    [[nodiscard]] MAYAFLUX_API std::optional<Kinesis::Vision::VisionAnalysis> advance(const std::shared_ptr<Core::VKImage>& image,
        const Kinesis::Vision::VisionAnalysis& analysis = {});

    /** @brief True while a run advance() started has not completed. */
    [[nodiscard]] bool busy() const { return m_pending.has_value(); }

    /** @brief Wait out and drop a run in flight, and go on following whom it followed. */
    MAYAFLUX_API void abandon();

    /** @brief Wait out and drop a run in flight, and forget everyone followed. */
    MAYAFLUX_API void reset();

private:
    /** @brief What one run was started with, kept until its joints are read. */
    struct Run {
        Kinesis::Vision::VisionAnalysis analysis;
        std::vector<Kinesis::Vision::PoseCandidate> candidates;
        std::vector<Kinesis::Vision::CropRect> crops;
        PoseAnalyzerConfig settings;
        glm::uvec2 frame {};
    };

    MAYAFLUX_API output_type analyze_implementation(const input_type& input) override;

    /** @brief Choose the boxes of @p image, cut them out and submit them. */
    MAYAFLUX_API void start(const std::shared_ptr<Core::VKImage>& image, Kinesis::Vision::VisionAnalysis analysis);

    /** @brief Read the joints of the completed run and give its analysis. */
    [[nodiscard]] MAYAFLUX_API Kinesis::Vision::VisionAnalysis finish();

    std::unique_ptr<VitPoseModel> m_model;
    std::shared_ptr<GpuDispatchRecorder> m_crop_recording;
    std::shared_ptr<TextureExecutionContext> m_crop;
    Kinesis::Vision::PoseFollower m_follower;
    std::optional<Run> m_pending;
};

} // namespace MayaFlux::Yantra

#include "PoseAnalyzer.describe.hpp"
