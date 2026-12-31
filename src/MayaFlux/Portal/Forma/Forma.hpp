#pragma once

#include "LocalPoint.hpp"
#include "PickImage.hpp"
#include "Plot/DeviceBuilder.hpp"
#include "Primitives/Picker.hpp"
#include "Primitives/Present.hpp"
#include "Primitives/Prompt.hpp"
#include "Tend.hpp"

#include "MayaFlux/Transitive/Facet/AccessorSources.hpp"

namespace MayaFlux::Core {
class Session;
class SessionManager;
struct WindowCreateInfo;
}

namespace MayaFlux::Vruta {
class Event;
class Routine;
}

namespace MayaFlux::Kriya {
class BufferPipeline;
class Chimera;
class Course;
class Earshot;
struct ReflowState;
class TapSet;
template <typename Frame>
class Reflow;
}

namespace MayaFlux::Portal::Forma {

/**
 * @file Forma.hpp
 * @brief Factory free functions for the Forma surface system.
 *
 * Call initialize() once after engine startup to store BufferManager,
 * TaskScheduler, and EventManager references. Subsequent factory calls
 * require only the arguments that legitimately vary per call (Window,
 * geometry function, initial value). This matches the Portal::Text and
 * Portal::Graphics initialization contracts.
 *
 * Typical sequence:
 * @code
 * Portal::Forma::initialize(buffer_manager, scheduler, event_manager);
 *
 * auto surface = Forma::create_surface(SurfaceConfig { .window = window, .name = "hud" });
 *
 * auto el = Forma::create_element<float>(surface, geom_fn, 0.5f);
 *
 * auto bridge = Forma::create_bridge();
 * bridge.bind(el.state, envelope);
 * bridge.write(el.state, compute_proc, offsetof(PC, cutoff));
 *
 * ctx->on_press(el.element.id, IO::MouseButtons::LEFT,
 *     [](uint32_t, glm::vec2){});
 * @endcode
 */

// =============================================================================
// Lifecycle
// =============================================================================

/**
 * @brief Store engine-level references for use by all subsequent Forma calls.
 *
 * Must be called before any create_* call. Safe to call multiple times;
 * subsequent calls are no-ops and log a warning.
 *
 * @param node_graph_manager Engine NodeGraphManager. Must outlive all Forma objects.
 * @param buffer_manager  Engine BufferManager. Must outlive all Forma objects.
 * @param scheduler       Engine TaskScheduler. Must outlive all Bridge instances.
 * @param event_manager   Engine EventManager. Must outlive all Context instances.
 * @param window_manager  Engine WindowManager. Must outlive all Surface instances.
 * @return True on success, false if any argument is null.
 */
MAYAFLUX_API bool initialize(
    std::shared_ptr<Nodes::NodeGraphManager> node_graph_manager,
    std::shared_ptr<Buffers::BufferManager> buffer_manager,
    std::shared_ptr<Vruta::TaskScheduler> scheduler,
    std::shared_ptr<Vruta::EventManager> event_manager,
    std::shared_ptr<Core::WindowManager> window_manager);

/**
 * @brief Release stored references. Does not destroy any Forma objects.
 *
 * Call after all Forma objects have been destroyed, before engine shutdown.
 */
MAYAFLUX_API void shutdown();

/** @brief Whether initialize() has been called successfully. */
MAYAFLUX_API bool is_initialized();

/**
 * @brief Return the application-level Bridge instance.
 *
 * Valid only after initialize(). Lifetime is tied to the Forma module.
 */
[[nodiscard]] MAYAFLUX_API Bridge& bridge();

/**
 * @brief Access the Forma introspection subsystem.
 *
 * Returns the Inspector instance initialized alongside Bridge during
 * Portal::Forma::initialize(). The Inspector holds no state beyond
 * references to BufferManager and NodeGraphManager; it is a stable
 * entry point into the Inspect:: query functions.
 *
 * @pre Portal::Forma::initialize() must have been called.
 * @return Reference to the singleton Inspector. Lifetime is the Forma module lifetime.
 * @throws std::runtime_error if called before initialize().
 */
[[nodiscard]] MAYAFLUX_API Inspector& inspector();

// =============================================================================
// Layer
// =============================================================================

/**
 * @brief Construct a Layer and a Context wired to @p window.
 *
 * EventManager is taken from the stored initialize() state.
 * The caller owns both returned objects. The Context cancels its event
 * coroutines on destruction.
 *
 * @param window  Target window surface.
 * @param name    Unique name scoping the Context's event coroutines.
 * @return Pair of { shared_ptr<Layer>, shared_ptr<Context> }.
 */
[[nodiscard]] MAYAFLUX_API
    std::pair<std::shared_ptr<Layer>, std::shared_ptr<Context>>
    create_layer(
        const std::shared_ptr<Core::Window>& window,
        std::string name);

// =============================================================================
// Readout
// =============================================================================

/**
 * @brief Text showing a value, redrawn when the value's version changes.
 *
 * @param surface Surface to place on.
 * @param bounds  NDC rectangle of the text.
 * @param source  State to read, such as a fader's Mapped::state.
 * @param format  Text for a value. Two decimals when empty.
 * @return Id of the element, for destroy(). It takes no input.
 */
MAYAFLUX_API uint32_t readout(
    Surface& surface,
    Kinesis::AABB2D bounds,
    std::shared_ptr<MappedState<float>> source,
    std::function<std::string(float)> format = {});

// =============================================================================
// Draw target
// =============================================================================

/**
 * @brief A place for an element on @p surface to draw, with no buffer to make.
 *
 * A new slice of @p topology in the buffer the surface's elements already
 * share, drawn after the others. Hand it to Element::with_buffer for an
 * element built by hand, or to a Form factory that draws a second shape, such
 * as the handle of Geometry::stroke_slider. The slice carries the text slot,
 * so Element::with_text works on it.
 *
 * @param surface  Surface whose layer holds the shared buffer.
 * @param topology Topology of the slice.
 */
[[nodiscard]] MAYAFLUX_API FormaTarget slice(
    Surface& surface,
    Graphics::PrimitiveTopology topology = Graphics::PrimitiveTopology::TRIANGLE_LIST);

// =============================================================================
// Standalone buffer
// =============================================================================

/**
 * @brief Construct and register a FormaBuffer without creating a Mapped<T>.
 *
 * The escape hatch for content that cannot share the surface's buffer: a
 * custom shader or render config, GPU bindings, or images. Everything else
 * is placed with no buffer at all.
 *
 * The buffer triangulates, so slices of any topology draw together as one
 * batch. Elements draw into slices of it, made with FormaTarget::slice_of,
 * each carrying its own topology. BufferManager is taken from the stored
 * initialize() state.
 *
 * With the default multi-texture shader, positive vertex weights select an
 * image and negative weights select glyph coverage. A custom fragment shader
 * can use different semantics, as the plot shader does for line and point
 * geometry mixed with glyphs.
 *
 * @param render Render settings; build it with Surface::render_config, which
 *               sets the window. Textures, shaders and the rest are the
 *               caller's.
 * @return Registered, render-ready FormaBuffer.
 */
[[nodiscard]] MAYAFLUX_API
    std::shared_ptr<Buffers::FormaBuffer>
    create_buffer(Graphics::RenderConfig render);

// =============================================================================
// Element
// =============================================================================

/**
 * @brief Construct a Surface from a SurfaceConfig.
 *
 * When @p config.layer/@p config.ctx are unset, builds a fresh Layer and a
 * Context wired to @p config.window using the EventManager stored by
 * Portal::Forma::initialize, from @p config.name. Set @p config.layer/
 * @p config.ctx yourself for the power-tinkerer case (custom Context
 * subclass, shared Layer across multiple Contexts, etc.) - @p config.name is
 * ignored when both are already set.
 *
 * @param config Window, name, optional pre-built Layer/Context, and
 *               close-handling behavior.
 * @pre Portal::Forma::initialize() must have been called.
 * @return A new Surface owning the window pointer plus the Layer and
 *         Context, built fresh or supplied.
 */
[[nodiscard]] MAYAFLUX_API Surface create_surface(SurfaceConfig config);

/**
 * @brief Open and show a window, and make a Surface on it.
 * @param window The window to make. Its title must not be one in use.
 * @param name Unique name scoping the Surface's event coroutines.
 * @throws std::runtime_error When no window could be made.
 */
[[nodiscard]] MAYAFLUX_API Surface create_surface(const Core::WindowCreateInfo& window, std::string name);

/**
 * @brief Tear down an element and everything related to it.
 *
 * The symmetric counterpart to create_element/create<T>/create_text_field:
 * walks surface.layer().closure(id) (id plus every id transitively
 * related via Layer::relate, e.g. a Collapsible's attached body, a
 * Scrollable's tracked rows, or a TextField's Scrollable viewport), calls
 * Context::unbind and Bridge::unbind on each id in that closure, then
 * Layer::remove(id) - which itself cascades the Layer-side removal
 * (buffer mark_for_removal, m_elements erase, m_relations cleanup) across
 * the same closure.
 *
 * This is the one call callers should use to tear down a composed Forma
 * element. Layer::remove(id) alone is still available for callers that
 * only need the Layer-side cascade with no Context/Bridge involvement.
 *
 * @param surface Surface owning the Layer, Context, and (via the module
 *                Bridge) the bindings @p id may participate in.
 * @param id      Element id to remove, as returned by layer().add()/Slot::id().
 */
MAYAFLUX_API void destroy(Surface& surface, uint32_t id);

/**
 * @brief Create a live plot in a new window.
 *
 * Creates the window, shows it, constructs the Surface, and places the plot
 * in a slice of one batch. Background, legend swatches and labels use slices
 * of that batch; a plot with labels selects the glyph-capable plot shader.
 * Returns the Mapped<shared_ptr<PlotContainer>> from Plot::place, plus the
 * Surface owning the window and layer.
 *
 * Nothing syncs the plot on its own. Register a live one to be synced each frame,
 * or call sync() at your own rate:
 * @code
 * auto [el, surface] = Portal::Forma::plot("Live", 1280, 720, container, spec);
 * Portal::Forma::bridge().register_element(surface.layer(), el);
 * @endcode
 *
 * @param title      Window title.
 * @param width      Window width in pixels.
 * @param height     Window height in pixels.
 * @param container  Ready PlotContainer from Plot::source().build().
 * @param spec       SeriesSpec from Plot::series()...done().
 * @return Pair of { Mapped<shared_ptr<PlotContainer>>, Surface } for the created plot.
 */
[[nodiscard]] MAYAFLUX_API
    std::pair<Mapped<std::shared_ptr<Kakshya::PlotContainer>>, Surface>
    plot(
        std::string title,
        uint32_t width,
        uint32_t height,
        std::shared_ptr<Kakshya::PlotContainer> container,
        Plot::SeriesSpec spec);

/**
 * @brief Create a window showing values in device memory.
 *
 * Creates the window, shows it, constructs the Surface and places the design's plot and
 * frame. The plot is driven by the Bridge from the start: write its state() to change it.
 *
 * @code
 * auto [plot, surface] = Portal::Forma::plot("Levels", 1280, 720,
 *     Plot::device(storage.source()).line().range(-1.F, 1.F).y_ticks(5).done());
 * @endcode
 *
 * @throws As Plot::DevicePlot::place.
 */
[[nodiscard]] MAYAFLUX_API
    std::pair<Plot::DevicePlot, Surface>
    plot(
        std::string title,
        uint32_t width,
        uint32_t height,
        const Plot::DevicePlotDesign& design);

// =============================================================================
// Introspection
// =============================================================================

// Every object has one window. Inspecting it again shows that window, and opens a new one once it was
// closed or destroyed. Windows that would have the same title are numbered.

/**
 * @brief Open a window on the whole node graph, or show the one that is open.
 *
 * It has one diagram of every node and network up to the channels they are on, and a list of them for each token, from which
 * each opens in a window of its own. It follows what is added and removed.
 * @return The view, or null when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect_node_graph();

/**
 * @brief Open a window on all buffers, or show the one that is open.
 *
 * It has one diagram of every buffer with what fills it, up to the channels it is sent to or the windows and images it is drawn
 * into, and a list of them by token and channel, from which each opens in a window of its own. It follows what is added and
 * removed. The buffers Forma draws with are left out.
 * @return The view, or null when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect_buffers();

/**
 * @brief Open a window on the TaskScheduler, or show the one that is open.
 *
 * It counts the tasks of each token, and shows every chain with its steps, every pattern with its gaps and values, and whatever
 * else a routine keeps in a struct with MF_DESCRIBE. Each opens in a window of its own. It follows what starts and ends.
 * @return The view, or null when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect_scheduler();

/**
 * @brief Open a window on the EventManager, or show the one that is open.
 *
 * It has every window with the keys, buttons and events its handlers wait for, and every BroadcastSource and NetworkSource with
 * its listeners. The handlers Forma and Nexus add are among them. It follows what is added and cancelled.
 * @return The view, or null when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect_events();

/**
 * @brief Open a window on a node: what it puts out as a live plot, its modulators as a diagram, and each of them below.
 *
 * A node that writes for the GPU shows what it holds instead: its topology and its vertices as a table, or a texture's size.
 *
 * Pressing a plot opens it large, where the wheel zooms and a middle drag pans. The node is not run for it and not
 * kept alive. The windows of several nodes of a type are numbered.
 * @return The view, or null for a null node or when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect(const std::shared_ptr<Nodes::Node>& node);

/**
 * @brief Open a window on a buffer.
 *
 * An audio buffer has the block it holds as a live plot, and its default processor and those of its chain as a diagram, in the
 * order they run. Where slices of a stream are read into it, as for a sampler, each voice is there with where it reads. A graphics buffer has the diagram from the node or network that fills it to the windows and images it is
 * drawn into, its RenderConfig with the names of its shaders, and the shaders that run on it, and opens the inspection of what
 * fills it. Its vertices are read from the device where that does not show them.
 */
MAYAFLUX_API void inspect(const std::shared_ptr<Buffers::Buffer>& buf);

/**
 * @brief Open a window on a network: its last block and its elements' outputs as plots, and how it is joined together as diagrams.
 *
 * One diagram has the nodes and networks that feed it and its operators, in the order they run. Another has its elements
 * and what they do to each other, such as coupled modes, a slot's children or a slot derived from others. Its controls
 * are shown with what feeds them, and its operators have theirs and their vertices. The network is not run for it and not kept alive.
 * @return The view, or null for a null network or when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect(const std::shared_ptr<Nodes::Network::NodeNetwork>& net);

/**
 * @brief Open a window on a routine: where a chain or a pattern is, or what another keeps with set_state().
 *
 * @code
 * Kriya::EventChain chain(get_scheduler());
 * chain.then(open, 0.5).then(close, 0.25).times(4).start();
 * Portal::Forma::inspect(chain.routine());
 * @endcode
 * @return The view, or null for a null routine or when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect(const std::shared_ptr<Vruta::Routine>& routine);

/**
 * @brief Open a window on a course: what it does, its time in its range and as a trace, its markers and its controls.
 * @return The view, or null for a null course or when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect(const std::shared_ptr<Kriya::Course>& course);

/**
 * @brief Open a window on a pipeline: its operations as a diagram from what they read to what they write, its buffers and its branches.
 *
 * Those of a sampler or an Earshot are among the tasks of inspect_scheduler().
 * @return The view, or null for a null pipeline or when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect(const std::shared_ptr<Kriya::BufferPipeline>& pipeline);

/**
 * @brief Open a window on a Chimera: what feeds each layer, the moment it is at, its buffer and its pipeline.
 * @return The view, or null for an empty set or when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect(const Kriya::Chimera& layers);

/**
 * @brief Open a window on an Earshot: what each cut hears, what is given it, who is busy and what was dropped.
 * @return The view, or null for a null Earshot or when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect(const std::shared_ptr<Kriya::Earshot>& earshot);

/**
 * @brief Open a window on a TapSet: each tap from its stream to the channels it sounds on, whether it has entered, its speed and its level.
 *
 * It is not among the tasks of inspect_scheduler(), where its samplers and its entries are.
 * @return The view, or null for an empty set or when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect(const Kriya::TapSet& taps);

/**
 * @brief Open a window on a session: what it has now, from its nodes to its channels and windows, how many of each kind, and its code.
 *
 * Its nodes, networks, buffers and tasks open in windows of their own. It follows what the session registers and what is released.
 * The view asks @p sessions as it is drawn, so while it is open, change sessions from an event or a FRAME_ACCURATE task.
 *
 * @code
 * Portal::Forma::inspect(get_session_manager(), tones);
 * @endcode
 * @return The view, or null for a null session or manager, or when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect(
    const std::shared_ptr<Core::SessionManager>& sessions, const std::shared_ptr<Core::Session>& session);

/** @brief The window of inspect(reflow), for what is known by @p of and answers @p read. */
MAYAFLUX_API std::shared_ptr<Presented> inspect_reflow(
    const std::shared_ptr<const void>& of, std::function<std::optional<Kriya::ReflowState>()> read);

/**
 * @brief Open a window on a reflow of any frames: its counts, its courses as a diagram, and each of them below.
 * @return The view, or null for a null reflow or when Forma is not running.
 */
template <typename Frame>
std::shared_ptr<Presented> inspect(const std::shared_ptr<Kriya::Reflow<Frame>>& reflow)
{
    return inspect_reflow(reflow, [weak = std::weak_ptr<Kriya::Reflow<Frame>>(reflow)] {
        const auto held = weak.lock();
        return held ? std::optional(held->state()) : std::nullopt;
    });
}

/**
 * @brief Open a window on an event: the window or the source it listens to and what it waits for there, or what it keeps with set_state().
 * @param name Window title, "Event" when empty.
 * @return The view, or null for a null event or when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect(const std::shared_ptr<Vruta::Event>& ev, std::string_view name = {});

/**
 * @brief The options inspect() shows a tree with, to change some of them and keep the rest.
 *
 * It scrolls, with a bar, and shows the Note of the value the pointer is over. Lists of numbers are drawn in their rows and open large when pressed, taller
 * and read more often when they are Live, and a Diagram is drawn as one. More than
 * four subtrees with the same values are a table. The tree and its subtrees start open, and what is below them closed.
 */
[[nodiscard]] MAYAFLUX_API PresentOptions inspect_options();

/**
 * @brief Open a window presenting a tree.
 *
 * With a title that a tree is shown under already, that window shows this one instead. Without a title it
 * is always a window of its own.
 * @param tree What to show.
 * @param title Window title, the tree's name when empty.
 * @param options As present() takes them, such as the grips to offer.
 * @return The view, or null when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect(AccessorTree tree, std::string_view title = {}, PresentOptions options = inspect_options());

/**
 * @brief Open the one window for an object, or show it when it is open.
 * @param of The object, known by its address and held weakly.
 * @param describe Makes the tree to show. Called only when there is none to show yet.
 * @param title Window title, the tree's name when empty.
 * @param options As present() takes them. Those of an open window stay as they are.
 * @param width Of the window, in pixels.
 * @return The view, or null for a null object or when Forma is not running.
 */
MAYAFLUX_API std::shared_ptr<Presented> inspect_object(const std::shared_ptr<const void>& of, const std::function<AccessorTree()>& describe,
    std::string_view title = {}, PresentOptions options = inspect_options(), uint32_t width = 480);

/**
 * @brief Open a window on any struct with MF_DESCRIBE, or any host of controls, with nothing registered.
 *
 * A host shows its controls, other types their members. Nodes, networks, buffers
 * and events keep their own inspections above; pass controls(object) to see one's
 * controls.
 */
template <typename T>
    requires(Reflect::Described<T> || ControlHost<T>)
    && (!std::derived_from<T, Nodes::Node>) && (!std::derived_from<T, Nodes::Network::NodeNetwork>)
    && (!std::derived_from<T, Buffers::Buffer>) && (!std::derived_from<T, Vruta::Event>)
std::shared_ptr<Presented> inspect(const std::shared_ptr<T>& object, std::string_view title = {}, PresentOptions options = inspect_options())
{
    if constexpr (ControlHost<T>) {
        return inspect_object(object, [&object] { return controls(object); }, title, std::move(options));
    } else {
        return inspect_object(object, [&object] { return members(object); }, title, std::move(options));
    }
}

} // namespace MayaFlux::Portal::Forma
