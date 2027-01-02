#include "PoseFollow.hpp"

#include "VisionAssembly.hpp"

#include "MayaFlux/Kinesis/Morphology.hpp"

namespace MayaFlux::Kinesis::Vision {

namespace {

    constexpr float k_aspect = 3.0F / 4.0F;
    constexpr float k_padding = 1.25F;
    constexpr glm::vec2 k_cells { 47.0F, 63.0F };
    constexpr float k_same_person = 0.3F;
    constexpr float k_same_body = 0.7F;

    bool usable(const AABB2D& b)
    {
        return std::isfinite(b.min.x) && std::isfinite(b.min.y) && std::isfinite(b.max.x) && std::isfinite(b.max.y)
            && b.width() > 0.0F && b.height() > 0.0F && b.min.x < 1.0F && b.min.y < 1.0F && b.max.x > 0.0F && b.max.y > 0.0F;
    }

    /** @brief Whether so many of the joints every pose has are visible, one of them below the face. None needed is always held. */
    bool holds_somebody(const Kakshya::SpatialData& person, uint32_t min_joints)
    {
        if (min_joints == 0) {
            return true;
        }
        const auto visible = vision_values<uint32_t>(person, "visible");
        const auto body = visible.first(std::min(visible.size(), joint_count));
        const auto seen = [](uint32_t flag) { return flag != 0U; };
        return std::cmp_greater_equal(std::ranges::count_if(body, seen), min_joints)
            && std::ranges::any_of(body | std::views::drop(face_joint_count), seen);
    }

    float mean_confidence(const Kakshya::SpatialData& person)
    {
        const size_t body = std::min(person.vertices.size(), joint_count);
        float sum = 0.0F;
        for (size_t i = 0; i < body; ++i) {
            sum += person.vertices[i].scalar;
        }
        return body == 0 ? 0.0F : sum / static_cast<float>(body);
    }

}

CropRect pose_crop(const AABB2D& box, glm::uvec2 frame)
{
    const glm::vec2 extent { frame };
    glm::vec2 size = glm::vec2(box.width(), box.height()) * extent;
    const glm::vec2 centre = box.min * extent + size * 0.5F;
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

std::vector<AABB2D> search_windows(glm::uvec2 frame)
{
    const float width = frame.x > 0 ? k_aspect * static_cast<float>(frame.y) / static_cast<float>(frame.x) : 1.0F;
    if (!(width > 0.0F && width < 1.0F)) {
        return { AABB2D { .min = { 0.0F, 0.0F }, .max = { 1.0F, 1.0F } } };
    }
    const auto count = static_cast<size_t>(std::ceil(1.0F / width));
    std::vector<AABB2D> windows;
    windows.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const float x = static_cast<float>(i) * (1.0F - width) / static_cast<float>(count - 1);
        windows.push_back({ .min = { x, 0.0F }, .max = { x + width, 1.0F } });
    }
    return windows;
}

std::optional<AABB2D> joint_bounds(const Kakshya::SpatialData& person, float margin)
{
    const auto visible = vision_values<uint32_t>(person, "visible");
    std::vector<glm::vec2> seen;
    seen.reserve(person.vertices.size());
    for (size_t i = 0; i < person.vertices.size() && i < visible.size(); ++i) {
        if (visible[i] != 0U) {
            seen.emplace_back(person.vertices[i].position);
        }
    }
    const auto box = aabb(std::span<const glm::vec2>(seen));
    const glm::vec2 extent = box.max - box.min;
    if (!(extent.x > 0.0F && extent.y > 0.0F)) {
        return std::nullopt;
    }
    const glm::vec2 grown = extent * margin;
    return AABB2D { .min = box.min - grown, .max = box.max + grown };
}

std::vector<PoseCandidate> PoseFollower::choose(std::span<const AABB2D> named,
    std::span<const AABB2D> offered, glm::uvec2 frame, uint32_t max_people)
{
    if (frame != m_frame) {
        m_previous.clear();
        m_search = 0;
        m_frame = frame;
    }

    std::vector<PoseCandidate> out;
    std::vector<bool> taken(m_previous.size(), false);
    const auto known = [&](const AABB2D& box) {
        float best = k_same_person;
        std::optional<size_t> at;
        for (size_t i = 0; i < m_previous.size(); ++i) {
            const auto& previous = m_previous[i];
            const float overlap = std::max(box.intersection_over_union(previous.box),
                previous.follow ? box.intersection_over_union(*previous.follow) : 0.0F);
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

std::vector<Kakshya::SpatialData> PoseFollower::accept(std::span<const PoseCandidate> candidates,
    std::span<const Kakshya::SpatialData> joints, uint32_t min_joints, float follow_margin)
{
    struct Found {
        Kakshya::SpatialData person;
        AABB2D box;
        uint32_t id;
        std::optional<AABB2D> follow;
        bool named;
    };

    std::vector<Found> found;
    for (size_t i = 0; i < candidates.size() && i < joints.size(); ++i) {
        if (!holds_somebody(joints[i], min_joints)) {
            continue;
        }
        Found next {
            .person = joints[i],
            .box = candidates[i].box,
            .id = candidates[i].id,
            .follow = joint_bounds(joints[i], follow_margin),
            .named = candidates[i].named,
        };
        const auto twin = std::ranges::find_if(found, [&](const Found& other) {
            return !other.named && !next.named && other.follow && next.follow
                && other.follow->intersection_over_union(*next.follow) > k_same_body;
        });
        if (twin == found.end()) {
            found.push_back(std::move(next));
        } else if (mean_confidence(next.person) > mean_confidence(twin->person)) {
            *twin = std::move(next);
        }
    }

    std::vector<Kakshya::SpatialData> out;
    out.reserve(found.size());
    m_previous.clear();
    for (auto& entry : found) {
        if (entry.id == 0) {
            entry.id = ++m_last_id;
        }
        m_previous.push_back({ .id = entry.id, .box = entry.box, .follow = entry.follow });
        set_person(entry.person, entry.id, entry.box);
        out.push_back(std::move(entry.person));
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
