#pragma once

#include "Entry.hpp"

#include "MayaFlux/IO/Keys.hpp"

#include "MayaFlux/Kinesis/Viewport/ViewAxis.hpp"

namespace MayaFlux::Portal::Forma {

/**
 * @struct NavigatorSelection
 * @brief A chosen part of an element's content, a stretch along each axis.
 */
struct NavigatorSelection {
    Kinesis::AABB1D across;
    Kinesis::AABB1D up;

    [[nodiscard]] bool operator==(const NavigatorSelection&) const noexcept = default;
};

/**
 * @struct NavigatorOptions
 * @brief How a Navigator zooms and how its selection is marked.
 */
struct NavigatorOptions {
    /** Magnification of one scroll step. */
    double zoom_step { 1.25 };
    /** Smallest extent of content shown across. */
    double smallest_across { 1.0 };
    /** Smallest extent of content shown up. */
    double smallest_up { 1.0 };
    /** The ends of the view across stay whole multiples of this, 0 for any value. */
    double grid_across { 0.0 };
    /** As grid_across, up. */
    double grid_up { 0.0 };
    /** Colour of the selection outline. */
    glm::vec4 color { 1.F };
    /** Width of the selection outline. */
    float thickness { 2.F };
    /** Button that drags a selection and whose press clears it. Not Middle, which pans. */
    IO::MouseButtons select_button { IO::MouseButtons::Left };
};

/**
 * @class Navigator
 * @brief Selection, zoom and pan over the content an element shows.
 *
 * Works over any element of a surface and knows nothing about what it draws.
 * A drag of NavigatorOptions::select_button, Left unless said otherwise, selects
 * and its press clears. Scrolling zooms across about the pointer, and up with
 * Shift held. Middle drag pans across, and up with Shift held. Whoever draws the content
 * follows on_view and shows the axes' visible parts.
 *
 * The selection is held in content, so it stays on the same content through
 * zoom and pan, and is outlined by an element related to the one navigated.
 * The element is made interactive, and its own callbacks keep working.
 *
 * The axes say where the content lies on the surface when attached; an element
 * moved afterwards is attached again. Keep the handle: when the last copy goes,
 * input is ignored, while detach() also removes the outline. Use it from the
 * graphics thread, as Context callbacks are.
 *
 * @code
 * auto navigator = Forma::Navigator::attach(surface, id,
 *     Kinesis::ViewAxis::over({ bounds.min.x, bounds.max.x }, { 0.0, width }),
 *     Kinesis::ViewAxis::over({ bounds.min.y, bounds.max.y }, { 0.0, height }));
 * navigator.on_view([](const auto& across, const auto& up) { });
 * navigator.on_select([](const auto& selection) { });
 * @endcode
 */
class MAYAFLUX_API Navigator {
public:
    using ViewFn = std::function<void(const Kinesis::ViewAxis& across, const Kinesis::ViewAxis& up)>;
    using SelectFn = std::function<void(const std::optional<NavigatorSelection>&)>;

    Navigator() = default;

    /**
     * @brief Navigate an element of a surface.
     * @param surface Surface the element is on.
     * @param element Id of an element with a region the pointer can hit.
     * @param across  Horizontal axis, its surface stretch where the content lies.
     * @param up      Vertical axis.
     * @param options Zoom limits, grid and outline.
     * @throws std::invalid_argument When the surface has no such element, or zoom_step is not above 1.
     */
    [[nodiscard]] static Navigator attach(
        Surface& surface,
        uint32_t element,
        const Kinesis::ViewAxis& across,
        const Kinesis::ViewAxis& up,
        const NavigatorOptions& options = {});

    /** @brief Also call @p fn whenever the visible part of either axis changes. */
    void on_view(ViewFn fn);

    /**
     * @brief Also follow the selection.
     *
     * @p changed is called whenever the selection changes, during a drag
     * included. @p begin is called when a left press starts a new one, by when
     * what was selected is cleared. @p end is called once for each begin when
     * the button comes up anywhere, with the final selection, nothing for a
     * click. select() calls changed and end. Any of the three may be empty.
     */
    void on_select(SelectFn changed, SelectFn begin = {}, SelectFn end = {});

    /** @brief Also call @p fn when the navigator is detached. */
    void on_detach(std::function<void()> fn);

    /** @brief The horizontal axis. An empty navigator gives a default one. */
    [[nodiscard]] Kinesis::ViewAxis across() const;

    /** @brief The vertical axis. */
    [[nodiscard]] Kinesis::ViewAxis up() const;

    /** @brief The selection, if there is one. */
    [[nodiscard]] std::optional<NavigatorSelection> selection() const;

    /** @brief Set or clear the selection. */
    void select(const std::optional<NavigatorSelection>& chosen);

    /**
     * @brief Take new axes, as after the element moved or its content grew.
     *
     * The selection is kept in content and outlined where it now lies. Nothing
     * attached is told. Cheaper than detach() and attach(), which leaves the
     * element holding the listeners of both.
     */
    void place(const Kinesis::ViewAxis& across, const Kinesis::ViewAxis& up);

    /** @brief Show the given stretches of content, kept inside the whole. */
    void show(const Kinesis::AABB1D& across, const Kinesis::AABB1D& up);

    /** @brief Show all of the content. The selection is kept. */
    void reset_view();

    /**
     * @brief The view across, the view up and the selection as rows for make_entry_group.
     *
     * The readers do not keep the navigator alive and give "" once it is gone.
     */
    [[nodiscard]] std::vector<EntrySpec> entries() const;

    /** @brief Element id of the selection outline, 0 when empty or detached. */
    [[nodiscard]] uint32_t overlay_id() const noexcept;

    /** @brief Stop navigating, remove the outline and restore the element's interactivity. */
    void detach();

    /** @brief True while attached. */
    [[nodiscard]] explicit operator bool() const noexcept;

private:
    struct State;
    std::shared_ptr<State> m_state;
};

} // namespace MayaFlux::Portal::Forma
