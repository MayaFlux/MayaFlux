#include "Present.hpp"

#include "Collapsible.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Portal/Forma/Context.hpp"
#include "MayaFlux/Portal/Forma/Layer.hpp"
#include "MayaFlux/Portal/Text/InkPress.hpp"
#include "MayaFlux/Portal/Text/TypeFaceFoundry.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    constexpr float k_row_padding = 8.F;
    constexpr float k_row_fallback = 24.F;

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

    std::shared_ptr<Presented> view(new Presented(std::move(tree), surface, std::move(options)));
    view->build();
    return view;
}

Presented::Presented(AccessorTree tree, Surface surface, PresentOptions options)
    : m_tree(std::move(tree))
    , m_surface(std::move(surface))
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
    m_root = build_tree(m_tree, 0);
    adopt(m_root->follow(m_surface));
    arrange(m_options.area);

    bridge().spawn_sync(m_surface.layer(), m_anchor, [self = shared_from_this()] { self->tick(); });
}

std::shared_ptr<Arranged> Presented::build_tree(AccessorTree& tree, uint32_t depth)
{
    const bool open = m_options.open ? m_options.open(tree, depth) : depth == 0;
    const auto extent = m_surface.extent();
    const float height = m_row_pixels * 2.F / static_cast<float>(std::max(extent.y, 1U));

    auto header = std::make_shared<Collapsible>();
    LayoutCursor cursor(m_options.area.max.y, m_options.area.min.x, m_options.area.max.x);
    header->initially_open(open)
        .label(tree.name.empty() ? "values" : tree.name)
        .place(internal::atelier().batch_slice(m_surface, Graphics::PrimitiveTopology::TRIANGLE_LIST),
            m_surface, cursor, height);

    const uint32_t id = header->header_id;
    adopt(id);
    m_headers.emplace_back(tree.key, id);

    auto body = Arranged::group(column());
    body->claim.share = { 1.F, 0.F };
    for (auto& accessor : tree.values) {
        if (!accessor.key)
            accessor.key = &accessor;
        body->add(build_row(accessor));
    }
    for (auto& subtree : tree.trees)
        body->add(build_tree(subtree, depth + 1));

    auto indent = Arranged::leaf({ .pixels = { m_options.indent_pixels, 0.F } }, {});
    auto folding = Arranged::group(Forma::row(), { indent, body });
    folding->hidden = !open;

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

    auto title = Arranged::element(m_surface.layer_ptr(), id, { .pixels = { 0.F, m_row_pixels } },
        [header](const Kinesis::AABB2D& box) { header->reposition(box); });

    return Arranged::group(column(), { title, folding });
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

void Presented::tick()
{
    if (m_closed)
        return;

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
    if (m_closed || m_headers.empty())
        return std::nullopt;
    if (!key)
        return m_headers.front().second;

    for (const auto& [held, id] : m_headers) {
        if (held == key)
            return id;
    }
    return std::nullopt;
}

std::optional<uint32_t> Presented::row(const Accessor& accessor) const
{
    const Row* found = row_of(accessor);
    return found ? std::optional(found->id) : std::nullopt;
}

void Presented::close()
{
    if (m_closed)
        return;
    m_closed = true;

    if (internal::atelier().is_initialized()) {
        for (const auto& [accessor, value] : m_values)
            bridge().unbind(value.ref);
    }
    m_surface.destroy(m_anchor);

    m_headers.clear();
    m_values.clear();
}

} // namespace MayaFlux::Portal::Forma
