#include "Expanse.hpp"

#include "glm/vec3.hpp"

namespace MayaFlux::Nexus {

uint32_t Expanse::allocate_id()
{
    static std::atomic<uint32_t> next { 1 };
    return next.fetch_add(1, std::memory_order_relaxed);
}

ExpanseControls& Expanse::open(QuantityStore& store)
{
    return store.declare<ExpanseControls>();
}

void Expanse::evict(uint32_t fabric_id)
{
    const auto it = m_occupants_by_fabric.find(fabric_id);
    if (it == m_occupants_by_fabric.end()) {
        return;
    }

    const auto leaving = std::move(it->second);
    m_occupants_by_fabric.erase(it);
    m_out_since.erase(fabric_id);

    for (uint32_t eid : leaving) {
        leave(fabric_id, eid);
    }
}

void Expanse::evict(uint32_t fabric_id, uint32_t entity)
{
    const auto it = m_occupants_by_fabric.find(fabric_id);
    if (it == m_occupants_by_fabric.end() || it->second.erase(entity) == 0) {
        return;
    }
    if (it->second.empty()) {
        m_occupants_by_fabric.erase(it);
    }
    if (const auto out = m_out_since.find(fabric_id); out != m_out_since.end()) {
        out->second.erase(entity);
    }
    leave(fabric_id, entity);
}

void Expanse::leave(uint32_t fabric_id, uint32_t entity)
{
    if (m_on_exit)
        m_on_exit(entity);

    const CrossingContext ctx { .fabric_id = fabric_id, .entity = entity };
    for (const auto& [handle, action] : m_exits)
        action(ctx);
}

void Expanse::keep_lingering(uint32_t fabric_id, std::span<const std::pair<uint32_t, glm::vec3>> snapshot,
    const std::unordered_set<uint32_t>& prev, std::unordered_set<uint32_t>& inside)
{
    const float linger = quantity_value<float>(m_controls.linger).value_or(0.0F);
    if (linger <= 0.0F || prev.empty()) {
        m_out_since.erase(fabric_id);
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    const auto held = std::exchange(m_out_since[fabric_id], {});
    auto& out = m_out_since[fabric_id];
    for (const auto& [eid, pos] : snapshot) {
        if (!prev.contains(eid) || inside.contains(eid)) {
            continue;
        }
        const auto found = held.find(eid);
        const auto since = found == held.end() ? now : found->second;
        if (std::chrono::duration<float>(now - since).count() < linger) {
            out.emplace(eid, since);
            inside.insert(eid);
        }
    }
}

void Expanse::evaluate(uint32_t fabric_id,
    std::span<const std::pair<uint32_t, glm::vec3>> snapshot)
{
    begin_evaluate();

    auto& prev = m_occupants_by_fabric[fabric_id];

    std::unordered_set<uint32_t> inside;
    for (const auto& [eid, pos] : snapshot) {
        if (contains(pos))
            inside.insert(eid);
    }
    keep_lingering(fabric_id, snapshot, prev, inside);

    if (!m_perceptions.empty()) {
        const auto [center, radius] = reach();

        std::vector<Kinesis::QueryResult> occupants;
        occupants.reserve(inside.size());
        for (const auto& [eid, pos] : snapshot) {
            if (inside.contains(eid)) {
                const glm::vec3 offset = pos - center;
                occupants.push_back({ .id = eid, .distance_sq = glm::dot(offset, offset) });
            }
        }

        const PerceptionContext pctx { .position = center, .radius = radius, .spatial_results = occupants };
        for (const auto& [handle, perception] : m_perceptions)
            perception(pctx);
    }

    for (const auto& [eid, pos] : snapshot) {
        if (!inside.contains(eid))
            continue;

        const CrossingContext ctx { .fabric_id = fabric_id, .entity = eid, .position = pos };

        if (!prev.contains(eid)) {
            if (m_on_enter)
                m_on_enter(eid);
            for (const auto& [handle, action] : m_entries)
                action(ctx);
        }

        for (const auto& [handle, action] : m_insides)
            action(ctx);
    }

    std::unordered_map<uint32_t, glm::vec3> where;
    if (!m_exits.empty() && !prev.empty()) {
        where.reserve(snapshot.size());
        for (const auto& [eid, pos] : snapshot)
            where.emplace(eid, pos);
    }

    for (uint32_t eid : prev) {
        if (inside.contains(eid))
            continue;

        if (m_on_exit)
            m_on_exit(eid);

        if (m_exits.empty())
            continue;

        CrossingContext ctx { .fabric_id = fabric_id, .entity = eid };
        if (const auto it = where.find(eid); it != where.end())
            ctx.position = it->second;
        for (const auto& [handle, action] : m_exits)
            action(ctx);
    }

    if (inside.empty()) {
        m_occupants_by_fabric.erase(fabric_id);
    } else {
        prev = std::move(inside);
    }
}

} // namespace MayaFlux::Nexus
