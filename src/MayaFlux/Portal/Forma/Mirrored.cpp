#include "Mirrored.hpp"

#include "Layer.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    void give_keys(AccessorTree& tree)
    {
        for (auto& value : tree.values) {
            if (!value.key)
                value.key = &value;
        }
        for (auto& subtree : tree.trees)
            give_keys(subtree);
    }

    void collect(const AccessorTree& tree, std::vector<const Accessor*>& out)
    {
        for (const auto& value : tree.values)
            out.push_back(&value);
        for (const auto& subtree : tree.trees)
            collect(subtree, out);
    }

}

std::shared_ptr<Mirrored> Bridge::mirror(AccessorTree tree)
{
    std::shared_ptr<Mirrored> made(new Mirrored(*this, std::move(tree)));

    auto& layer = *loose_layer();
    const uint32_t id = m_next_loose++;
    made->m_tick = { layer.weak_from_this(), id };
    spawn_sync(layer, id, [weak = std::weak_ptr<Mirrored>(made)] {
        if (const auto held = weak.lock())
            held->update();
    });
    return made;
}

const std::shared_ptr<Layer>& Bridge::loose_layer()
{
    if (!m_loose)
        m_loose = std::make_shared<Layer>();
    return m_loose;
}

Mirrored::Mirrored(Bridge& bridge, AccessorTree tree)
    : m_bridge(&bridge)
    , m_alive(bridge.alive())
    , m_tree(std::move(tree))
{
    give_keys(m_tree);
}

Mirrored::~Mirrored()
{
    close();
}

void Mirrored::update()
{
    if (m_closed)
        return;

    follow(m_tree);
    m_tree.refresh();
}

void Mirrored::follow(AccessorTree& tree)
{
    if (tree.stale && tree.stale()) {
        std::vector<const Accessor*> gone;
        collect(tree, gone);
        for (const Accessor* accessor : gone) {
            if (const auto found = m_values.find(accessor); found != m_values.end()) {
                m_bridge->unbind(found->second.ref);
                m_values.erase(found);
            }
        }

        if (tree.remake) {
            AccessorTree again = tree.remake();
            again.name = tree.name;
            again.key = tree.key;
            tree = std::move(again);
            give_keys(tree);
        }
        if (m_reshaped)
            m_reshaped(tree);
        return;
    }

    for (size_t i = 0; i < tree.trees.size(); ++i)
        follow(tree.trees[i]);
}

bool Mirrored::enter(const Accessor& accessor, const std::any& value)
{
    if (!value.has_value() || !accessor.writable() || !holds(accessor))
        return false;

    if (const auto found = m_values.find(&accessor); found != m_values.end())
        return found->second.offer(value);

    return accessor.assign(value);
}

bool Mirrored::holds(const Accessor& accessor) const
{
    if (m_closed)
        return false;

    std::vector<const Accessor*> all;
    collect(m_tree, all);
    return std::ranges::find(all, &accessor) != all.end();
}

void Mirrored::close()
{
    if (m_closed)
        return;
    m_closed = true;

    if (!m_alive.expired()) {
        for (const auto& [accessor, value] : m_values)
            m_bridge->unbind(value.ref);
        m_bridge->unbind(m_tick);
    }
    m_values.clear();
    m_tree.release();
}

} // namespace MayaFlux::Portal::Forma
