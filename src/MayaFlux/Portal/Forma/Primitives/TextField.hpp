#pragma once

#include "Scrollable.hpp"

#include "MayaFlux/Portal/Text/InkPress.hpp"
#include "MayaFlux/Portal/Text/TextEdit.hpp"

namespace MayaFlux::Buffers {
class FormaBuffer;
}

namespace MayaFlux::Portal::Forma {

class Context;
class Layer;
class Surface;

/**
 * @struct TextFieldBehavior
 * @brief What a TextField does beyond editing, shared by every copy of the field.
 *
 * Read when an event arrives, not when the field is placed, so it can be set
 * before or after place().
 */
struct TextFieldBehavior {
    /// @brief Enter commits instead of inserting a line break, and Tab, Up and Down
    ///        no longer move through lines. Pasted line breaks are dropped.
    bool single_line {};

    /// @brief Called with the new text after every edit, before it is drawn, so
    ///        a callback may change the shared PressParams and have it show at once.
    std::function<void(const std::string&)> on_change;

    /// @brief Called with the text when Enter is pressed in a single line field.
    std::function<void(const std::string&)> on_commit;

    /// @brief Called when Escape is pressed.
    std::function<void()> on_cancel;
};

/**
 * @struct TextField
 * @brief An editable text region: keyboard/text-input wiring over an
 *        Element the caller already has a buffer for.
 *
 * Before place() is called, the struct carries no state. After place(),
 * element_id, state, params, and field_bounds are populated. This mirrors
 * the Scrollable/Collapsible pattern: place() takes the target the text is
 * drawn into and does not itself depend on Forma.hpp - no file under
 * Portal/Forma/ may, except Forma.cpp itself. Portal::Forma::create_text_field
 * (in Forma.hpp) is the one-call convenience that places the field in the
 * surface's shared buffer and delegates here, the same split
 * Portal::Forma::create<T> already has between itself and a Form<T>.
 *
 * Editing state lives in a Portal::Text::EditableText, mutated through
 * Portal::Text::move()/erase()/insert_codepoint()/insert_literal() - this
 * struct only wires Context callbacks to those operations and re-renders.
 * The caret is drawn only while the field has focus; a press on it, or
 * Context::set_focus(), gives it that. Other focus visuals are wired with
 * on_focus_gained/on_focus_lost, same as any other Forma element.
 *
 * Up/Down preserve the caret's horizontal position across lines. Clicking
 * places the caret at the nearest text boundary. Both use the layout already
 * drawn by the field's text run.
 *
 * Holding Shift with Left, Right, Up, Down or a click extends a selection
 * from where the caret was, and dragging with the left button selects from
 * the pressed position to the pointer; EditableText::anchor holds the fixed end. The
 * selection is drawn as translucent quads in the text tint ahead of the caret,
 * one per line. Typing, Enter, Tab, Backspace and Delete replace or remove it.
 * Without Shift an arrow collapses it to its start or end, and a click drops it.
 *
 * Home and End move to the start and end of the caret's line, with Shift
 * extending the selection. A single line field, set through single_line(),
 * keeps its text on one line: Enter calls on_commit, Up and Down jump to the
 * start and end, and Tab does nothing. Escape calls on_cancel in either mode.
 * on_change reports every edit, which is how a prompt checks its text as it is
 * typed.
 *
 * Select all, copy, cut and paste are on A, C, X and V with Control, or with
 * Command on macOS. Copy and cut put the selection on the system clipboard
 * through the window; paste arrives asynchronously, from the window's poll(),
 * and replaces the selection. Pasted line endings are normalised to LF and
 * other control characters dropped.
 *
 * The text is drawn as glyph quads from the glyph atlas, and a caret rides
 * in the same slice rather than owning a buffer, Element, or Layer entry of
 * its own: it is one flat Kakshya::MeshVertex quad (Kinesis::textured_mesh_rect
 * at weight 0, so forma_multi.frag draws the vertex colour with no texture
 * read) appended after the glyphs. Every keystroke and every reposition()
 * writes glyphs and caret together in one submit, since FormaBuffer::submit()
 * has no partial-range write. Caret position comes from Portal::Text::TextRun::caret(),
 * which shares the layout origin of the glyphs.
 *
 * params is a shared, mutable Portal::Text::PressParams: every keystroke's
 * re-render reads *params fresh, so a caller can change it once (e.g. a
 * focus-driven background color) and have every subsequent keystroke see
 * it, without re-wiring anything.
 *
 * buf is exposed (same convention Scrollable/Collapsible use) so a field
 * can be clipped or scrolled with no TextField-specific plumbing: pass it
 * directly as Scrollable::track()'s clip_buf to get scissor-to-viewport
 * clipping for free, and wire reposition() as the track() reposition
 * callback to move the field on scroll:
 *
 * @code
 * auto buf = Portal::Forma::create_buffer(
 *     surface.render_config({ .additional_textures = { { "text", nullptr } } }));
 *
 * auto params = std::make_shared<Portal::Text::PressParams>(
 *     Portal::Text::PressParams { .color = { 0.9F, 0.9F, 0.9F, 1.F }, .render_bounds = { 800, 64 } });
 *
 * auto field = TextField {}.place(buf, surface, bounds, params, "hello");
 *
 * // Living inside a Scrollable, composed by hand:
 * auto panel = Scrollable {}.place(viewport_buf, surface, viewport_bounds);
 * panel.track(surface.layer(), field.element_id, field.bounds(),
 *     [field](Kinesis::AABB2D shifted) mutable { field.reposition(shifted); },
 *     field.buf);
 * @endcode
 *
 * scrollable() is the fluent equivalent of that same composition, for the
 * common single-field case - but the Scrollable itself is entirely the
 * caller's: build and configure it however (place(), indicator(),
 * background_color(), wheel_speed() - all fluent) before calling
 * scrollable(), which only needs a buffer for itself, that already-placed
 * Scrollable to track into, and how tall to grow relative to its viewport.
 * Everything Scrollable already owns (the viewport buffer, its bounds, any
 * indicator) stays there - this struct has no reason to know about it a
 * second time. Portal::Forma::create_text_field(..., scrollable=true) in
 * Forma.hpp is nothing more than a call to this.
 */
struct TextField {
    // =========================================================================
    // Results - populated by place()
    // =========================================================================

    /// @brief Element id of the text field. Valid after place().
    uint32_t element_id {};

    /// @brief Live editable text and cursor. Valid after place().
    std::shared_ptr<MappedState<Portal::Text::EditableText>> state;

    /// @brief Shared, mutable render params - every re-render reads this
    ///        fresh, so a caller can change it once and have every
    ///        subsequent keystroke see it. Valid after place().
    std::shared_ptr<Portal::Text::PressParams> params;

    /// @brief The text and caret drawn into buf. Valid after place().
    std::shared_ptr<internal::TextSlice> slice;

    /// @brief Target the text and caret draw into. Valid after place(). Pass
    ///        directly as Scrollable::track()'s clip_buf for scissor
    ///        clipping - no separate scissor call needed.
    FormaTarget buf;

    /// @brief NDC region occupied by the field. Valid after place().
    Kinesis::AABB2D field_bounds {};

    /// @brief Field region, satisfying Kinesis::HasBounds.
    [[nodiscard]] Kinesis::AABB2D bounds() const noexcept { return field_bounds; }

    // =========================================================================
    // Behaviour - may be set before or after place()
    // =========================================================================

    /// @brief Shared with every copy of this field and with the handlers wired by place().
    std::shared_ptr<TextFieldBehavior> behavior = std::make_shared<TextFieldBehavior>();

    /// @brief Keep the text on one line, with Enter committing it.
    TextField& single_line(bool enabled = true)
    {
        behavior->single_line = enabled;
        return *this;
    }

    /// @brief Call @p fn with the new text after every edit, before it is drawn.
    TextField& on_change(std::function<void(const std::string&)> fn)
    {
        behavior->on_change = std::move(fn);
        return *this;
    }

    /// @brief Call @p fn with the text when Enter is pressed in a single line field.
    TextField& on_commit(std::function<void(const std::string&)> fn)
    {
        behavior->on_commit = std::move(fn);
        return *this;
    }

    /// @brief Call @p fn when Escape is pressed.
    TextField& on_cancel(std::function<void()> fn)
    {
        behavior->on_cancel = std::move(fn);
        return *this;
    }

    // =========================================================================
    // Placement
    // =========================================================================

    /**
     * @brief Register the text field element and wire text editing onto it.
     *
     * @param in_buf       Pre-created target for the text - must have
     *                     an additional_textures slot at index 0
     *                     (Element::with_text's requirement).
     * @param surface      Surface to register the element on.
     * @param bounds       NDC region: hit-test bounds and the text.
     * @param in_params    Shared render params. A default-constructed one
     *                     is allocated if null.
     * @param initial_text Starting text. Cursor starts at its end.
     * @return *this, with results populated.
     */
    MAYAFLUX_API TextField& place(
        FormaTarget in_buf,
        Surface& surface,
        Kinesis::AABB2D bounds,
        std::shared_ptr<Portal::Text::PressParams> in_params,
        std::string initial_text = {});

    /**
     * @brief Fluent creator: place this field inside an already-placed
     *        Scrollable, growing itself taller than its viewport and
     *        track()ing itself in, wired to scroll past a fixed clip.
     *
     * scroller is entirely the caller's: build and configure it first -
     * Scrollable::place(), and optionally indicator()/background_color()/
     * wheel_speed(), all fluent - then pass it here by reference. This
     * method reads scroller.bounds() for the viewport region, places this
     * field at a content region content_multiplier times that viewport's
     * height (top-aligned, same width), and calls scroller.track() with
     * this field's own buf as clip_buf and reposition() as the reflow
     * callback. The same three-call composition shown in the class doc,
     * done once here so callers building the common single-field case do
     * not have to repeat it - nothing about the viewport, its buffer, or
     * any indicator passes through this call, because Scrollable already
     * owns all of that.
     *
     * Also wires scroller.wheel_handler() onto this field's own element:
     * the field sits on top of the viewport and is added to the Layer
     * after it, so it hit-tests first, and Context::handle_scroll only
     * ever dispatches to the topmost element under the cursor - without
     * this, the wheel would do nothing while the cursor sits directly over
     * the field's own text instead of the viewport's empty margin.
     *
     * Also relate()s element_id under scroller.viewport_id, so
     * Portal::Forma::destroy(surface, element_id) tears down the
     * scroller's viewport too, even though scroller itself is never owned
     * or stored here - only its Layer-side element needs freeing this way.
     *
     * @param in_buf              Pre-created target for the field's text.
     * @param surface             Surface to register the field's element on -
     *                            must be the same Surface scroller was placed on.
     * @param scroller            Already-placed Scrollable to grow and track into.
     * @param in_params           Shared render params. A default-constructed
     *                            one is allocated if null.
     * @param initial_text        Starting text. Cursor starts at its end.
     * @param content_multiplier  Content height as a multiple of scroller's
     *                            viewport height. Default 3x: enough headroom
     *                            to type past the viewport before hitting the
     *                            limit, not so much that most content sits
     *                            unreachable below a near-empty field.
     * @return *this, with results populated.
     */
    MAYAFLUX_API TextField& scrollable(
        FormaTarget in_buf,
        Surface& surface,
        Scrollable& scroller,
        std::shared_ptr<Portal::Text::PressParams> in_params,
        std::string initial_text = {},
        float content_multiplier = 3.F);

    /**
     * @brief scrollable() with the text drawn into the scroller's own buffer.
     *
     * Needs no buffer from the caller: the field is a slice of the buffer the
     * viewport already draws into, so it is clipped with the rest. Does
     * nothing, with a warning, when @p scroller has not been placed. A
     * scroller placed on a buffer without a text slot draws no glyphs.
     */
    MAYAFLUX_API TextField& scrollable(
        Surface& surface,
        Scrollable& scroller,
        std::shared_ptr<Portal::Text::PressParams> in_params,
        std::string initial_text = {},
        float content_multiplier = 3.F);

    // =========================================================================
    // Post-placement
    // =========================================================================

    /**
     * @brief Move the field to a new NDC region, keeping its content.
     *
     * The visual half of a scroll reflow - lays the text out again and
     * resubmits it with the caret together at the new region (see the class doc's note on
     * why both are always resubmitted together), nothing else. Wire
     * directly as a Scrollable::track() reposition callback (see the class
     * doc example); Scrollable's own reflow() already pushes the matching
     * bounds_hint to the Layer, so hit-testing stays correct without this
     * needing a Layer of its own.
     *
     * @param new_bounds Shifted NDC region.
     */
    MAYAFLUX_API void reposition(Kinesis::AABB2D new_bounds);

    /**
     * @brief Replace the text, with the cursor at its end and nothing selected.
     *
     * Neither on_change nor on_commit is called. Valid after place().
     */
    MAYAFLUX_API void set_text(std::string text);

private:
    Element m_element;

    /// @brief Same value as field_bounds, behind a shared_ptr so wire()'s
    ///        already-captured Context closures see a reposition() that
    ///        happens after they were registered - the same reason params
    ///        is a shared_ptr instead of a captured-by-value copy.
    std::shared_ptr<Kinesis::AABB2D> m_live_bounds;

    /// @brief Whether the field has focus, which is when the caret is drawn.
    std::shared_ptr<bool> m_focused;

    std::weak_ptr<Layer> m_layer;

    void wire(Context& ctx);
};

} // namespace MayaFlux::Portal::Forma
