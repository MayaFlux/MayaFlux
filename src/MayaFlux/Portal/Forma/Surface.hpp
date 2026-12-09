#pragma once

#include "Context.hpp"
#include "Layer.hpp"

namespace MayaFlux::Core {
class Window;
}

namespace MayaFlux::Portal::Forma {

/**
 * @struct SurfaceConfig
 * @brief The single argument every Surface-creating function in this module
 *        takes, at every level of abstraction.
 *
 * Surface, Atelier::create_surface, and Portal::Forma::create_surface all
 * take this instead of a loose (window, name) pair: when @c layer/@c ctx are
 * unset, a fresh Layer and Context are built from @c window/@c name against
 * the global EventManager and filled in; when both are already set (the
 * power-tinkerer case) they are used as-is and @c name is ignored. This type
 * must not itself reach into internal::atelier(). Only Forma.hpp/.cpp touch
 * that singleton. Building stays the job of whichever function is given
 * the config.
 */
struct SurfaceConfig {
    /// @brief Target window. Must outlive the Surface.
    std::shared_ptr<Core::Window> window;

    /**
     * @brief Image the Surface is drawn into, for a Surface with no window.
     *
     * Used when @c window is unset. The built Context has no window either:
     * its extent is the image's size and input reaches it through
     * Surface::route_input_from(). Ignored when @c window is set. A Surface
     * that has a window may still be drawn into an image by image_config().
     */
    std::shared_ptr<Portal::Graphics::ImageTarget> image;

    /**
     * @brief Part of @c image, and layer of it, that a Surface with no window draws into.
     *
     * The Surface's extent is that part's size, its batches draw into it, and
     * input routed to it is mapped into it. Unset is the whole first layer.
     */
    Kinesis::ViewportArea area;

    /**
     * @brief Unique name scoping the Context's event coroutines.
     *
     * Only consulted when @c layer/@c ctx are unset and need to be built.
     * Ignored when both are already supplied.
     */
    std::string name;

    /// @brief Pre-built Layer, constructed against @c window. Optional,
    ///        built automatically from @c name when unset.
    std::shared_ptr<Layer> layer;

    /// @brief Pre-built Context, already wired to @c window. Optional,
    ///        built automatically from @c name when unset.
    std::shared_ptr<Context> ctx;

    /**
     * @brief Whether the built-in close handling (Bridge::stop_sync plus a
     *        deferred window release, see Surface::Surface) runs. Forced
     *        true whenever on_close is set. See should_detach_on_close().
     */
    bool detach_on_close { true };

    /**
     * @brief Runs in addition to, never instead of, the built-in close
     *        handling. Setting this forces should_detach_on_close() true
     *        regardless of detach_on_close, so supplying a hook can never
     *        silently lose the window-release cleanup.
     *
     *        Context::on_close is a single slot per id, and the last write
     *        wins, so a bare replacement field here would silently clobber
     *        Surface's own close handler on first use. This field exists so
     *        that cannot happen.
     */
    std::function<void()> on_close;

    /// @brief Whether the built-in detach behavior actually runs.
    [[nodiscard]] bool should_detach_on_close() const noexcept
    {
        return detach_on_close || static_cast<bool>(on_close);
    }
};

/**
 * @class Surface
 * @brief Named owner of a (Window, Layer, Context) triple: the Forma canvas.
 *
 * In Forma, three things always travel together: a Window (the rendering
 * target and coordinate space), a Layer (the spatial registry of elements),
 * and a Context (the event router that hit-tests against the layer). They
 * are the three faces of one concept: the canvas. Surface names that
 * concept and owns the triple, so that downstream construction functions
 * accept one argument instead of three.
 *
 * Surface is not a widget toolkit, not a layout engine, not an event
 * dispatcher. It does not know what an element looks like, how a buffer
 * is built, or where bindings are routed. Construction of FormaBuffers,
 * Mapped<T>s, and Bridge registrations is the job of the free functions
 * in Forma.hpp, which take a Surface& as their canvas argument and read
 * the BufferManager, Bridge, and other module-level state from the
 * singletons established by Portal::Forma::initialize().
 *
 * The Layer and Context owned by Surface remain fully accessible through
 * the layer() and ctx() accessors. Surface is a named owner, not a wall.
 * Anything that worked against Layer or Context before continues to work
 * against surface.layer() and surface.ctx().
 *
 * Surface(SurfaceConfig) never creates the Layer or Context itself. It only
 * ever wraps ones already built. Portal::Forma::create_surface (in
 * Forma.hpp) also takes a SurfaceConfig: the default path leaves layer/ctx
 * unset, so a fresh Layer and Context are built against the global
 * EventManager from window/name and the Surface is constructed from those.
 * Set layer/ctx yourself in the same SurfaceConfig for the power-tinkerer
 * path, when you need a custom Context subclass, want to share one Layer
 * across multiple Contexts (split-pane editing), or are constructing in a
 * test against a non-global EventManager.
 *
 * @code
 * // Default path
 * auto surface = Portal::Forma::create_surface(
 *     SurfaceConfig { .window = window, .name = "plot_live" });
 *
 * auto el = Portal::Forma::create_element<float>(surface, geom, 0.5F);
 * surface.ctx().on_press(el.element.id, IO::MouseButtons::Left, ...);
 *
 * // Power-tinkerer path: pre-built layer and context
 * auto layer = std::make_shared<Layer>();
 * auto ctx = std::make_shared<MyCustomContext>(layer, window, em, "custom");
 * Surface surface(SurfaceConfig { .window = window, .layer = layer, .ctx = ctx });
 * @endcode
 */
class MAYAFLUX_API Surface {
public:
    // =========================================================================
    // Construction
    // =========================================================================

    /**
     * @brief Construct a Surface from a SurfaceConfig.
     *
     * Surface takes shared ownership of all three components. The caller is
     * responsible for ensuring the Layer and Context were constructed
     * against @c config.window. Wires the built-in close handling
     * (Bridge::stop_sync plus a deferred window release) per
     * @c config.should_detach_on_close(), then runs @c config.on_close if
     * set. See SurfaceConfig's own doc for the composition rule between
     * the two.
     *
     * @param config Window, Layer, Context, and close-handling behavior.
     */
    explicit Surface(SurfaceConfig config);

    ~Surface() = default;

    Surface(const Surface&) = default;
    Surface& operator=(const Surface&) = default;
    Surface(Surface&&) noexcept = default;
    Surface& operator=(Surface&&) noexcept = default;

    // =========================================================================
    // Accessors: the canvas is never walled off
    // =========================================================================

    /**
     * @brief Access the spatial registry.
     *
     * Anything supported by Layer is reachable here: add, remove, relate,
     * set_visible, set_bounds, set_contains, hit_test, etc.
     */
    [[nodiscard]] Layer& layer() noexcept { return *m_layer; }

    /// @copydoc layer()
    [[nodiscard]] const Layer& layer() const noexcept { return *m_layer; }

    /**
     * @brief Access the event router.
     *
     * Anything supported by Context is reachable here: on_press,
     * on_release, on_move, on_enter, on_leave, on_scroll.
     */
    [[nodiscard]] Context& ctx() noexcept { return *m_ctx; }

    /// @copydoc ctx()
    [[nodiscard]] const Context& ctx() const noexcept { return *m_ctx; }

    /**
     * @brief Access the rendering target window.
     */
    [[nodiscard]] const std::shared_ptr<Core::Window>& window() const noexcept
    {
        return m_window_ownership->window;
    }

    /**
     * @brief The picture its window shows as the cursor while it is visible. Null is the system arrow.
     *
     * Takes effect at once and holds until set again, whatever the pointer is over.
     * Pastelle::cursor_image() makes pictures. Nothing happens for a Surface with no window.
     * Use it from the thread of Context's callbacks.
     */
    void set_cursor(const std::shared_ptr<const Core::CursorImage>& image);

    /** @brief What set_cursor() last gave, or null. */
    [[nodiscard]] std::shared_ptr<const Core::CursorImage> cursor() const;

    /** @brief Whether it has a window which has not been asked to close. */
    [[nodiscard]] bool is_open() const;

    /** @brief Ask its window to close. Nothing happens when it has none that is open. */
    void request_close();

    /**
     * @brief The image this Surface is drawn into, or null when it has a window.
     */
    [[nodiscard]] const std::shared_ptr<Portal::Graphics::ImageTarget>& image() const noexcept { return m_image; }

    /**
     * @brief Pixel size of the canvas: the window's, or that of the part of the image it draws into.
     */
    [[nodiscard]] glm::uvec2 extent() const noexcept { return extent_of(window(), m_image, m_area); }

    /** @brief The layer and part of image() this Surface draws into. */
    [[nodiscard]] const Kinesis::ViewportArea& area() const noexcept { return m_area; }

    /**
     * @brief Draw and hit test this Surface through a view.
     *
     * Elements stay placed in the z = 0 plane in NDC units; the view moves
     * what shows. Its batches draw with it, and the pointer, drags and
     * callbacks come back in element coordinates, for the Surface's own window
     * input and for input routed into it. std::nullopt removes it. The batches
     * and images redraw.
     */
    void set_view(const std::optional<Kinesis::ViewTransform>& view);

    [[nodiscard]] const std::optional<Kinesis::ViewTransform>& view() const noexcept { return m_layer->view(); }

    /**
     * @brief Draw and hit test this Surface on a placed plane. See Layer::set_placement.
     */
    void set_placement(
        std::function<Kinesis::ViewTransform()> view,
        std::function<glm::mat4()> placement);

    /**
     * @brief Draw and hit test one element, and everything removed with it, on a
     *        plane of its own.
     *
     * The plane is @p placement relative to this Surface's own: under its view,
     * or its placement, as set_view() and set_placement() give them. The element
     * keeps its coordinates in that plane, is hidden by what was drawn before it
     * with depth, draws nothing seen from behind, and is hit where its plane
     * shows, ranked by distance with every other element that lies in depth.
     * Elements placed this way share the Surface's Context, so one press goes to
     * the nearest of them. Each placed element draws through a buffer of its
     * own. One made with create_buffer() keeps drawing with its own view and is
     * only hit on the plane. An empty function puts the element back.
     *
     * @code
     * surface.layer().own(item, detail);
     * surface.ctx().on_enter(item, [&surface, detail](uint32_t) { surface.layer().set_visible(detail, true); });
     * surface.ctx().on_leave(item, [&surface, detail](uint32_t) { surface.layer().set_visible(detail, false); });
     * surface.place(item, [at, view] { return Kinesis::facing_placement(*at, view()); });
     * @endcode
     *
     * @param id        Element to place. A missing id is ignored.
     * @param placement Read for every draw and event.
     */
    void place(uint32_t id, std::function<glm::mat4()> placement);

    /**
     * @brief Pixel size of a canvas given by its window or, without one, its image.
     *
     * For callbacks that must not keep the Surface alive.
     */
    [[nodiscard]] static glm::uvec2 extent_of(
        const std::shared_ptr<Core::Window>& window,
        const std::shared_ptr<Portal::Graphics::ImageTarget>& image,
        const Kinesis::ViewportArea& area = {}) noexcept;

    /**
     * @brief Send input that reaches an on-screen element into this Surface.
     *
     * For a Surface made from an image: @p element of @p host shows the image,
     * and the pointer, buttons, scroll, text and keys that reach it are passed
     * to the Context's feed_* calls, the pointer mapped from its bounds to this
     * Surface's extent, with the host's modifiers. Keys reach it while the
     * element has focus. A drag that began on the element keeps arriving after
     * the pointer leaves it, and losing focus on the host clears focus here.
     * The mapping takes the image to fill the element's bounds_hint, top edge
     * to top edge.
     *
     * To show the image on a mesh instead, give the host element the whole
     * surface as bounds and mesh_to_local() as its to_local:
     * @code
     * host_element.with_bounds(host.full())
     *     .with_to_local(mesh_to_local(view, placement, mesh, host.full()));
     * @endcode
     * A drag pauses while the pointer is off the mesh, and a mesh with
     * transparent texels still writes depth unless it discards them.
     *
     * @return False, routing nothing, when this Surface has a window or the
     *         element is missing or has no bounds_hint.
     */
    bool route_input_from(Surface& host, uint32_t element);

    /**
     * @brief Shared handles for callers that need to keep components alive
     *        independently of the Surface (background tasks, escapes into
     *        coroutines, etc.).
     */
    [[nodiscard]] const std::shared_ptr<Layer>& layer_ptr() const noexcept { return m_layer; }

    /// @copydoc layer_ptr()
    [[nodiscard]] const std::shared_ptr<Context>& ctx_ptr() const noexcept { return m_ctx; }

    // =========================================================================
    // Element registration passthrough
    // =========================================================================

    /**
     * @brief Forward an Element to layer().add() and return the Slot.
     *
     * Pure passthrough. Present so that existing patterns like
     * @code
     *   const uint32_t id = layer->add(std::move(el)).relate_to(parent).id();
     * @endcode
     * read as
     * @code
     *   const uint32_t id = surface.add(std::move(el)).relate_to(parent).id();
     * @endcode
     * without forcing the caller to reach through layer() at every step.
     */
    Layer::Slot add(Element element) { return m_layer->add(std::move(element)); }

    /**
     * @brief Forward an id to layer().remove().
     * @param id Element id to remove from the layer.
     */
    void remove(uint32_t id) { m_layer->remove(id); }

    /**
     * @brief Remove an element and all that goes with it, with its callbacks
     *        and, when Forma runs, its bindings.
     *
     * What goes with it is Layer::lifetime(). remove() leaves callbacks and
     * bindings behind.
     */
    void destroy(uint32_t id);

    /**
     * @brief destroy() every element of a list, then empty it.
     */
    void destroy(std::vector<uint32_t>& ids);

    /**
     * @brief An unseen strip where a layout divides, dragged to move the division.
     *
     * Made on the first call and moved by later ones, so it stays held while the
     * layout around it is made again. A later call keeps the function the strip was
     * made with. @p dragged is given the pointer as it moves, so lay out from your
     * next frame and not from within the call. Take it off with destroy().
     *
     * @param strip Its element, empty until the first call.
     * @param box Where it lies, in front of everything placed before.
     * @param dragged Called with the pointer while the left button drags it.
     */
    void drag_strip(std::optional<uint32_t>& strip, const Kinesis::AABB2D& box, std::function<void(glm::vec2)> dragged);

    /**
     * @brief Call a function once a frame for as long as an element lives.
     *
     * @param name Names the element that carries the calls.
     * @param fn Runs on the graphics tick. Needs Portal::Forma running.
     * @return The element. destroy() it to stop the calls.
     */
    uint32_t each_frame(const std::string& name, std::function<void()> fn);

    /**
     * @brief Move or resize an element: its hit bounds, and its text laid out
     *        for the new size or its texture drawn there.
     *
     * Geometry of the element's own is not redrawn. A missing id is ignored.
     */
    void reposition(uint32_t id, const Kinesis::AABB2D& box);

    // =========================================================================
    // Rendering
    // =========================================================================

    /**
     * @brief @p base targeting this Surface's window, or its image when it has none.
     *
     * Only the destination is set; every other field of @p base is kept.
     */
    [[nodiscard]] Portal::Graphics::RenderConfig render_config(
        Portal::Graphics::RenderConfig base = {}) const
    {
        base.target_window = window();
        if (!base.target_window && m_image) {
            base.target_images = { m_image };
        }
        return base;
    }

    /**
     * @brief @p base targeting @p target instead of this Surface's window.
     *
     * Every other field of @p base is kept.
     */
    [[nodiscard]] Portal::Graphics::RenderConfig image_config(
        const std::shared_ptr<Portal::Graphics::ImageTarget>& target,
        Portal::Graphics::RenderConfig base = {}) const
    {
        base.target_window = nullptr;
        base.target_images = { target };
        return base;
    }

    // =========================================================================
    // Named regions
    // =========================================================================

    /**
     * @brief Rect of size (@p w, @p h) at the top-left corner, inset by @p margin.
     * @param w      Width in NDC units.
     * @param h      Height in NDC units.
     * @param margin Inset from both screen edges in NDC units.
     */
    [[nodiscard]] Kinesis::AABB2D top_left(float w, float h, float margin = 0.02F) const noexcept
    {
        return { .min = { -1.F + margin, 1.F - margin - h },
            .max = { -1.F + margin + w, 1.F - margin } };
    }

    /// @copydoc top_left
    [[nodiscard]] Kinesis::AABB2D top_right(float w, float h, float margin = 0.02F) const noexcept
    {
        return { .min = { 1.F - margin - w, 1.F - margin - h },
            .max = { 1.F - margin, 1.F - margin } };
    }

    /// @copydoc top_left
    [[nodiscard]] Kinesis::AABB2D bottom_left(float w, float h, float margin = 0.02F) const noexcept
    {
        return { .min = { -1.F + margin, -1.F + margin },
            .max = { -1.F + margin + w, -1.F + margin + h } };
    }

    /// @copydoc top_left
    [[nodiscard]] Kinesis::AABB2D bottom_right(float w, float h, float margin = 0.02F) const noexcept
    {
        return { .min = { 1.F - margin - w, -1.F + margin },
            .max = { 1.F - margin, -1.F + margin + h } };
    }

    /**
     * @brief Full-width strip of height @p h along the top edge.
     * @param h      Strip height in NDC units.
     * @param margin Inset from the top and side edges in NDC units.
     */
    [[nodiscard]] Kinesis::AABB2D top_strip(float h, float margin = 0.F) const noexcept
    {
        return { .min = { -1.F + margin, 1.F - margin - h },
            .max = { 1.F - margin, 1.F - margin } };
    }

    /// @copydoc top_strip
    [[nodiscard]] Kinesis::AABB2D bottom_strip(float h, float margin = 0.F) const noexcept
    {
        return { .min = { -1.F + margin, -1.F + margin },
            .max = { 1.F - margin, -1.F + margin + h } };
    }

    /**
     * @brief Full-height strip of width @p w along the left edge.
     * @param w      Strip width in NDC units.
     * @param margin Inset from the left and vertical edges in NDC units.
     */
    [[nodiscard]] Kinesis::AABB2D left_strip(float w, float margin = 0.F) const noexcept
    {
        return { .min = { -1.F + margin, -1.F + margin },
            .max = { -1.F + margin + w, 1.F - margin } };
    }

    /// @copydoc left_strip
    [[nodiscard]] Kinesis::AABB2D right_strip(float w, float margin = 0.F) const noexcept
    {
        return { .min = { 1.F - margin - w, -1.F + margin },
            .max = { 1.F - margin, 1.F - margin } };
    }

    /// @brief Rect of size (@p w, @p h) centered on the NDC origin.
    [[nodiscard]] Kinesis::AABB2D center_rect(float w, float h) const noexcept
    {
        return { .min = { -w * 0.5F, -h * 0.5F }, .max = { w * 0.5F, h * 0.5F } };
    }

    /// @brief The entire NDC surface.
    [[nodiscard]] Kinesis::AABB2D full() const noexcept
    {
        return { .min = glm::vec2(-1.F), .max = glm::vec2(1.F) };
    }

private:
    struct WindowOwnership {
        explicit WindowOwnership(std::shared_ptr<Core::Window> value)
            : window(std::move(value))
        {
        }

        std::shared_ptr<Core::Window> window;
    };

    std::shared_ptr<WindowOwnership> m_window_ownership;
    std::shared_ptr<Portal::Graphics::ImageTarget> m_image;
    Kinesis::ViewportArea m_area;
    std::shared_ptr<Layer> m_layer;
    std::shared_ptr<Context> m_ctx;
};

/**
 * @brief Lay an element's text out for the size its bounds have on a target of @p extent pixels.
 *
 * No-op without the element, its text, bounds or an extent.
 */
MAYAFLUX_API void refit_text(Layer& layer, uint32_t id, glm::uvec2 extent);

/**
 * @brief Convert an NDC row rect into integer pixel dimensions.
 *
 * Clamps width to at least 1 pixel and height to at least the default
 * atlas pixel size to avoid degenerate layouts.
 *
 * @param window  Target window for pixel dimension calculation.
 * @param x_min   Left edge in NDC.
 * @param x_max   Right edge in NDC.
 * @param row_h   Row height in NDC units.
 */
[[nodiscard]] MAYAFLUX_API glm::uvec2 row_pixel_dims(
    const std::shared_ptr<Core::Window>& window,
    float x_min, float x_max, float row_h);

/**
 * @brief Form of row_pixel_dims() for a canvas given by its pixel @p extent,
 *        such as Surface::extent() of a Surface drawn into an image.
 */
[[nodiscard]] MAYAFLUX_API glm::uvec2 row_pixel_dims(
    glm::uvec2 extent,
    float x_min, float x_max, float row_h);

} // namespace MayaFlux::Portal::Forma
