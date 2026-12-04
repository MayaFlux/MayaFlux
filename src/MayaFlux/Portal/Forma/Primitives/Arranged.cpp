#include "Arranged.hpp"

#include "MayaFlux/Portal/Forma/Context.hpp"
#include "MayaFlux/Portal/Forma/Layer.hpp"

namespace MayaFlux::Portal::Forma {

std::shared_ptr<Arranged> Arranged::leaf(Claim claim, Place place, Show show)
{
    auto node = std::make_shared<Arranged>();
    node->claim = claim;
    node->m_place = std::move(place);
    node->m_show = std::move(show);
    return node;
}

std::shared_ptr<Arranged> Arranged::group(Kinesis::BoxPartition partition, std::vector<std::shared_ptr<Arranged>> children)
{
    auto node = std::make_shared<Arranged>();
    node->m_partition = std::move(partition);
    node->children = std::move(children);
    return node;
}

std::shared_ptr<Arranged> Arranged::element(
    const std::shared_ptr<Layer>& layer, uint32_t id, Claim claim, Place place)
{
    const std::weak_ptr<Layer> weak = layer;
    std::function<void(const Kinesis::AABB2D&, glm::uvec2)> fit;
    if (!place) {
        fit = [weak, id](const Kinesis::AABB2D& box, glm::uvec2 extent) {
            const auto held = weak.lock();
            auto* target = held ? held->get(id) : nullptr;
            if (target && target->text_slice && extent.x > 0 && extent.y > 0)
                target->refit(row_pixel_dims(extent, box.min.x, box.max.x, box.height()));
        };
        place = [weak, id](const Kinesis::AABB2D& box) {
            const auto held = weak.lock();
            auto* target = held ? held->get(id) : nullptr;
            if (!target)
                return;
            target->retarget(box);
            held->set_bounds(id, box);
        };
    }

    struct Showing {
        bool shown { true };
        std::vector<std::pair<uint32_t, bool>> were;
    };

    Show show = [weak, id, state = std::make_shared<Showing>()](bool visible) {
        const auto held = weak.lock();
        if (!held || !held->get(id) || visible == state->shown)
            return;
        state->shown = visible;

        if (!visible) {
            state->were.clear();
            for (const uint32_t member : held->closure(id)) {
                if (const auto* related = held->get(member))
                    state->were.emplace_back(member, related->visible);
            }
            held->set_visible(id, false);
            return;
        }

        held->set_visible(id, true);
        for (const auto& [member, was] : state->were) {
            if (!was)
                held->set_visible(member, false);
        }
    };

    auto node = leaf(claim, std::move(place), std::move(show));
    node->m_fit = std::move(fit);
    return node;
}

std::shared_ptr<Arranged> Arranged::add(std::shared_ptr<Arranged> child)
{
    children.push_back(child);
    return child;
}

Kinesis::Extent Arranged::measure(glm::uvec2 extent) const
{
    const Kinesis::Extent own = claim.resolved(extent);
    if (!m_partition.measure)
        return own;

    std::vector<Kinesis::Extent> parts;
    for (const auto& child : children) {
        if (child && !child->hidden)
            parts.push_back(child->measure(extent));
    }

    Kinesis::Extent total = m_partition.measure(parts);
    for (int axis = 0; axis < 2; ++axis) {
        if (own.length[axis] > 0.F)
            total.length[axis] = own.length[axis];
        if (own.weight[axis] > 0.F)
            total.weight[axis] = own.weight[axis];
    }
    return total;
}

void Arranged::arrange(const Kinesis::AABB2D& area, glm::uvec2 extent)
{
    m_box = area;
    m_extent = extent;

    if (hidden) {
        conceal();
        return;
    }

    if (m_show)
        m_show(true);
    if (m_place)
        m_place(area);
    if (m_fit)
        m_fit(area, extent);

    std::vector<std::shared_ptr<Arranged>> placed;
    std::vector<Kinesis::Extent> parts;
    for (const auto& child : children) {
        if (!child)
            continue;
        if (child->hidden) {
            child->conceal();
            continue;
        }
        placed.push_back(child);
        parts.push_back(child->measure(extent));
    }

    if (placed.empty() || !m_partition.divide)
        return;

    std::vector<Kinesis::AABB2D> boxes(placed.size(), area);
    m_partition.divide(area, parts, boxes);
    for (size_t i = 0; i < placed.size(); ++i)
        placed[i]->arrange(boxes[i], extent);
}

void Arranged::rearrange()
{
    arrange(m_box, m_extent);
}

void Arranged::conceal()
{
    if (m_show)
        m_show(false);
    for (const auto& child : children) {
        if (child)
            child->conceal();
    }
}

uint32_t Arranged::follow(Surface& surface)
{
    const uint32_t anchor = surface.layer().add(Element {}.with_name("arranged").non_interactive()).id();
    surface.ctx().on_resize(anchor, [weak = weak_from_this()](uint32_t width, uint32_t height) {
        if (const auto self = weak.lock())
            self->arrange(self->m_box, { width, height });
    });
    return anchor;
}

} // namespace MayaFlux::Portal::Forma
