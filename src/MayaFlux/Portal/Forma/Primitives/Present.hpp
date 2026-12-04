#pragma once

#include "Arranged.hpp"

#include "MayaFlux/Portal/Forma/Bridge.hpp"
#include "MayaFlux/Transitive/Facet/Accessor.hpp"

/**
 * @file Present.hpp
 * @brief An AccessorTree on a surface: a row for each accessor, kept live, edited by whatever is given.
 */

namespace MayaFlux::Portal::Forma {

class Presented;

/**
 * @struct Editor
 * @brief A way to change one value on screen.
 *
 * place is given the view and the accessor, draws what it likes in the node it
 * returns, hands its elements to Presented::adopt() so the view removes them,
 * and moves the value through Presented::value() and the Bridge chain on it. edit_with()
 * makes one from any Form. A null node places nothing.
 */
struct Editor {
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

    /** @brief Part of a row the name and value take when there are editors. */
    float label_share { 0.4F };

    /**
     * @brief The editors of an accessor, side by side after its label. None leaves it to be read.
     *
     * Asked only for writable accessors. Choose by key, type, name, facets or
     * anything else the accessor carries.
     */
    std::function<std::vector<Editor>(const Accessor&)> editors;

    /** @brief Whether a tree starts open, given its depth. Only the root does when empty. */
    std::function<bool(const AccessorTree&, uint32_t depth)> open;
};

/**
 * @class Presented
 * @brief A tree on a surface, made by present().
 *
 * Each tree is a header that opens and closes it, and each accessor a row
 * showing its name and current text, followed by its editors. The view refreshes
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
 * Editors feed their stage when the view is built, so a stage fed afterwards
 * sees what a hand did and may clamp or reshape it.
 *
 * The view stays until close(), or until its surface goes. Needs Forma running.
 */
class MAYAFLUX_API Presented : public std::enable_shared_from_this<Presented> {
public:
    Presented(const Presented&) = delete;
    Presented& operator=(const Presented&) = delete;
    Presented(Presented&&) = delete;
    Presented& operator=(Presented&&) = delete;
    ~Presented() = default;

    /** @brief The view's copy of the tree. An accessor with no key was given its address here as one. */
    [[nodiscard]] AccessorTree& tree() noexcept { return m_tree; }

    [[nodiscard]] Surface& surface() noexcept { return m_surface; }

    [[nodiscard]] const PresentOptions& options() const noexcept { return m_options; }

    /** @brief Height of one row in pixels. */
    [[nodiscard]] float row_pixels() const noexcept { return m_row_pixels; }

    /**
     * @brief The live value of an accessor in tree(), made when first asked for.
     * @return Null when @p accessor is not in this view, is not of T, or the view is closed.
     */
    template <typename T>
    [[nodiscard]] std::shared_ptr<MappedState<T>> value(const Accessor& accessor)
    {
        const Access<T>* access = accessor.as<T>();
        if (!row_of(accessor) || !access)
            return nullptr;

        if (const auto found = m_values.find(&accessor); found != m_values.end())
            return std::static_pointer_cast<MappedState<T>>(found->second.state);

        auto state = std::make_shared<MappedState<T>>();
        state->write(T {});
        bridge().attach(m_surface.layer(), state);
        bridge().mirror(state, *access);

        m_values.emplace(&accessor, Value { .state = state, .ref = { state->layer, state->id } });
        return state;
    }

    /** @brief value() of the first accessor in tree() with this key. */
    template <typename T>
    [[nodiscard]] std::shared_ptr<MappedState<T>> value(const void* key)
    {
        const Accessor* found = m_tree.find(key);
        return found ? value<T>(*found) : nullptr;
    }

    /** @brief Make an element on the surface part of this view, removed by close(). */
    void adopt(uint32_t id) { m_surface.layer().own(m_anchor, id); }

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

    /** @brief Remove every element and binding. Safe to call again. */
    void close();

    [[nodiscard]] bool closed() const noexcept { return m_closed; }

private:
    friend MAYAFLUX_API std::shared_ptr<Presented> present(AccessorTree tree, Surface& surface, PresentOptions options);

    struct Row {
        const Accessor* accessor {};
        uint32_t id {};
    };

    struct Value {
        std::shared_ptr<void> state;
        ElementRef ref;
    };

    Presented(AccessorTree tree, Surface surface, PresentOptions options);

    void build();
    std::shared_ptr<Arranged> build_tree(AccessorTree& tree, uint32_t depth);
    std::shared_ptr<Arranged> build_row(Accessor& accessor);
    void tick();

    [[nodiscard]] const Row* row_of(const Accessor& accessor) const;

    AccessorTree m_tree;
    Surface m_surface;
    PresentOptions m_options;
    float m_row_pixels {};

    std::shared_ptr<Arranged> m_root;
    std::vector<Row> m_rows;
    std::vector<std::pair<const void*, uint32_t>> m_headers;
    std::unordered_map<const Accessor*, Value> m_values;
    uint32_t m_anchor {};
    bool m_closed {};
};

/**
 * @brief Show a tree on a surface.
 * @return Null, with a logged reason, when Forma is not running.
 */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<Presented> present(
    AccessorTree tree, Surface& surface, PresentOptions options = {});

/**
 * @brief An editor from any Form.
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
[[nodiscard]] Editor edit_with(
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
