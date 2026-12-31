#pragma once

#include "MayaFlux/Portal/Forma/Bridge.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Mapped.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Scrollable.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"

#include "MayaFlux/Portal/Forma/Plot/Plot.hpp"

#include "MayaFlux/Portal/Text/AtlasImage.hpp"

namespace MayaFlux::Nodes {
class NodeGraphManager;
}

namespace MayaFlux::Core {
class Window;
class WindowManager;
struct WindowCreateInfo;
}

namespace MayaFlux::Vruta {
class TaskScheduler;
class EventManager;
}

namespace MayaFlux::Buffers {
class BufferManager;
}

namespace MayaFlux::Portal::Forma {

class Inspector;

namespace internal {

    constexpr size_t k_capacity_bytes = 4096;

    /// @brief Text slots every batch declares.
    inline constexpr uint32_t k_text_slots = 4;

    /// @brief Picture slots every batch declares after its text slots, texture slots 4 to 7.
    inline constexpr uint32_t k_picture_slots = 4;

    /**
     * @class Atelier
     * @brief Process-wide Forma workshop. Not part of the public surface.
     *
     * Holds the engine references stored by Portal::Forma::initialize and
     * owns every construction path that depends on them: buffers, layers,
     * contexts, surfaces, elements, windows.
     *
     * Everything under Internal/ is implementation detail and carries no
     * stability guarantee. The public entry points in Forma.hpp are thin
     * wrappers over the methods here. User code calls those, not these.
     *
     * Lifetime follows the Portal::Graphics singleton contract: the Meyers
     * instance is never destroyed, and shutdown() releases the held
     * references explicitly before static teardown.
     */
    class MAYAFLUX_API Atelier {
    public:
        static Atelier& instance();

        Atelier(const Atelier&) = delete;
        Atelier& operator=(const Atelier&) = delete;
        Atelier(Atelier&&) = delete;
        Atelier& operator=(Atelier&&) = delete;

        // =====================================================================
        // Lifecycle
        // =====================================================================

        bool initialize(
            std::shared_ptr<Nodes::NodeGraphManager> node_graph_manager,
            std::shared_ptr<Buffers::BufferManager> buffer_manager,
            std::shared_ptr<Vruta::TaskScheduler> scheduler,
            std::shared_ptr<Vruta::EventManager> event_manager,
            std::shared_ptr<Core::WindowManager> window_manager);

        void shutdown();

        [[nodiscard]] bool is_initialized() const noexcept { return m_initialized; }

        /**
         * @brief Bridge instance constructed during initialize.
         * @throws std::runtime_error if called before initialize().
         */
        [[nodiscard]] Bridge& bridge();

        /**
         * @brief Inspector instance constructed during initialize.
         * @throws std::runtime_error if called before initialize().
         */
        [[nodiscard]] Inspector& inspector();

        /** @brief The node graph given to initialize(), or null. */
        [[nodiscard]] const std::shared_ptr<Nodes::NodeGraphManager>& node_graph_manager() const noexcept { return m_node_graph_manager; }

        /** @brief The buffer manager given to initialize(), or null. */
        [[nodiscard]] const std::shared_ptr<Buffers::BufferManager>& buffer_manager() const noexcept { return m_buffer_manager; }

        /** @brief The scheduler given to initialize(), or null. */
        [[nodiscard]] const std::shared_ptr<Vruta::TaskScheduler>& scheduler() const noexcept { return m_scheduler; }

        /** @brief The event manager given to initialize(), or null. */
        [[nodiscard]] const std::shared_ptr<Vruta::EventManager>& event_manager() const noexcept { return m_event_manager; }

        /**
         * @brief The GPU image of @p atlas, shared by every text slice drawing from it.
         *
         * One per atlas, so slices on different atlases never replace each
         * other's image, and a growth of an atlas is seen by all text on it at
         * once. Released by shutdown().
         */
        [[nodiscard]] Text::AtlasImage& atlas_image(const Text::GlyphAtlas& atlas)
        {
            return m_atlas_images[&atlas];
        }

        /**
         * @brief Text slot of @p atlas, the same in every batch, so a slice
         *        keeps its slot when it moves to another one.
         *
         * The default atlas holds slot 0. Others take the next free slot, then
         * one whose atlas no text draws from any more, and slot 0 when every
         * one is in use.
         */
        [[nodiscard]] uint32_t atlas_slot(const Text::GlyphAtlas& atlas);

        // =====================================================================
        // Construction
        // =====================================================================

        /** @brief @p title, or the title with the first number that no open window has. */
        [[nodiscard]] std::string free_title(const std::string& title) const;

        /**
         * @brief Whether a window is there to be shown.
         *
         * False once it was closed, by its user or by request_close(), and once the
         * WindowManager destroyed it, which a window itself does not always say.
         */
        [[nodiscard]] bool is_open(const std::shared_ptr<Core::Window>& window) const;

        /**
         * @brief Create a window through the stored WindowManager and show it.
         *
         * Present so that callers needing a window do not reach the manager
         * directly.
         *
         * @throws std::runtime_error When Forma is not initialized, or the manager
         *         makes no window, as for a title already in use.
         */
        [[nodiscard]] std::shared_ptr<Core::Window> create_window(
            const Core::WindowCreateInfo& info);

        /**
         * @brief The single buffer construction path.
         *
         * Registers a FormaBuffer with the stored BufferManager under
         * GRAPHICS_BACKEND and sets up rendering. The buffer always triangulates
         * with TRIANGLE_LIST: what it draws is expressed by the topology of the
         * slices made on it with FormaTarget::slice_of. Line and point slices
         * are milled into NDC ribbons whose scalar is a width in pixels of the
         * window's height at creation.
         *
         * @param render Render settings; build it with Surface::render_config.
         *               Its topology and triangulate are set here.
         */
        [[nodiscard]] std::shared_ptr<Buffers::FormaBuffer> create_buffer(
            Graphics::RenderConfig render);

        /**
         * @brief A new buffer for shared Forma content, not registered with
         *        any Layer.
         *
         * Plain geometry, text and plot series draw as slices of it. Its
         * fragment shader reads a negative vertex weight as glyph coverage and
         * every other weight as nothing, so line widths and point sizes in the
         * weight slot are safe. The "text" slot is bound at creation to the
         * default glyph atlas image, or to an empty one-pixel image when there
         * is no default atlas yet, because a draw is skipped while a binding
         * the shader uses has nothing to write. TextSlice binds the real image
         * on first use.
         *
         * Callers that need their own shader or textures build a buffer with
         * create_buffer instead.
         *
         * @param surface  Surface whose window the buffer draws to.
         * @param priority Draw priority of the buffer; higher draws later.
         */
        [[nodiscard]] std::shared_ptr<Buffers::FormaBuffer> create_batch(
            const Surface& surface, int64_t priority = 0);

        /**
         * @brief create_batch for an already resolved destination in @p render.
         */
        [[nodiscard]] std::shared_ptr<Buffers::FormaBuffer> create_batch(
            Graphics::RenderConfig render, int64_t priority = 0);

        /**
         * @brief The buffer everything placed on @p surface without a buffer
         *        of its own draws into.
         *
         * Held by the surface's Layer and made on first use, and again when
         * the last slice of the previous one was retired. Elements draw in the
         * order they were placed, so hit order and draw order agree.
         */
        [[nodiscard]] std::shared_ptr<Buffers::FormaBuffer> surface_batch(Surface& surface);

        /**
         * @brief A new slice of surface_batch(), of @p topology.
         */
        [[nodiscard]] FormaTarget batch_slice(Surface& surface, Graphics::PrimitiveTopology topology);

        /**
         * @brief The buffer elements of @p surface's Layer drawn into @p target share.
         *
         * Held by the Layer next to its window buffer, one per target. The
         * surface's window is not used; the buffer draws into the image only.
         * Elements in it are not hit-tested by pointer events, since the image
         * is not where the pointer is.
         */
        [[nodiscard]] std::shared_ptr<Buffers::FormaBuffer> surface_batch(
            Surface& surface, const std::shared_ptr<Graphics::ImageTarget>& target);

        /**
         * @brief A new slice of surface_batch(surface, target), of @p topology.
         */
        [[nodiscard]] FormaTarget batch_slice(
            Surface& surface,
            const std::shared_ptr<Graphics::ImageTarget>& target,
            Graphics::PrimitiveTopology topology);

        /**
         * @brief A new buffer for content a Scrollable clips, drawn above the
         *        surface's shared buffer and anything raised before it.
         *
         * Not registered with the Layer: the scissor belongs to its render
         * processor, so nothing else may draw into it.
         */
        [[nodiscard]] std::shared_ptr<Buffers::FormaBuffer> create_scroll_batch(Surface& surface);

        /**
         * @brief What Surface::place() does: give an element, and everything
         *        removed with it, a plane of its own, or put them back.
         *
         * Slices move into a buffer kept for the element, one per destination,
         * which follows the composed view; put back, each returns to the buffer
         * it came from, or to the surface's shared buffer when that one is gone.
         */
        void place(Surface& surface, uint32_t id, const std::function<glm::mat4()>& placement);

        /**
         * @brief Construct a Layer and a Context wired to @p window.
         *
         * The Context is stored so its event coroutines outlive the call.
         */
        [[nodiscard]] std::pair<std::shared_ptr<Layer>, std::shared_ptr<Context>>
        create_layer(const std::shared_ptr<Core::Window>& window, std::string name);

        /**
         * @brief Build a Surface from a SurfaceConfig, creating Layer and
         *        Context when config.layer/config.ctx are unset.
         */
        [[nodiscard]] Surface create_surface(SurfaceConfig config);

        /**
         * @brief Build a window through create_window, then a Surface on it.
         *
         * One step further back than create_surface(SurfaceConfig): for
         * when there is no window yet either. Uses default close-handling
         * behavior (SurfaceConfig::detach_on_close true, no on_close). Call
         * create_surface(SurfaceConfig) directly instead when that needs
         * configuring.
         */
        [[nodiscard]] Surface create_surface(
            const Core::WindowCreateInfo& window_info, std::string name);

        /**
         * @brief create_element as a slice of the surface's shared buffer, of
         *        @p topology, followed by one sync so bounds_hint and contains
         *        from the geometry function reach the Layer before the first
         *        frame.
         */
        template <typename T>
        [[nodiscard]] Mapped<T> create_element(
            Surface& surface,
            GeometryFn<T> geom,
            T initial,
            Graphics::PrimitiveTopology topology = Graphics::PrimitiveTopology::TRIANGLE_STRIP,
            std::function<float(T)> project = {})
        {
            return create_element<T>(
                surface, batch_slice(surface, topology),
                std::move(geom), std::move(initial), std::move(project));
        }

        /**
         * @brief create_element writing into @p target, which may be a slice
         *        shared with other elements.
         */
        template <typename T>
        [[nodiscard]] Mapped<T> create_element(
            Surface& surface,
            FormaTarget target,
            GeometryFn<T> geom,
            T initial,
            std::function<float(T)> project = {})
        {
            auto mapped = make_mapped<T>(
                std::move(initial), std::move(geom), std::move(target));
            mapped.element.id = surface.layer().add(mapped.element);
            bridge().register_element(
                surface.layer(), mapped, std::move(project));

            mapped.sync(&surface.layer());

            return mapped;
        }

        /**
         * @brief Register mapped's element for scroll reflow in panel.
         *
         * When reposition is empty, one is built from mapped's own buffer,
         * geometry_fn, and state: it reruns geometry_fn unconditionally
         * (assumes the Form was built with live_offset wired to panel's own
         * offset, so it reads the new position itself) and pushes the
         * resulting bounds_hint/contains to layer. These are the same two
         * effects Mapped<T>::sync(Layer*) has, replicated rather than
         * called through, so the closure captures only independently-owned
         * pieces (buffer and state are shared_ptr, geometry_fn is a
         * copyable std::function), never a pointer back to mapped itself,
         * since the closure outlives this call, stored inside panel.
         *
         * @param panel       Scrollable to track into.
         * @param layer       Layer both panel and mapped's element were
         *                    registered on.
         * @param mapped      Element to track. Only buffer/geometry_fn/
         *                    state/element.id are read, nothing is stored.
         *                    Its buffer is scissored to the panel's viewport,
         *                    so it is not drawn outside it.
         * @param base_bounds mapped's current on-screen NDC bounds.
         * @param reposition  Called with the scrolled bounds on every
         *                    scroll. Built as described above when empty.
         */
        template <typename T>
        void track(
            Scrollable& panel,
            Layer& layer,
            const Mapped<T>& mapped,
            Kinesis::AABB2D base_bounds,
            std::function<void(Kinesis::AABB2D)> reposition = {})
        {
            if (!reposition) {
                auto buffer = mapped.element.buffer;
                auto geometry_fn = mapped.geometry_fn;
                auto state = mapped.state;
                auto id = mapped.element.id;
                auto* layer_ptr = &layer;

                reposition = [buffer, geometry_fn, state, id, layer_ptr](Kinesis::AABB2D) {
                    if (!geometry_fn || !state)
                        return;

                    std::vector<uint8_t> bytes;
                    Element el;
                    el.id = id;
                    geometry_fn(state->value, bytes, el);
                    if (buffer)
                        buffer.submit(bytes);

                    if (el.bounds_hint)
                        layer_ptr->set_bounds(id, *el.bounds_hint);
                    if (el.contains)
                        layer_ptr->set_contains(id, el.contains);
                };
            }

            panel.track(layer, mapped.element.id, base_bounds, std::move(reposition), mapped.element.buffer);
        }

        /**
         * @brief Create and place every adornment declared on @p spec.
         *
         * Makes a target for each axis label, tick label, legend swatch, and
         * legend label, then hands each to the corresponding Plot placement
         * function. Each adornment is related to @p relate_to so removal and
         * visibility cascade from the series element.
         *
         * Lives here rather than in Plot because it constructs buffers,
         * which requires the BufferManager. Plot composes placement from
         * arguments it is given.
         *
         * @param surface   Surface to place on.
         * @param spec      Series spec carrying the adornment declarations.
         * @param relate_to Element id the adornments are related to.
         * @param batch     Buffer for swatches and labels. One made by
         *                  create_buffer needs a text slot and forma_plot.frag
         *                  for labels. When empty, the surface's shared buffer.
         */
        void place_adornments(
            Surface& surface,
            const Plot::SeriesSpec& spec,
            uint32_t relate_to,
            const std::shared_ptr<Buffers::FormaBuffer>& batch = {});

        /**
         * @brief Place the background behind a data element, then its adornments.
         *
         * The background declared by @p spec, if any, is related to @p data_id and
         * sent behind everything, and place_adornments() places the labels, ticks
         * and legend. The data element is the caller's.
         *
         * @param surface Surface to place on.
         * @param spec    Series spec carrying the background and adornment declarations.
         * @param data_id Element the frame belongs to.
         * @param batch   Buffer for the frame. When empty, the surface's shared buffer.
         */
        void place_frame(
            Surface& surface,
            const Plot::SeriesSpec& spec,
            uint32_t data_id,
            const std::shared_ptr<Buffers::FormaBuffer>& batch = {});

        /**
         * @brief A 1x1 image with every channel and its alpha at zero, bound in a picture slot that holds no image.
         *
         * Null before the TextureLoom is up.
         */
        [[nodiscard]] std::shared_ptr<Core::VKImage> transparent_image();

    private:
        Atelier();
        ~Atelier();

        [[nodiscard]] std::shared_ptr<Core::VKImage> text_image();

        std::shared_ptr<Nodes::NodeGraphManager> m_node_graph_manager;
        std::shared_ptr<Buffers::BufferManager> m_buffer_manager;
        std::shared_ptr<Vruta::TaskScheduler> m_scheduler;
        std::shared_ptr<Vruta::EventManager> m_event_manager;
        std::shared_ptr<Core::WindowManager> m_window_manager;

        std::unique_ptr<Bridge> m_bridge;
        std::unique_ptr<Inspector> m_inspect;
        std::unordered_map<const Text::GlyphAtlas*, Text::AtlasImage> m_atlas_images;
        std::shared_ptr<Core::VKImage> m_text_fallback;
        std::shared_ptr<Core::VKImage> m_transparent;
        std::vector<const Text::GlyphAtlas*> m_atlas_slots;

        bool m_initialized {};
    };

    /// @brief Accessor for the process-wide Atelier.
    inline Atelier& atelier() { return Atelier::instance(); }

} // namespace internal
} // namespace MayaFlux::Portal::Forma
