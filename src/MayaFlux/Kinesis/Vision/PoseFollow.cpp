#include "PoseFollow.hpp"

namespace MayaFlux::Kinesis::Vision {

namespace {

    constexpr float k_aspect = 3.0F / 4.0F;
    constexpr float k_padding = 1.25F;
    constexpr glm::vec2 k_cells { 47.0F, 63.0F };
    constexpr float k_same_person = 0.3F;
    constexpr float k_same_body = 0.7F;

    bool usable(const BoundingBox& b)
    {
        return std::isfinite(b.x) && std::isfinite(b.y) && std::isfinite(b.w) && std::isfinite(b.h)
            && b.w > 0.0F && b.h > 0.0F && b.x < 1.0F && b.y < 1.0F && b.x + b.w > 0.0F && b.y + b.h > 0.0F;
    }

    float mean_confidence(const Pose& pose)
    {
        float sum = 0.0F;
        for (const auto& joint : pose.joints) {
            sum += joint.confidence;
        }
        return sum / static_cast<float>(joint_count);
    }

}

CropRect pose_crop(const BoundingBox& box, glm::uvec2 frame)
{
    const glm::vec2 extent { frame };
    glm::vec2 size = glm::vec2(box.w, box.h) * extent;
    const glm::vec2 centre = glm::vec2(box.x, box.y) * extent + size * 0.5F;
    if (size.x > k_aspect * size.y) {
        size.y = size.x / k_aspect;
    } else {
        size.x = size.y * k_aspect;
    }
    return { .centre = centre, .size = size * k_padding };
}

glm::vec2 pose_to_frame(const CropRect& crop, glm::vec2 cell, glm::uvec2 frame)
{
    return (crop.centre - crop.size * 0.5F + cell * crop.size / k_cells) / glm::vec2(frame);
}

std::vector<BoundingBox> search_windows(glm::uvec2 frame)
{
    const float width = frame.x > 0 ? k_aspect * static_cast<float>(frame.y) / static_cast<float>(frame.x) : 1.0F;
    if (!(width > 0.0F && width < 1.0F)) {
        return { BoundingBox { .x = 0.0F, .y = 0.0F, .w = 1.0F, .h = 1.0F } };
    }
    const auto count = static_cast<size_t>(std::ceil(1.0F / width));
    std::vector<BoundingBox> windows;
    windows.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const float x = static_cast<float>(i) * (1.0F - width) / static_cast<float>(count - 1);
        windows.push_back({ .x = x, .y = 0.0F, .w = width, .h = 1.0F });
    }
    return windows;
}

std::optional<BoundingBox> joint_bounds(std::span<const Joint> joints, float margin)
{
    glm::vec2 low { std::numeric_limits<float>::max() };
    glm::vec2 high { std::numeric_limits<float>::lowest() };
    for (const auto& joint : joints) {
        if (joint.visible) {
            low = glm::min(low, joint.position);
            high = glm::max(high, joint.position);
        }
    }
    const glm::vec2 extent = high - low;
    if (!(extent.x > 0.0F && extent.y > 0.0F)) {
        return std::nullopt;
    }
    const glm::vec2 grown = extent * margin;
    return BoundingBox { .x = low.x - grown.x, .y = low.y - grown.y, .w = extent.x + 2.0F * grown.x, .h = extent.y + 2.0F * grown.y };
}

float box_overlap(const BoundingBox& a, const BoundingBox& b)
{
    if (!(a.w > 0.0F && a.h > 0.0F && b.w > 0.0F && b.h > 0.0F)) {
        return 0.0F;
    }
    const float across = std::min(a.x + a.w, b.x + b.w) - std::max(a.x, b.x);
    const float down = std::min(a.y + a.h, b.y + b.h) - std::max(a.y, b.y);
    if (across <= 0.0F || down <= 0.0F) {
        return 0.0F;
    }
    const float shared = across * down;
    return shared / (a.w * a.h + b.w * b.h - shared);
}

std::vector<PoseCandidate> PoseFollower::choose(std::span<const BoundingBox> named,
    std::span<const BoundingBox> offered, glm::uvec2 frame, uint32_t max_people)
{
    if (frame != m_frame) {
        m_previous.clear();
        m_search = 0;
        m_frame = frame;
    }

    std::vector<PoseCandidate> out;
    std::vector<bool> taken(m_previous.size(), false);
    const auto known = [&](const BoundingBox& box) {
        float best = k_same_person;
        std::optional<size_t> at;
        for (size_t i = 0; i < m_previous.size(); ++i) {
            const auto& previous = m_previous[i];
            const float overlap = std::max(box_overlap(box, previous.box),
                previous.follow ? box_overlap(box, *previous.follow) : 0.0F);
            if (!taken[i] && overlap >= best) {
                best = overlap;
                at = i;
            }
        }
        if (!at) {
            return uint32_t { 0 };
        }
        taken[*at] = true;
        return m_previous[*at].id;
    };

    for (const auto& box : named) {
        if (usable(box)) {
            out.push_back({ .box = box, .id = known(box), .named = true });
        }
    }
    if (!out.empty()) {
        return out;
    }

    for (const auto& box : offered) {
        if (out.size() < max_people && usable(box)) {
            out.push_back({ .box = box, .id = known(box) });
        }
    }
    if (!out.empty()) {
        return out;
    }

    for (const auto& previous : m_previous) {
        if (out.size() < max_people && previous.follow && usable(*previous.follow)) {
            out.push_back({ .box = *previous.follow, .id = previous.id });
        }
    }
    if (!out.empty() || max_people == 0) {
        return out;
    }

    const auto windows = search_windows(frame);
    out.push_back({ .box = windows[m_search % windows.size()] });
    ++m_search;
    return out;
}

std::vector<Pose> PoseFollower::accept(std::span<const PoseCandidate> candidates,
    std::span<const std::array<Joint, joint_count>> joints, uint32_t min_joints, float follow_margin)
{
    struct Found {
        Pose pose;
        std::optional<BoundingBox> follow;
        bool named;
    };

    std::vector<Found> found;
    for (size_t i = 0; i < candidates.size() && i < joints.size(); ++i) {
        const auto visible = std::ranges::count_if(joints[i], [](const Joint& joint) { return joint.visible; });
        if (static_cast<size_t>(visible) < min_joints) {
            continue;
        }
        Found next {
            .pose = { .id = candidates[i].id, .box = candidates[i].box, .joints = joints[i] },
            .follow = joint_bounds(joints[i], follow_margin),
            .named = candidates[i].named,
        };
        const auto twin = std::ranges::find_if(found, [&](const Found& other) {
            return !other.named && !next.named && other.follow && next.follow
                && box_overlap(*other.follow, *next.follow) > k_same_body;
        });
        if (twin == found.end()) {
            found.push_back(std::move(next));
        } else if (mean_confidence(next.pose) > mean_confidence(twin->pose)) {
            *twin = std::move(next);
        }
    }

    std::vector<Pose> out;
    out.reserve(found.size());
    m_previous.clear();
    for (auto& person : found) {
        if (person.pose.id == 0) {
            person.pose.id = ++m_last_id;
        }
        m_previous.push_back({ .id = person.pose.id, .box = person.pose.box, .follow = person.follow });
        out.push_back(person.pose);
    }
    return out;
}

void PoseFollower::reset()
{
    m_previous.clear();
    m_frame = {};
    m_search = 0;
    m_last_id = 0;
}

} // namespace MayaFlux::Kinesis::Vision
