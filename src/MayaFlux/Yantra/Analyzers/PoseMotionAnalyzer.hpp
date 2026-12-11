#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "Analyzer.hpp"
#include "MayaFlux/Kinesis/MotionChannel.hpp"
#include "MayaFlux/Kinesis/Vision/VisionInsight.hpp"

/**
 * @file PoseMotionAnalyzer.hpp
 * @brief How the people of a pose move: joint velocities, joint angles and their rates.
 */

namespace MayaFlux::Kakshya {
class MeshAssemblyContainer;
}

namespace MayaFlux::Yantra {

/**
 * @struct PoseMotionAnalyzerConfig
 * @brief Settings of PoseMotionAnalyzer, stored whole in the operation's facets.
 */
struct PoseMotionAnalyzerConfig : AnalyzerConfig {
    /** How each joint's position is smoothed before it is differentiated. */
    Kinesis::Stochastic::EstimateModel model { Kinesis::Stochastic::EstimateModel::TREND };
    /** Frames the smoothing looks back over. 1 smooths nothing. */
    uint32_t window { 5 };
    /**
     * Seconds from one frame to the next, for a finite source. 0 measures the
     * time between calls. A negative value measures no motion.
     */
    double frame_interval { 0.0 };
};

MF_DESCRIBE(PoseMotionAnalyzerConfig)

/**
 * @class PoseMotionAnalyzer
 * @brief Fills VisionAnalysis::pose motion from the people of successive frames' assemblies.
 *
 * It follows each Pose::id on its own, so it chains after PoseAnalyzer. A joint
 * that is not visible has no motion and starts again when it returns, as does
 * everyone when the frame size changes. A person's first frame has angles and
 * no velocity. Host math, a few dozen numbers a person.
 */
class PoseMotionAnalyzer
    : public Analyzer<std::shared_ptr<Kakshya::MeshAssemblyContainer>, std::shared_ptr<Kakshya::MeshAssemblyContainer>> {
public:
    using supports = Supports<PoseMotionAnalyzerConfig>;

    /** @brief A chain keeps its assembly and merges this step's facets. */
    static constexpr bool annotates = true;

    /** @brief Motion carries from one call to the next, so a grammar keeps this candidate. */
    static constexpr bool stateful = true;

    MAYAFLUX_API explicit PoseMotionAnalyzer(PoseMotionAnalyzerConfig config = {});

    [[nodiscard]] ConfigRefs configs() const override
    {
        return stored_configs(supports {});
    }

    [[nodiscard]] AnalysisType get_analysis_type() const override
    {
        return AnalysisType::SPATIAL;
    }

    /**
     * @brief @p analysis with the motion of each person of its assembly. Unchanged when it has no pose.
     */
    [[nodiscard]] MAYAFLUX_API Kinesis::Vision::VisionAnalysis analyze_motion(Kinesis::Vision::VisionAnalysis analysis);

    /** @brief Forget everyone. */
    MAYAFLUX_API void reset();

private:
    /** @brief What is carried for one person. */
    struct Person {
        std::array<std::optional<Kinesis::MotionChannel<glm::vec2>>, Kinesis::Vision::joint_count> joints;
        std::array<std::optional<float>, Kinesis::Vision::angle_count> angles;
    };

    MAYAFLUX_API output_type analyze_implementation(const input_type& input) override;

    std::unordered_map<uint32_t, Person> m_people;
    std::optional<std::chrono::steady_clock::time_point> m_last;
    glm::uvec2 m_frame {};
};

} // namespace MayaFlux::Yantra

#include "PoseMotionAnalyzer.describe.hpp"
