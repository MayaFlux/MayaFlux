#include "Present.hpp"

#include "Collapsible.hpp"
#include "Geometry.hpp"

#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Dressing.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Palette.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Shapes.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Portal/Forma/Context.hpp"
#include "MayaFlux/Portal/Forma/Internal/TextSlice.hpp"
#include "MayaFlux/Portal/Text/TextRun.hpp"
#include "MayaFlux/Portal/Forma/Layer.hpp"
#include "MayaFlux/Portal/Text/InkPress.hpp"
#include "MayaFlux/Portal/Text/TypeFaceFoundry.hpp"
#include "MayaFlux/Portal/Text/TypeSetter.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    constexpr float k_row_padding = 8.F;
    constexpr float k_row_fallback = 24.F;
    constexpr float k_wheel_rows = 3.F;
    constexpr float k_bar_pixels = 8.F;
    constexpr float k_bar_widest = 0.018F;

    Portal::Text::PressParams row_params(glm::uvec2 dims, const Pastelle::Palette& look)
    {
        return {
            .color = look.text,
            .background = glm::vec4(0.F),
            .render_bounds = dims,
            .budget_h = dims.y,
        };
    }

    constexpr float k_cell_gap = 12.F;
    constexpr size_t k_measured_records = 64;

    /** The room the numbers of a value may come to need, whatever they are now. */
    float room_for_numbers(const Accessor& value)
    {
        const auto count = value.type == typeid(glm::vec4) ? 4U
            : value.type == typeid(glm::vec3)              ? 3U
            : value.type == typeid(glm::vec2)              ? 2U
            : value.type == typeid(float) || value.type == typeid(double) ? 1U
                                                                          : 0U;
        std::string widest;
        for (unsigned i = 0; i < count; ++i)
            widest += i ? " -0.000" : "-0.000";
        return Portal::Text::line_width(widest);
    }

    constexpr float k_trunk_thickness = 2.F;
    constexpr float k_dot_pixels = 3.F;

    /** Segments, seven floats each: two ends, then the colour. */
    void branch_lines(const std::vector<float>& state, std::vector<uint8_t>& out, Element&)
    {
        std::vector<Kakshya::LineVertex> verts;
        verts.reserve(state.size() / 7 * 2);
        for (size_t i = 0; i + 6 < state.size(); i += 7) {
            const glm::vec4 color { state[i + 4], state[i + 5], state[i + 6], 1.F };
            verts.push_back({ .position = { state[i], state[i + 1], 0.F }, .color = color, .thickness = k_trunk_thickness });
            verts.push_back({ .position = { state[i + 2], state[i + 3], 0.F }, .color = color, .thickness = k_trunk_thickness });
        }
        if (verts.empty())
            verts.assign(2, { .position = { -2.F, -2.F, 0.F }, .color = glm::vec4(0.F), .thickness = 0.F });
        Geometry::write_verts(out, verts);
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
    if (m_options.notes)
        show_notes();
    m_scrollbar = Scrollbar(glm::mix(m_options.look.chosen_wash, m_options.look.chosen_edge, 0.5F));
    if (m_options.scrolls) {
        const uint32_t backdrop = m_surface.layer().add(Element {}.with_name("presented_scroll").with_bounds(m_options.area)).id();
        adopt(backdrop);
    }
    m_root = build_tree(m_values->tree(), 0, nullptr, m_anchor);
    m_lines = internal::atelier().create_element<std::vector<float>>(
        m_surface, branch_lines, std::vector<float> {}, Graphics::PrimitiveTopology::LINE_LIST);
    m_surface.layer().set_interactive(m_lines.element.id, false);
    adopt(m_lines.element.id);

    m_surface.ctx().on_resize(m_anchor, [weak = weak_from_this()](uint32_t width, uint32_t height) {
        if (const auto view = weak.lock(); view && !view->m_closed)
            view->lay({ width, height });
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
    const glm::vec3 face { m_options.look.control };
    header->initially_open(open)
        .closed_color(face)
        .open_color(face)
        .label_color(m_options.look.heading)
        .label(tree.name.empty() ? "values" : tree.name)
        .place(internal::atelier().batch_slice(m_surface, Graphics::PrimitiveTopology::TRIANGLE_LIST),
            m_surface, cursor, height);

    const uint32_t id = header->header_id;
    m_surface.layer().own(owner, id);
    if (m_options.scrolls)
        wheel(id);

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
    if (m_options.table && !tree.trees.empty() && m_options.table(tree)) {
        m_owner = id;
        body->add(build_table(tree));
    } else {
        for (auto& subtree : tree.trees)
            body->add(build_tree(subtree, depth + 1, body, id));
    }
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
            view->lay(view->m_surface.extent());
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
    if (m_hovered && !m_surface.layer().get(*m_hovered)) {
        m_hovered.reset();
        m_options.hovered(nullptr, m_options.area);
    }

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
                       .with_text(accessor.name, row_params({ 64, static_cast<uint32_t>(m_row_pixels) }, m_options.look), first);
    element.interactive = static_cast<bool>(m_options.hovered);
    const uint32_t id = m_surface.layer().add(element).id();
    m_rows.push_back({ .accessor = &accessor, .id = id });
    adopt(id);
    if (m_options.hovered) {
        m_surface.ctx().on_enter(id, [weak = weak_from_this(), id, held = &accessor](uint32_t) {
            if (const auto view = weak.lock(); view && !view->m_closed) {
                view->m_hovered = id;
                view->m_options.hovered(held, view->box_of(id));
            }
        });
        m_surface.ctx().on_leave(id, [weak = weak_from_this(), id](uint32_t) {
            if (const auto view = weak.lock(); view && !view->m_closed && view->m_hovered == id) {
                view->m_hovered.reset();
                view->m_options.hovered(nullptr, view->box_of(id));
            }
        });
    }

    std::vector<Grip> grips;
    if (m_options.grips && accessor.writable())
        grips = m_options.grips(accessor);
    if (m_options.drawings) {
        auto drawings = m_options.drawings(accessor);
        m_rows.back().drawn = accessor.listed() && !drawings.empty();
        std::ranges::move(drawings, std::back_inserter(grips));
    }

    std::vector<std::shared_ptr<Arranged>> placed;
    for (const auto& grip : grips) {
        if (!grip.place)
            continue;
        if (auto node = grip.place(*this, accessor))
            placed.push_back(std::move(node));
    }

    auto line = Arranged::group(Forma::row(),
        { Arranged::element(m_surface.layer_ptr(), id,
            { .pixels = { 0.F, m_row_pixels }, .share = { placed.empty() ? 1.F : m_options.label_share, 0.F } }) });

    const float each = (1.F - m_options.label_share) / static_cast<float>(std::max<size_t>(placed.size(), 1));
    for (auto& node : placed) {
        node->claim.share = { each, 0.F };
        line->add(std::move(node));
    }
    return line;
}

uint32_t Presented::build_cell(const std::string& name, const std::string& content)
{
    const Kinesis::AABB2D first { .min = { m_options.area.min.x, m_options.area.max.y - 0.1F }, .max = m_options.area.max };
    auto element = Element {}
                       .with_name(name)
                       .with_bounds(first)
                       .with_buffer(internal::atelier().batch_slice(m_surface, Graphics::PrimitiveTopology::TRIANGLE_LIST))
                       .with_text(content.empty() ? " " : content, row_params({ 64, static_cast<uint32_t>(m_row_pixels) }, m_options.look), first);
    element.interactive = true;
    const uint32_t id = m_surface.layer().add(element).id();
    adopt(id);
    return id;
}

std::shared_ptr<Arranged> Presented::build_table(AccessorTree& tree)
{
    std::vector<std::string> columns;
    for (const auto& value : tree.trees.front().values)
        columns.push_back(value.name);

    const size_t shown = std::min<size_t>(std::max(m_options.table_rows, 1U), tree.trees.size());
    const auto first = std::make_shared<size_t>(0);
    auto out = Arranged::group(column());
    out->claim.share = { 1.F, 0.F };

    const auto cell_text = [&tree](size_t record, const std::string& column) -> std::string {
        if (record >= tree.trees.size())
            return " ";
        const auto& values = tree.trees[record].values;
        const auto found = std::ranges::find(values, column, &Accessor::name);
        if (found == values.end())
            return " ";
        if (found->listed()) {
            const auto lines = found->numbers();
            if (!lines)
                return " ";
            return lines->size() == 1 ? std::format("[{}]", lines->front().size()) : std::format("[{} lines]", lines->size());
        }
        const std::string text = found->text();
        return text.empty() ? " " : text;
    };

    std::vector<float> shares;
    for (size_t index = 0; index <= columns.size(); ++index) {
        float wide = index == 0 ? 0.F : Portal::Text::line_width(columns[index - 1]);
        for (size_t record = 0; record < std::min(tree.trees.size(), k_measured_records); ++record)
            wide = std::max<float>(wide, Portal::Text::line_width(index == 0 ? tree.trees[record].name : cell_text(record, columns[index - 1])));
        if (index > 0)
            wide = std::max<float>(wide, room_for_numbers(tree.trees.front().values[index - 1]));
        shares.push_back(wide + k_cell_gap);
    }

    for (size_t line = 0; line <= shown; ++line) {
        auto across = Arranged::group(Forma::row());
        across->claim.share = { 1.F, 0.F };
        for (size_t index = 0; index <= columns.size(); ++index) {
            const bool heading = line == 0;
            const std::string name = index == 0 ? std::string {} : columns[index - 1];
            const auto content = [&tree, cell_text, first, line, index, name, heading]() -> std::string {
                if (heading)
                    return index == 0 ? std::string(" ") : name;
                const size_t record = *first + line - 1;
                if (index == 0)
                    return record < tree.trees.size() ? tree.trees[record].name : std::string(" ");
                return cell_text(record, name);
            };

            const uint32_t id = build_cell(
                heading ? std::format("column {}", name) : std::format("cell {} {}", line - 1, name), content());
            across->add(Arranged::element(m_surface.layer_ptr(), id, { .pixels = { 0.F, m_row_pixels }, .share = { shares[index], 0.F } }));

            surface().ctx().on_scroll(id,
                [first, shown, target = &tree, weak = weak_from_this()](uint32_t, glm::vec2, double, double dy) {
                    const size_t most = target->trees.size() - std::min(shown, target->trees.size());
                    const size_t before = *first;
                    if (dy < 0.0)
                        *first = std::min(*first + 1, most);
                    else if (*first > 0)
                        --*first;
                    if (const auto view = weak.lock(); view && view->m_options.scrolls && *first == before)
                        view->scroll(dy > 0.0 ? -k_wheel_rows : k_wheel_rows);
                });
            watch(id, [weak = weak_from_this(), id, content] {
                const auto view = weak.lock();
                auto* drawn = view ? view->surface().layer().get(id) : nullptr;
                if (!drawn || !drawn->visible)
                    return;
                const float room = 0.5F * view->box_of(id).width() * static_cast<float>(view->surface().extent().x) - k_cell_gap * 0.5F;
                const std::string cut = Portal::Text::fit_line(content(), std::max(room, 0.F));
                drawn->rewrite(cut.empty() ? " " : cut);
            });
        }
        out->add(std::move(across));
    }
    return out;
}

void Presented::draw_branches()
{
    const auto& look = m_options.look;
    const glm::vec2 pixel = 2.F / glm::max(glm::vec2(m_surface.extent()), glm::vec2(1.F));
    const float half = 0.5F * m_options.indent_pixels * pixel.x;

    std::vector<float> lines;
    const auto segment = [&lines](glm::vec2 from, glm::vec2 to, const glm::vec4& color) {
        lines.insert(lines.end(), { from.x, from.y, to.x, to.y, color.r, color.g, color.b });
    };
    for (const auto& branch : m_branches) {
        const auto* child = m_surface.layer().get(branch.header);
        const auto* parent = branch.depth > 0 ? m_surface.layer().get(branch.owner) : nullptr;
        if (!child || !parent || !child->visible || !child->bounds_hint || !parent->bounds_hint)
            continue;

        const glm::vec2 from { parent->bounds_hint->min.x + half, parent->bounds_hint->min.y };
        const glm::vec2 to { child->bounds_hint->min.x, child->bounds_hint->center().y };
        const auto path = Pastelle::branch_path(from, to);
        for (size_t i = 1; i < path.size(); ++i)
            segment(path[i - 1], path[i], look.heading);

        const glm::vec2 reach = k_dot_pixels * pixel;
        segment({ to.x - reach.x, to.y }, { to.x, to.y + reach.y }, look.chosen);
        segment({ to.x, to.y + reach.y }, { to.x + reach.x, to.y }, look.chosen);
        segment({ to.x + reach.x, to.y }, { to.x, to.y - reach.y }, look.chosen);
        segment({ to.x, to.y - reach.y }, { to.x - reach.x, to.y }, look.chosen);
    }

    if (lines == m_drawn_lines)
        return;
    m_drawn_lines = lines;
    m_lines.state->write(std::move(lines));
    m_lines.sync(&m_surface.layer());
}

std::shared_ptr<Arranged> Presented::build_action(AccessorAction& action)
{
    const Kinesis::AABB2D first { .min = { m_options.area.min.x, m_options.area.max.y - 0.1F }, .max = m_options.area.max };

    auto params = row_params({ 64, static_cast<uint32_t>(m_row_pixels) }, m_options.look);
    params.background = m_options.look.control;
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
        params.color = row.ready ? m_options.look.text : m_options.look.faded;
        element->set_text(row.action->name, params);
    }

    draw_branches();
    draw_scrollbar();

    for (const auto& row : m_rows) {
        auto* element = m_surface.layer().get(row.id);
        if (!element || !element->visible || row.drawn)
            continue;

        const std::string value = row.accessor->text();
        element->rewrite(value.empty() ? row.accessor->name : row.accessor->name + ": " + value);
    }
}

void Presented::show_notes()
{
    m_options.hovered = [weak = weak_from_this(), also = std::move(m_options.hovered),
                            tip = std::make_shared<Pastelle::Tip>(m_options.look)](const Accessor* value, const Kinesis::AABB2D& row) {
        if (const auto view = weak.lock()) {
            if (const auto* note = value ? value->facets.get<Note>() : nullptr) {
                tip->show(view->m_surface, Pastelle::Metrics::of(view->m_surface), row, view->m_options.area, note->text);
            } else {
                tip->hide(view->m_surface);
            }
        }
        if (also)
            also(value, row);
    };
}

void Presented::draw_scrollbar()
{
    if (!m_options.scrolls || !m_options.scrollbar)
        return;

    const auto extent = m_surface.extent();
    const auto where = scrolled();
    if (!where || extent.x == 0) {
        m_scrollbar.hide(m_surface);
        return;
    }

    const auto& area = m_options.area;
    const float pixel = 2.F / static_cast<float>(extent.x);
    const float left = area.max.x + pixel;
    const Kinesis::AABB2D track { .min = { left, area.min.y },
        .max = { left + std::min(k_bar_pixels * pixel, k_bar_widest), area.max.y } };
    m_scrollbar.place(m_surface, track, *where, [weak = weak_from_this()](float at) {
        if (const auto view = weak.lock())
            view->scroll_to(at);
    });
}

void Presented::arrange(const Kinesis::AABB2D& area)
{
    if (m_closed)
        return;

    m_options.area = area;
    lay(m_surface.extent());
}

void Presented::lay(glm::uvec2 extent)
{
    Kinesis::AABB2D area = m_options.area;
    if (m_options.scrolls && extent.y > 0) {
        const float over = std::max(0.F, m_root->measure(extent).length.y - area.height());
        m_scroll = std::clamp(m_scroll, 0.F, over);
        area.min.y += m_scroll;
        area.max.y += m_scroll;
    }
    m_root->arrange(area, extent);
}

void Presented::scroll(float rows)
{
    if (m_closed || !m_options.scrolls)
        return;

    const auto extent = m_surface.extent();
    m_scroll += rows * m_row_pixels * 2.F / static_cast<float>(std::max(extent.y, 1U));
    lay(extent);
}

std::optional<glm::vec2> Presented::scrolled() const
{
    if (m_closed || !m_options.scrolls || !m_root)
        return std::nullopt;

    const float whole = m_root->measure(m_surface.extent()).length.y;
    const float shown = m_options.area.height();
    if (!(whole - shown > 0.F))
        return std::nullopt;

    return glm::vec2 { std::clamp(m_scroll / (whole - shown), 0.F, 1.F), shown / whole };
}

void Presented::scroll_to(float fraction)
{
    if (m_closed || !m_options.scrolls || !m_root)
        return;

    const auto extent = m_surface.extent();
    const float over = std::max(0.F, m_root->measure(extent).length.y - m_options.area.height());
    m_scroll = std::clamp(fraction, 0.F, 1.F) * over;
    lay(extent);
}

void Presented::hold_wheel(uint32_t id, bool held)
{
    std::erase(m_holding, id);
    if (held)
        m_holding.push_back(id);
}

void Presented::wheel(uint32_t id)
{
    m_surface.ctx().on_scroll(id, [weak = weak_from_this()](uint32_t element, glm::vec2, double, double dy) {
        const auto view = weak.lock();
        if (view && std::ranges::find(view->m_holding, element) == view->m_holding.end())
            view->scroll(dy > 0.0 ? -k_wheel_rows : k_wheel_rows);
    });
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

Kinesis::AABB2D Presented::box_of(uint32_t id) const
{
    const Element* element = m_surface.layer().get(id);
    return element && element->bounds_hint ? *element->bounds_hint : m_options.area;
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
    if (m_hovered) {
        m_hovered.reset();
        m_options.hovered(nullptr, m_options.area);
    }
    m_closed = true;

    m_values->close();
    m_scrollbar.remove(m_surface);
    m_surface.destroy(m_anchor);
    m_branches.clear();
    m_rows.clear();
    m_actions.clear();
    m_watched.clear();
}

} // namespace MayaFlux::Portal::Forma
