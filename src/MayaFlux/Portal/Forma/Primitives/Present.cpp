#include "Present.hpp"

#include "Collapsible.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Portal/Forma/Context.hpp"
#include "MayaFlux/Portal/Forma/Internal/TextSlice.hpp"
#include "MayaFlux/Portal/Text/TextRun.hpp"
#include "MayaFlux/Portal/Forma/Layer.hpp"
#include "MayaFlux/Portal/Text/InkPress.hpp"
#include "MayaFlux/Portal/Text/TypeFaceFoundry.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    constexpr float k_row_padding = 8.F;
    constexpr float k_row_fallback = 24.F;
    constexpr glm::vec4 k_action_fill { 0.2F, 0.23F, 0.31F, 1.F };
    constexpr glm::vec4 k_ready_text { 0.9F, 0.9F, 0.92F, 1.F };
    constexpr glm::vec4 k_idle_text { 0.5F, 0.5F, 0.55F, 1.F };

    Portal::Text::PressParams row_params(glm::uvec2 dims)
    {
        return {
            .color = { 0.9F, 0.9F, 0.92F, 1.F },
            .background = { 0.15F, 0.15F, 0.16F, 1.F },
            .render_bounds = dims,
            .budget_h = dims.y,
        };
    }

    float font_row_pixels()
    {
        const auto* atlas = Portal::Text::TypeFaceFoundry::instance().get_default_glyph_atlas();
        return atlas ? static_cast<float>(atlas->pixel_size()) + k_row_padding : k_row_fallback;
    }

}

std::shared_ptr<Presented> present(AccessorTree tree, Surface& surface, PresentOptions options)
{
    if (!internal::atelier().is_initialized()) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Forma::present: Portal::Forma is not running");
        return nullptr;
    }

    std::shared_ptr<Presented> view(new Presented(surface, std::move(options)));
    view->m_values = internal::atelier().bridge().mirror(std::move(tree));
    view->build();
    return view;
}

Presented::Presented(Surface surface, PresentOptions options)
    : m_surface(std::move(surface))
    , m_options(std::move(options))
    , m_row_pixels(m_options.row_pixels > 0.F ? m_options.row_pixels : font_row_pixels())
{
}

Bridge& Presented::bridge()
{
    return internal::atelier().bridge();
}

void Presented::build()
{
    m_anchor = m_surface.layer().add(Element {}.with_name("presented").non_interactive()).id();
    m_values->tree().refresh();
    m_root = build_tree(m_values->tree(), 0, nullptr, m_anchor);

    m_surface.ctx().on_resize(m_anchor, [weak = weak_from_this()](uint32_t width, uint32_t height) {
        if (const auto view = weak.lock(); view && !view->m_closed)
            view->m_root->arrange(view->m_options.area, { width, height });
    });
    arrange(m_options.area);

    m_values->on_reshape([weak = weak_from_this()](AccessorTree& changed) {
        if (const auto view = weak.lock())
            view->rebuild(changed);
    });
    bridge().spawn_sync(m_surface.layer(), m_anchor, [self = shared_from_this()] { self->tick(); });
}

std::shared_ptr<Arranged> Presented::build_tree(AccessorTree& tree, uint32_t depth,
    const std::shared_ptr<Arranged>& parent, uint32_t owner, std::optional<bool> was_open)
{
    const bool open = was_open.value_or(m_options.open ? m_options.open(tree, depth) : depth == 0);
    const auto extent = m_surface.extent();
    const float height = m_row_pixels * 2.F / static_cast<float>(std::max(extent.y, 1U));

    auto header = std::make_shared<Collapsible>();
    LayoutCursor cursor(m_options.area.max.y, m_options.area.min.x, m_options.area.max.x);
    header->initially_open(open)
        .label(tree.name.empty() ? "values" : tree.name)
        .place(internal::atelier().batch_slice(m_surface, Graphics::PrimitiveTopology::TRIANGLE_LIST),
            m_surface, cursor, height);

    const uint32_t id = header->header_id;
    m_surface.layer().own(owner, id);

    auto body = Arranged::group(column());
    body->claim.share = { 1.F, 0.F };
    auto indent = Arranged::leaf({ .pixels = { m_options.indent_pixels, 0.F } }, {});
    auto folding = Arranged::group(Forma::row(), { indent, body });
    folding->hidden = !open;

    auto title = Arranged::element(m_surface.layer_ptr(), id, { .pixels = { 0.F, m_row_pixels } },
        [header](const Kinesis::AABB2D& box) { header->reposition(box); });
    auto node = Arranged::group(column(), { title, folding });

    m_branches.push_back(
        { .tree = &tree, .header = id, .owner = owner, .depth = depth, .node = node, .parent = parent, .title = header });

    for (auto& accessor : tree.values) {
        m_owner = id;
        body->add(build_row(accessor));
    }
    for (auto& action : tree.actions) {
        m_owner = id;
        body->add(build_action(action));
    }
    for (auto& subtree : tree.trees)
        body->add(build_tree(subtree, depth + 1, body, id));
    m_owner = 0;

    surface().ctx().subscribe(id,
        [] {
            Vruta::WindowEventFilter pressing(Core::WindowEventType::MOUSE_BUTTON_PRESSED);
            pressing.button = IO::MouseButtons::Left;
            return pressing;
        }(),
        [weak = weak_from_this(), wrapped = std::weak_ptr<Arranged>(folding), state = header->open](
            uint32_t, const Core::WindowEvent&, glm::vec2) {
            const auto view = weak.lock();
            const auto section = wrapped.lock();
            if (!view || !section || view->m_closed)
                return;
            section->hidden = !state->value;
            view->m_root->rearrange();
        });

    return node;
}

void Presented::rebuild(AccessorTree& tree)
{
    if (m_closed)
        return;

    const auto found = std::ranges::find(m_branches, &tree, &Branch::tree);
    if (found == m_branches.end())
        return;

    const Branch old = *found;
    const bool open = old.title->open->value;

    m_surface.destroy(old.header);
    std::erase_if(m_rows, [&](const Row& row) { return !m_surface.layer().get(row.id); });
    std::erase_if(m_actions, [&](const ActionRow& row) { return !m_surface.layer().get(row.id); });
    std::erase_if(m_branches, [&](const Branch& branch) { return !m_surface.layer().get(branch.header); });

    auto node = build_tree(tree, old.depth, old.parent, old.owner, open);
    if (old.parent)
        std::ranges::replace(old.parent->children, old.node, node);
    else
        m_root = node;

    m_values->tree().refresh();
    arrange(m_options.area);
    tick();
}

std::shared_ptr<Arranged> Presented::build_row(Accessor& accessor)
{
    const Kinesis::AABB2D first { .min = { m_options.area.min.x, m_options.area.max.y - 0.1F }, .max = m_options.area.max };

    auto element = Element {}
                       .with_name(accessor.name)
                       .with_bounds(first)
                       .with_buffer(internal::atelier().batch_slice(m_surface, Graphics::PrimitiveTopology::TRIANGLE_LIST))
                       .with_text(accessor.name, row_params({ 64, static_cast<uint32_t>(m_row_pixels) }), first);
    element.interactive = false;
    const uint32_t id = m_surface.layer().add(element).id();
    m_rows.push_back({ .accessor = &accessor, .id = id });
    adopt(id);

    std::vector<Editor> editors;
    if (m_options.editors && accessor.writable())
        editors = m_options.editors(accessor);

    auto line = Arranged::group(Forma::row(),
        { Arranged::element(m_surface.layer_ptr(), id,
            { .pixels = { 0.F, m_row_pixels }, .share = { editors.empty() ? 1.F : m_options.label_share, 0.F } }) });

    if (!editors.empty()) {
        const float each = (1.F - m_options.label_share) / static_cast<float>(editors.size());
        for (const auto& editor : editors) {
            if (!editor.place)
                continue;
            if (auto node = editor.place(*this, accessor)) {
                node->claim.share = { each, 0.F };
                line->add(std::move(node));
            }
        }
    }
    return line;
}

std::shared_ptr<Arranged> Presented::build_action(AccessorAction& action)
{
    const Kinesis::AABB2D first { .min = { m_options.area.min.x, m_options.area.max.y - 0.1F }, .max = m_options.area.max };

    auto params = row_params({ 64, static_cast<uint32_t>(m_row_pixels) });
    params.background = k_action_fill;
    auto element = Element {}
                       .with_name(action.name)
                       .with_bounds(first)
                       .with_buffer(internal::atelier().batch_slice(m_surface, Graphics::PrimitiveTopology::TRIANGLE_LIST))
                       .with_text(action.name, params, first);
    const uint32_t id = m_surface.layer().add(element).id();
    m_actions.push_back({ .action = &action, .id = id });
    adopt(id);

    surface().ctx().on_press(id, IO::MouseButtons::Left,
        [weak = weak_from_this(), target = &action](uint32_t, glm::vec2) {
            if (const auto view = weak.lock(); view && !view->m_closed)
                static_cast<void>(target->run());
        });

    return Arranged::element(m_surface.layer_ptr(), id, { .pixels = { 0.F, m_row_pixels }, .share = { 1.F, 0.F } });
}

void Presented::tick()
{
    if (m_closed)
        return;

    std::erase_if(m_watched, [this](const auto& watched) { return !m_surface.layer().get(watched.first); });
    for (size_t i = 0; i < m_watched.size(); ++i)
        m_watched[i].second();

    for (auto& row : m_actions) {
        auto* element = m_surface.layer().get(row.id);
        if (!element || !element->visible || !element->text_slice || row.ready == row.action->ready())
            continue;

        row.ready = !row.ready;
        auto params = element->text_slice->run().params();
        params.color = row.ready ? k_ready_text : k_idle_text;
        element->set_text(row.action->name, params);
    }

    for (const auto& row : m_rows) {
        auto* element = m_surface.layer().get(row.id);
        if (!element || !element->visible)
            continue;

        const std::string value = row.accessor->text();
        element->rewrite(value.empty() ? row.accessor->name : row.accessor->name + ": " + value);
    }
}

void Presented::arrange(const Kinesis::AABB2D& area)
{
    if (m_closed)
        return;

    m_options.area = area;
    m_root->arrange(area, m_surface.extent());
}

const Presented::Row* Presented::row_of(const Accessor& accessor) const
{
    if (m_closed)
        return nullptr;

    for (const auto& row : m_rows) {
        if (row.accessor == &accessor)
            return &row;
    }
    return nullptr;
}

std::optional<uint32_t> Presented::header(const void* key) const
{
    if (m_closed || m_branches.empty())
        return std::nullopt;

    for (const auto& branch : m_branches) {
        if (key ? branch.tree->key == key : branch.depth == 0)
            return branch.header;
    }
    return std::nullopt;
}

std::optional<uint32_t> Presented::row(const Accessor& accessor) const
{
    const Row* found = row_of(accessor);
    return found ? std::optional(found->id) : std::nullopt;
}

std::optional<uint32_t> Presented::row(const AccessorAction& action) const
{
    if (m_closed)
        return std::nullopt;

    const auto found = std::ranges::find(m_actions, &action, &ActionRow::action);
    return found == m_actions.end() ? std::nullopt : std::optional(found->id);
}

void Presented::close()
{
    if (m_closed)
        return;
    m_closed = true;

    m_values->close();
    m_surface.destroy(m_anchor);
    m_branches.clear();
    m_rows.clear();
    m_actions.clear();
    m_watched.clear();
}

} // namespace MayaFlux::Portal::Forma
