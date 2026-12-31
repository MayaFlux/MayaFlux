#pragma once

#include "Arranged.hpp"
#include "Scrollbar.hpp"

#include "MayaFlux/Portal/Forma/Mirrored.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Palette.hpp"

/**
 * @file Present.hpp
 * @brief An AccessorTree on a surface: a row for each accessor, kept live, edited by whatever is given.
 */

namespace MayaFlux::Portal::Forma {

class Presented;
struct Collapsible;

/**
 * @struct Note
 * @brief What a value does and where its effect shows, kept in an accessor's facets.
 *
 * @code
 * value.facets.set(Forma::Note { .text = "Length of each grain." });
 * @endcode
 */
struct Note {
    std::string text;
};

/**
 * @struct Live
 * @brief Marks a value that keeps changing, such as a signal, in its accessor's facets.
 *
 * shape_grip() reads such a list every other frame, and any other list every thirtieth.
 */
struct Live { };

/**
 * @struct Grip
 * @brief A way to change one value on screen.
 *
 * place is given the view and the accessor, draws what it likes in the node it
 * returns, hands its elements to Presented::adopt() so the view removes them,
 * and moves the value through Presented::value() and the Bridge chain on it. grip_with()
 * makes one from any Form. A null node places nothing.
 */
struct Grip {
    /** @brief Height asked for, in rows. */
    float rows { 1.F };

    std::function<std::shared_ptr<Arranged>(Presented&, const Accessor&)> place;
};

/**
 * @struct PresentOptions
 * @brief Where and how a tree is shown. Everything here is optional.
 */
struct PresentOptions {
    /** @brief Box the view fills from its top. */
    Kinesis::AABB2D area { .min = { -0.98F, -0.98F }, .max = { 0.98F, 0.98F } };

    /** @brief Height of a row in pixels, 0 to follow the default font. */
    float row_pixels {};

    /** @brief How far a subtree sits in from its parent. */
    float indent_pixels { 16.F };

    /** @brief Part of a row the name and value take when there are grips. */
    float label_share { 0.4F };

    /**
     * @brief The grips of an accessor, side by side after its label. None leaves it to be read.
     *
     * Asked only for writable accessors. Choose by key, type, name, facets or
     * anything else the accessor carries.
     */
    std::function<std::vector<Grip>(const Accessor&)> grips;

    /**
     * @brief Drawings of an accessor, placed after its grips.
     *
     * Asked for every accessor, read only ones included. A drawing is a Grip
     * that need not write, such as shape_grip(). For a listed() accessor given
     * any, the row shows no text of its own and the drawing writes it.
     */
    std::function<std::vector<Grip>(const Accessor&)> drawings;

    /**
     * @brief Whether a tree's subtrees are laid out as a table. None are when empty.
     *
     * The subtrees are the records, a row each, and the values of the first are
     * the columns, matched by name. Trees within a record are not shown. Only
     * table_rows records are made at once and the wheel moves through them. The
     * tree's own values keep their rows above. A column is as wide as what it holds
     * needs beside the others, and what does not fit its cell is cut.
     */
    std::function<bool(const AccessorTree&)> table;

    /**
     * @brief Called as the pointer enters and leaves the label of an accessor's row.
     *
     * Given the accessor and where its label lies on entering, and null with where the label lay on leaving. It
     * is also called with null when the row goes while the pointer is over it, as a subtree rebuilt or the view
     * closed, so what was shown for the accessor can always be taken down. Headers, actions and the cells of a
     * table are not accessors' rows. With none set the labels take no pointer events.
     */
    std::function<void(const Accessor*, const Kinesis::AABB2D&)> hovered;

    /** @brief Show the Note an accessor carries in a box beside its row while the pointer is over the label. hovered is called as well. */
    bool notes {};

    /** @brief Colours of the headers, rows and branches. */
    Pastelle::Palette look { Pastelle::make_palette() };

    /**
     * @brief Move through what does not fit the area with the wheel.
     *
     * Rows past the area are cut by the surface alone, so give an area that
     * reaches its edges. A table moves through its records first, and an open
     * shape_grip() keeps the wheel for its zoom.
     */
    bool scrolls {};

    /**
     * @brief With scrolls, a bar in the margin right of the area while not everything fits.
     *
     * It is up to eight pixels wide and as tall as the area, so leave it a margin.
     */
    bool scrollbar {};

    /** @brief Records a table shows at once. */
    uint32_t table_rows { 12 };

    /** @brief Whether a tree starts open, given its depth. Only the root does when empty. */
    std::function<bool(const AccessorTree&, uint32_t depth)> open;
};

/**
 * @class Presented
 * @brief A tree on a surface, made by present().
 *
 * Each tree is a header that opens and closes it, each accessor a row showing
 * its name and current text, followed by its grips, and each action a row
 * that runs it when pressed, dimmed while it is not ready. The view refreshes
 * itself each frame. Drive or receive a value with Bridge::feed and
 * Bridge::deliver on value():
 *
 * @code
 * auto view = present(controls(physics), surface);
 * const auto drag = view->value<double>(FacetMember<&PhysicsControls::drag>::id());
 * bridge().feed(drag, [lfo](const double& now) { return now * lfo->get_last_output(); });
 * @endcode
 *
 * A value reached by value() takes what read() newly answers, runs the stages
 * fed to it, and writes the result back when it did not come from read(). A host
 * that applies at its next block is therefore not undone while it has not.
 * Grips feed their stage when the view is built, so a stage fed afterwards
 * sees what a hand did and may clamp or reshape it.
 *
 * Its values are those of a Mirrored, so a host is read once a frame, and a
 * subtree whose container changed is rebuilt where it stands, staying open or
 * closed. The view stays until close(), or until its surface goes. Needs Forma
 * running.
 */
class MAYAFLUX_API Presented : public std::enable_shared_from_this<Presented> {
public:
    Presented(const Presented&) = delete;
    Presented& operator=(const Presented&) = delete;
    Presented(Presented&&) = delete;
    Presented& operator=(Presented&&) = delete;
    ~Presented() = default;

    /** @brief The view's copy of the tree. An accessor with no key was given its address here as one. */
    [[nodiscard]] AccessorTree& tree() noexcept { return m_values->tree(); }

    [[nodiscard]] Surface& surface() noexcept { return m_surface; }

    [[nodiscard]] const PresentOptions& options() const noexcept { return m_options; }

    /** @brief Height of one row in pixels. */
    [[nodiscard]] float row_pixels() const noexcept { return m_row_pixels; }

    /**
     * @brief The live value of an accessor in tree(), as Mirrored::value().
     */
    template <typename T>
    [[nodiscard]] std::shared_ptr<MappedState<T>> value(const Accessor& accessor)
    {
        return m_closed ? nullptr : m_values->value<T>(accessor);
    }

    /** @brief Take a value given by hand, as Mirrored::enter(). */
    bool enter(const Accessor& accessor, const std::any& value)
    {
        return !m_closed && m_values->enter(accessor, value);
    }

    /** @brief Call @p fn each frame while the element with this id exists, such as to show a value. */
    void watch(uint32_t id, std::function<void()> fn) { m_watched.emplace_back(id, std::move(fn)); }

    /** @brief value() of the first accessor in tree() with this key. */
    template <typename T>
    [[nodiscard]] std::shared_ptr<MappedState<T>> value(const void* key)
    {
        return m_closed ? nullptr : m_values->value<T>(key);
    }

    /** @brief Make an element on the surface part of this view, removed by close(). */
    void adopt(uint32_t id)
    {
        m_surface.layer().own(m_owner ? m_owner : m_anchor, id);
        if (m_options.scrolls)
            wheel(id);
    }

    /** @brief Move what is shown down by a number of rows, up when negative, as far as it goes. */
    void scroll(float rows);

    /**
     * @brief How far down what is shown is scrolled and how much of the whole shows, each from 0 to 1.
     * @return Nothing when it does not scroll, or when all of it shows.
     */
    [[nodiscard]] std::optional<glm::vec2> scrolled() const;

    /** @brief Scroll to a fraction of the way down, 0 at the top, as far as it goes. */
    void scroll_to(float fraction);

    /** @brief Whether the wheel over one of its elements is that element's own and does not scroll. */
    void hold_wheel(uint32_t id, bool held);

    /** @brief The Bridge the values are registered with. */
    [[nodiscard]] Bridge& bridge();

    /** @brief Place everything again, such as after changing its area. */
    void arrange(const Kinesis::AABB2D& area);

    /** @brief The root of the layout, to place the view within a larger one. */
    [[nodiscard]] const std::shared_ptr<Arranged>& layout() const noexcept { return m_root; }

    /** @brief Element id of the header of the tree with this key, or of the root for null. */
    [[nodiscard]] std::optional<uint32_t> header(const void* key = nullptr) const;

    /** @brief Element id of the label row of an accessor in tree(). */
    [[nodiscard]] std::optional<uint32_t> row(const Accessor& accessor) const;

    /** @brief Element id of the row of an action in tree(). */
    [[nodiscard]] std::optional<uint32_t> row(const AccessorAction& action) const;

    /** @brief Remove every element and binding. Safe to call again. */
    void close();

    [[nodiscard]] bool closed() const noexcept { return m_closed; }

private:
    friend MAYAFLUX_API std::shared_ptr<Presented> present(AccessorTree tree, Surface& surface, PresentOptions options);

    struct Row {
        const Accessor* accessor {};
        uint32_t id {};
        bool drawn {}; ///< Its text is a drawing's to write
    };

    struct ActionRow {
        const AccessorAction* action {};
        uint32_t id {};
        bool ready { true };
    };

    /** One tree on screen: its header owns its rows, grips and child headers. */
    struct Branch {
        const AccessorTree* tree {};
        uint32_t header {};
        uint32_t owner {};
        uint32_t depth {};
        std::shared_ptr<Arranged> node;
        std::shared_ptr<Arranged> parent;
        std::shared_ptr<Collapsible> title;
    };

    Presented(Surface surface, PresentOptions options);

    void build();
    std::shared_ptr<Arranged> build_tree(AccessorTree& tree, uint32_t depth,
        const std::shared_ptr<Arranged>& parent, uint32_t owner, std::optional<bool> open = std::nullopt);
    std::shared_ptr<Arranged> build_row(Accessor& accessor);
    std::shared_ptr<Arranged> build_action(AccessorAction& action);
    std::shared_ptr<Arranged> build_table(AccessorTree& tree);
    uint32_t build_cell(const std::string& name, const std::string& content);
    void draw_branches();
    void draw_scrollbar();
    void show_notes();
    void wheel(uint32_t id);
    void lay(glm::uvec2 extent);
    void rebuild(AccessorTree& tree);
    void tick();

    [[nodiscard]] const Row* row_of(const Accessor& accessor) const;

    /** Where an element lies now, the options' area when it has no place. */
    [[nodiscard]] Kinesis::AABB2D box_of(uint32_t id) const;

    std::shared_ptr<Mirrored> m_values;
    Surface m_surface;
    PresentOptions m_options;
    float m_row_pixels {};

    std::shared_ptr<Arranged> m_root;
    std::vector<Row> m_rows;
    std::vector<ActionRow> m_actions;
    std::vector<std::pair<uint32_t, std::function<void()>>> m_watched;
    std::vector<Branch> m_branches;
    Mapped<std::vector<float>> m_lines;
    std::vector<float> m_drawn_lines;
    std::vector<uint32_t> m_holding; ///< Elements the wheel does not scroll over
    float m_scroll {}; ///< How far down, in surface units
    Scrollbar m_scrollbar;
    uint32_t m_owner {};
    uint32_t m_anchor {};
    std::optional<uint32_t> m_hovered; ///< The label of the row the pointer is over, while hovered is set
    bool m_closed {};
};

/**
 * @brief Show a tree on a surface.
 * @return Null, with a logged reason, when Forma is not running.
 */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<Presented> present(
    AccessorTree tree, Surface& surface, PresentOptions options = {});

/**
 * @brief A grip from any Form.
 *
 * The form is made for the box the layout gives it, and made again when that
 * changes. When the hand moves the form's state, advance turns that and the
 * current value into the next value, so the mapping may be absolute, relative,
 * stateful or read from a node. reflect shows a value on the form when it
 * changes from elsewhere.
 *
 * @tparam T Type of the accessor edited. For another type nothing is placed.
 * @tparam S State of the form.
 * @param form Returns the Form for a box, such as a FormFactory call.
 * @param advance The next value, or nothing to leave it.
 * @param reflect The form state that shows a value. Optional.
 * @param rows Height asked for, in rows.
 */
template <typename T, typename S>
[[nodiscard]] Grip grip_with(
    std::function<Geometry::Form<S>(const Kinesis::AABB2D&)> form,
    std::function<std::optional<T>(const S& state, const T& current)> advance,
    std::function<std::optional<S>(const T& value)> reflect = {},
    float rows = 1.F)
{
    return {
        .rows = rows,
        .place = [form = std::move(form), advance = std::move(advance), reflect = std::move(reflect), rows](
                     Presented& view, const Accessor& accessor) -> std::shared_ptr<Arranged> {
            const auto value = view.value<T>(accessor);
            if (!value)
                return nullptr;

            const std::optional<S> start = reflect ? reflect(value->value) : std::nullopt;
            auto formed = arranged_form<S>(view.surface(), form, start.value_or(S {}),
                { .pixels = { 0.F, rows * view.row_pixels() }, .share = { 1.F, 0.F } });
            view.adopt(formed.mapped.element.id);

            const auto control = formed.mapped.state;
            const auto seen = std::make_shared<Version>(control->version);

            if (advance) {
                view.bridge().feed(value, [control, seen, advance](const T& current) -> std::optional<T> {
                    if (control->version == *seen)
                        return std::nullopt;
                    *seen = control->version;
                    return advance(control->value, current);
                });
            }
            if (reflect) {
                view.bridge().deliver(value, [control, seen, reflect](const T& current) {
                    if (const auto next = reflect(current)) {
                        control->write(*next);
                        *seen = control->version;
                    }
                });
            }
            return formed.node;
        },
    };
}

} // namespace MayaFlux::Portal::Forma
