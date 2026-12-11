#include "PoseMotionAnalyzer.hpp"

#include "MayaFlux/Kinesis/Vision/VisionAssembly.hpp"

#include "MayaFlux/Kinesis/Differential.hpp"

namespace MayaFlux::Yantra {

namespace {

    using Kinesis::Vision::angle_count;
    using Kinesis::Vision::VisionAnalysis;

}

PoseMotionAnalyzer::PoseMotionAnalyzer(PoseMotionAnalyzerConfig config)
{
    set_config(std::move(config));
}

void PoseMotionAnalyzer::reset()
{
    m_people.clear();
    m_frame = {};
}

Kinesis::Vision::VisionAnalysis PoseMotionAnalyzer::analyze_motion(VisionAnalysis analysis)
{
    if (!analysis.pose) {
        return analysis;
    }
    const auto& settings = config<PoseMotionAnalyzerConfig>();
    auto& pose = *analysis.pose;

    if (pose.frame_size != m_frame) {
        m_people.clear();
        m_frame = pose.frame_size;
    }

    std::unordered_map<uint32_t, Person> seen;
    const auto people = Kinesis::Vision::vision_poses(analysis.assembly);
    pose.motion.assign(people.size(), {});
    for (size_t p = 0; p < people.size(); ++p) {
        const auto& found = *people[p];
        auto& motion = pose.motion[p];

        const auto ids = Kinesis::Vision::vision_values<uint32_t>(found, "id");
        const auto visible = Kinesis::Vision::vision_values<uint32_t>(found, "visible");
        const uint32_t id = ids.empty() ? 0U : ids.front();
        const size_t joints = found.vertices.size();
        const auto seen_at = [&](size_t joint) { return joint < visible.size() && visible[joint] != 0U; };

        Person person;
        if (auto known = m_people.extract(id)) {
            person = std::move(known.mapped());
        }

        person.joints.resize(joints);
        motion.velocity.assign(joints, std::nullopt);
        std::vector<glm::vec2> placed(joints);
        for (size_t j = 0; j < joints; ++j) {
            const glm::vec2 position { found.vertices[j].position };
            auto& channel = person.joints[j];
            placed[j] = position;
            if (!seen_at(j)) {
                channel.reset();
                continue;
            }
            if (!channel) {
                const size_t window = std::max<uint32_t>(settings.window, 1);
                channel.emplace(settings.model, window);
                for (size_t i = 0; i < window; ++i) {
                    channel->update(position, 1.0);
                }
                continue;
            }
            channel->update(position, 1.0);
            placed[j] = channel->history()[0];
            motion.velocity[j] = channel->derivative<1>();
        }

        const glm::vec2 extent { pose.frame_size };
        const size_t angles = joints == Kinesis::Vision::wholebody_joint_count
            ? Kinesis::Vision::wholebody_angle_count
            : angle_count;
        person.angles.resize(angles);
        motion.angle.assign(angles, std::nullopt);
        motion.angle_rate.assign(angles, std::nullopt);
        for (size_t a = 0; a < angles; ++a) {
            const auto& [first, middle, last] = a < angle_count
                ? Kinesis::Vision::angle_joints[a]
                : Kinesis::Vision::wholebody_angle_joints[a - angle_count];
            if (!seen_at(first) || !seen_at(middle) || !seen_at(last)) {
                person.angles[a].reset();
                continue;
            }
            const glm::vec2 u = (placed[first] - placed[middle]) * extent;
            const glm::vec2 v = (placed[last] - placed[middle]) * extent;
            if (glm::dot(u, u) == 0.0F || glm::dot(v, v) == 0.0F) {
                person.angles[a].reset();
                continue;
            }
            const float angle = Kinesis::signed_angle(u, v);
            motion.angle[a] = angle;
            if (person.angles[a]) {
                motion.angle_rate[a] = Kinesis::angular_delta(angle, *person.angles[a]);
            }
            person.angles[a] = angle;
        }

        seen.emplace(id, std::move(person));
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
