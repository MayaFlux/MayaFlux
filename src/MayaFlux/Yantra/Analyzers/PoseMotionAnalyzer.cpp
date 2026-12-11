#include "PoseMotionAnalyzer.hpp"

#include "MayaFlux/Kinesis/Vision/VisionAssembly.hpp"

#include "MayaFlux/Kinesis/Differential.hpp"

namespace MayaFlux::Yantra {

namespace {

    using Kinesis::Vision::angle_count;
    using Kinesis::Vision::joint_count;
    using Kinesis::Vision::VisionAnalysis;

}

PoseMotionAnalyzer::PoseMotionAnalyzer(PoseMotionAnalyzerConfig config)
{
    set_config(std::move(config));
}

void PoseMotionAnalyzer::reset()
{
    m_people.clear();
    m_last.reset();
    m_frame = {};
}

Kinesis::Vision::VisionAnalysis PoseMotionAnalyzer::analyze_motion(VisionAnalysis analysis)
{
    if (!analysis.pose) {
        return analysis;
    }
    const auto& settings = config<PoseMotionAnalyzerConfig>();
    auto& pose = *analysis.pose;

    const auto now = std::chrono::steady_clock::now();
    std::optional<double> elapsed;
    if (settings.frame_interval != 0.0) {
        elapsed = settings.frame_interval;
    } else if (m_last) {
        elapsed = std::chrono::duration<double>(now - *m_last).count();
    }
    m_last = now;
    const bool timed = elapsed && *elapsed > 0.0;

    if (pose.frame_size != m_frame) {
        m_people.clear();
        m_frame = pose.frame_size;
    }

    std::unordered_map<uint32_t, Person> seen;
    const auto people = Kinesis::Vision::vision_poses(analysis.assembly);
    pose.motion.assign(people.size(), {});
    for (size_t p = 0; p < people.size(); ++p) {
        const auto& found = people[p];
        auto& motion = pose.motion[p];

        Person person;
        if (auto known = m_people.extract(found.id)) {
            person = std::move(known.mapped());
        }

        std::array<glm::vec2, joint_count> placed {};
        for (size_t j = 0; j < joint_count; ++j) {
            const auto& joint = found.joints[j];
            auto& channel = person.joints[j];
            placed[j] = joint.position;
            if (!joint.visible) {
                channel.reset();
                continue;
            }
            if (!channel) {
                const size_t window = std::max<uint32_t>(settings.window, 1);
                channel.emplace(settings.model, window);
                for (size_t i = 0; i < window; ++i) {
                    channel->update(joint.position, 1.0);
                }
                continue;
            }
            if (!timed) {
                continue;
            }
            channel->update(joint.position, *elapsed);
            placed[j] = channel->history()[0];
            motion.velocity[j] = channel->derivative<1>();
        }

        const glm::vec2 extent { pose.frame_size };
        for (size_t a = 0; a < angle_count; ++a) {
            const auto& [first, middle, last] = Kinesis::Vision::angle_joints[a];
            const glm::vec2 u = (placed[first] - placed[middle]) * extent;
            const glm::vec2 v = (placed[last] - placed[middle]) * extent;
            if (!found.joints[first].visible || !found.joints[middle].visible || !found.joints[last].visible
                || glm::dot(u, u) == 0.0F || glm::dot(v, v) == 0.0F) {
                person.angles[a].reset();
                continue;
            }
            const float angle = Kinesis::signed_angle(u, v);
            motion.angle[a] = angle;
            if (person.angles[a] && timed) {
                motion.angle_rate[a] = static_cast<float>(
                    Kinesis::angular_delta(angle, *person.angles[a]) / *elapsed);
            }
            person.angles[a] = angle;
        }

        seen.emplace(found.id, std::move(person));
    }
    m_people = std::move(seen);
    return analysis;
}

PoseMotionAnalyzer::output_type PoseMotionAnalyzer::analyze_implementation(const input_type& input)
{
    output_type output = input;

    if (const auto* known = input.facets.get<VisionAnalysis>()) {
        VisionAnalysis analysis = *known;
        if (input.data) {
            analysis.assembly = input.data;
        }
        output.facets.set(analyze_motion(std::move(analysis)));
    }
    return output;
}

} // namespace MayaFlux::Yantra
