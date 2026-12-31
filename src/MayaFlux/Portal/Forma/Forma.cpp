#include "Forma.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Core/SessionManager.hpp"
#include "MayaFlux/Core/Windowing/WindowManager.hpp"
#include "MayaFlux/Nodes/NodeGraphManager.hpp"
#include "MayaFlux/Transitive/Memory/Persist.hpp"
#include "MayaFlux/Vruta/EventManager.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

#include "MayaFlux/Nodes/Network/NodeNetwork.hpp"

#include "Inspect/BufferInspect.hpp"
#include "Inspect/CourseInspect.hpp"
#include "Inspect/EarshotInspect.hpp"
#include "Inspect/GraphInspect.hpp"
#include "Inspect/Inspector.hpp"
#include "Inspect/NetworkInspect.hpp"
#include "Inspect/NodeInspect.hpp"
#include "Inspect/PipelineInspect.hpp"
#include "Inspect/RoutineInspect.hpp"
#include "Inspect/SessionInspect.hpp"
#include "Inspect/TapSetInspect.hpp"
#include "Primitives/Grips.hpp"

#include "MayaFlux/Kakshya/Source/PlotContainer.hpp"
#include "MayaFlux/Kriya/BufferPipeline.hpp"
#include "MayaFlux/Kriya/Chimera.hpp"
#include "MayaFlux/Kriya/Earshot.hpp"
#include "MayaFlux/Kriya/Reflow.hpp"
#include "MayaFlux/Kriya/TapSet.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    /** One window of the inspector, and what it is on. */
    struct Opened {
        std::weak_ptr<const void> of;
        bool tree {}; ///< Of a tree given as it is, known by its title
        std::string title; ///< As it was asked for
        std::weak_ptr<Core::Window> window;
        std::unique_ptr<Surface> surface;
        std::weak_ptr<Presented> view;
        std::function<void()> discard; ///< Lets go of what draws it, where that is not a view
    };

    std::vector<Opened> g_opened;

    constexpr uint32_t k_inspect_w = 480;
    constexpr uint32_t k_inspect_h = 900;
    constexpr uint32_t k_inspect_node_w = 900;

    /** Forget the windows that are gone, with what still ran for them. */
    void forget_closed()
    {
        auto& atelier = internal::atelier();
        for (size_t i = 0; i < g_opened.size();) {
            if (atelier.is_open(g_opened[i].window.lock())) {
                ++i;
                continue;
            }
            const Opened gone = std::move(g_opened[i]);
            g_opened.erase(g_opened.begin() + static_cast<std::ptrdiff_t>(i));
            if (const auto view = gone.view.lock())
                view->close();
            atelier.bridge().stop_sync(gone.surface->layer());
            if (gone.discard)
                gone.discard();
            gone.surface->layer().clear();
        }
    }

    /** The open window @p matches finds, brought up, or null. */
    template <typename Matches>
    Opened* find_open(const Matches& matches)
    {
        forget_closed();
        const auto found = std::ranges::find_if(g_opened, matches);
        if (found == g_opened.end())
            return nullptr;
        found->window.lock()->show();
        return &*found;
    }

    Opened& open_window(std::weak_ptr<const void> of, const std::string& title, uint32_t width)
    {
        auto& atelier = internal::atelier();
        const std::string free = atelier.free_title(title);
        auto surface = std::make_unique<Surface>(atelier.create_surface(
            Core::WindowCreateInfo { .title = free, .width = width, .height = k_inspect_h }, free));
        const auto window = surface->window();
        return g_opened.emplace_back(Opened { .of = std::move(of), .tree = false, .title = title, .window = window, .surface = std::move(surface), .view = {}, .discard = {} });
    }

    bool can_inspect(bool there)
    {
        if (there && internal::atelier().is_initialized())
            return true;
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Forma::inspect: {}", there ? "Portal::Forma is not running" : "there is nothing to inspect");
        return false;
    }

    auto on(const std::shared_ptr<const void>& of)
    {
        return [&of](const Opened& one) { return one.of.lock() == of; };
    }

    /** One window for @p of, drawn by an InspectResult that @p build makes. */
    template <typename Build>
    void inspect_rows(const std::shared_ptr<const void>& of, const std::string& title, const Build& build)
    {
        if (!can_inspect(of != nullptr) || find_open(on(of)))
            return;
        auto& opened = open_window(of, title, k_inspect_w);
        LayoutCursor cursor;
        const std::shared_ptr<InspectResult> result = build(*opened.surface, cursor);
        opened.discard = [result] { internal::atelier().inspector().destroy(*result); };
        internal::atelier().bridge().spawn_sync(opened.surface->layer(),
            result->group.header.header_id, [result] { result->tap_all(); });
    }

    /** A result the Inspector keeps itself. */
    std::shared_ptr<InspectResult> kept(InspectResult& result)
    {
        return { &result, [](InspectResult*) { } };
    }

} // namespace

// =============================================================================
// Lifecycle
// =============================================================================

bool initialize(
    std::shared_ptr<Nodes::NodeGraphManager> node_graph_manager,
    std::shared_ptr<Buffers::BufferManager> buffer_manager,
    std::shared_ptr<Vruta::TaskScheduler> scheduler,
    std::shared_ptr<Vruta::EventManager> event_manager,
    std::shared_ptr<Core::WindowManager> window_manager)
{
    return internal::atelier().initialize(
        std::move(node_graph_manager), std::move(buffer_manager),
        std::move(scheduler), std::move(event_manager), std::move(window_manager));
}

void shutdown()
{
    g_opened.clear();

    internal::atelier().shutdown();
}

bool is_initialized() { return internal::atelier().is_initialized(); }

Bridge& bridge() { return internal::atelier().bridge(); }

Inspector& inspector() { return internal::atelier().inspector(); }

// =============================================================================
// Layer
// =============================================================================

std::pair<std::shared_ptr<Layer>, std::shared_ptr<Context>>
create_layer(const std::shared_ptr<Core::Window>& window, std::string name)
{
    return internal::atelier().create_layer(window, std::move(name));
}

Surface create_surface(SurfaceConfig config)
{
    return internal::atelier().create_surface(std::move(config));
}

Surface create_surface(const Core::WindowCreateInfo& window, std::string name)
{
    return internal::atelier().create_surface(window, std::move(name));
}

void destroy(Surface& surface, uint32_t id)
{
    surface.destroy(id);
}

uint32_t readout(
    Surface& surface,
    Kinesis::AABB2D bounds,
    std::shared_ptr<MappedState<float>> source,
    std::function<std::string(float)> format)
{
    if (!source) {
        MF_ERROR(Journal::Component::Portal, Journal::Context::API, "Forma::readout: no state to read");
        return 0;
    }
    if (!format)
        format = [](float value) { return std::format("{:.2f}", value); };

    const glm::uvec2 extent = surface.extent();
    const glm::vec2 size = (bounds.max - bounds.min) * 0.5F * glm::vec2(extent);
    const Portal::Text::PressParams params {
        .color = { 1.F, 1.F, 1.F, 1.F },
        .render_bounds = glm::uvec2(glm::max(size, glm::vec2(1.F))),
    };

    Element element = Element {}.with_buffer(slice(surface)).non_interactive();
    element.with_text(format(source->value), params, bounds);
    const uint32_t id = surface.add(element);
    const Version drawn = source->version;

    internal::atelier().bridge().spawn_sync(surface.layer(), id,
        [element, source = std::move(source), format = std::move(format), params, seen = drawn]() mutable {
            if (seen == source->version)
                return;
            seen = source->version;
            element.set_text(format(source->value), params);
        });

    return id;
}

// =============================================================================
// Draw target
// =============================================================================

FormaTarget slice(Surface& surface, Graphics::PrimitiveTopology topology)
{
    return internal::atelier().batch_slice(surface, topology);
}

// =============================================================================
// Standalone buffer
// =============================================================================

std::shared_ptr<Buffers::FormaBuffer> create_buffer(Graphics::RenderConfig render)
{
    return internal::atelier().create_buffer(std::move(render));
}

// =============================================================================
// Plot
// =============================================================================

std::pair<Mapped<std::shared_ptr<Kakshya::PlotContainer>>, Surface>
plot(
    std::string title,
    uint32_t width,
    uint32_t height,
    std::shared_ptr<Kakshya::PlotContainer> container,
    Plot::SeriesSpec spec)
{
    auto& atelier = internal::atelier();

    auto window = atelier.create_window(
        Core::WindowCreateInfo { .title = std::move(title), .width = width, .height = height });

    auto surface = atelier.create_surface(SurfaceConfig {
        .window = window,
        .name = window->get_create_info().title,
    });

    const auto batch = atelier.surface_batch(surface);

    auto mapped = Plot::place(
        surface, FormaTarget::slice_of(batch, spec.topology), spec, std::move(container));

    atelier.place_frame(surface, spec, mapped.element.id, batch);

    return { std::move(mapped), std::move(surface) };
}

std::pair<Plot::DevicePlot, Surface>
plot(
    std::string title,
    uint32_t width,
    uint32_t height,
    const Plot::DevicePlotDesign& design)
{
    auto& atelier = internal::atelier();

    auto window = atelier.create_window(
        Core::WindowCreateInfo { .title = std::move(title), .width = width, .height = height });

    auto surface = atelier.create_surface(SurfaceConfig {
        .window = window,
        .name = window->get_create_info().title,
    });

    auto placed = Plot::place(surface, design);

    return { std::move(placed), std::move(surface) };
}

// =============================================================================
// Bridge
// =============================================================================

std::shared_ptr<Presented> inspect_buffers()
{
    const auto& manager = internal::atelier().buffer_manager();
    return inspect_object(manager, [&manager] { return buffers_tree(manager); }, {}, inspect_options(), k_inspect_node_w);
}

std::shared_ptr<Presented> inspect_scheduler()
{
    const auto& scheduler = internal::atelier().scheduler();
    return inspect_object(scheduler, [&scheduler] { return tasks_tree(scheduler); }, {}, inspect_options(), k_inspect_node_w);
}

std::shared_ptr<Presented> inspect(const std::shared_ptr<Vruta::Routine>& routine)
{
    return inspect_object(routine, [&routine] { return routine_tree(routine); }, {}, inspect_options(), k_inspect_node_w);
}

std::shared_ptr<Presented> inspect(const std::shared_ptr<Kriya::Course>& course)
{
    return inspect_object(course, [&course] { return course_tree(course); }, {}, inspect_options(), k_inspect_node_w);
}

std::shared_ptr<Presented> inspect(const std::shared_ptr<Kriya::BufferPipeline>& pipeline)
{
    return inspect_object(pipeline, [&pipeline] { return pipeline_tree(pipeline); }, {}, inspect_options(), k_inspect_node_w);
}

std::shared_ptr<Presented> inspect(const Kriya::Chimera& layers)
{
    const auto now = layers.state();
    return inspect(now && now->pipeline ? now->pipeline->routine() : std::shared_ptr<Vruta::Routine> {});
}

std::shared_ptr<Presented> inspect(const std::shared_ptr<Kriya::Earshot>& earshot)
{
    return inspect_object(earshot, [&earshot] {
        return earshot_tree([weak = std::weak_ptr<Kriya::Earshot>(earshot)] {
            const auto held = weak.lock();
            return held ? std::optional(held->state()) : std::nullopt;
        }); }, {}, inspect_options(), k_inspect_node_w);
}

std::shared_ptr<Presented> inspect(const Kriya::TapSet& taps)
{
    const std::shared_ptr<const void> of = taps.tap_count() > 0 ? taps.sampler(0) : nullptr;
    return inspect_object(of, [&taps] { return taps_tree(taps.watch()); }, {}, inspect_options(), k_inspect_node_w);
}

std::shared_ptr<Presented> inspect(const std::shared_ptr<Core::SessionManager>& sessions, const std::shared_ptr<Core::Session>& session)
{
    return inspect_object(sessions ? session : nullptr, [&] { return session_tree(sessions, session); }, {}, inspect_options(), k_inspect_node_w);
}

std::shared_ptr<Presented> inspect_reflow(const std::shared_ptr<const void>& of, std::function<std::optional<Kriya::ReflowState>()> read)
{
    return inspect_object(of, [&read] { return reflow_tree(std::move(read)); }, {}, inspect_options(), k_inspect_node_w);
}

void inspect_events()
{
    inspect_rows(internal::atelier().event_manager(), "EventManager", [](Surface& surface, LayoutCursor& cursor) {
        return kept(internal::atelier().inspector().event_manager(surface, cursor));
    });
}

void inspect(const std::shared_ptr<Buffers::Buffer>& buf)
{
    if (const auto audio = std::dynamic_pointer_cast<Buffers::AudioBuffer>(buf)) {
        inspect_object(buf, [&audio] { return buffer_tree(audio, internal::atelier().buffer_manager()); }, {}, inspect_options(), k_inspect_node_w);
        return;
    }
    if (const auto graphics = std::dynamic_pointer_cast<Buffers::VKBuffer>(buf)) {
        inspect_object(buf, [&graphics] { return buffer_tree(graphics); }, {}, node_inspect_options(), k_inspect_node_w);
        return;
    }
    inspect_rows(buf, buf ? Reflect::short_dynamic_type_name(*buf) : "", [&buf](Surface& surface, LayoutCursor& cursor) {
        return std::make_shared<InspectResult>(internal::atelier().inspector().buffer(buf, surface, cursor));
    });
}

void inspect(const std::shared_ptr<Vruta::Event>& ev, std::string_view name)
{
    inspect_rows(ev, name.empty() ? "Event" : "Event: " + std::string(name), [&](Surface& surface, LayoutCursor& cursor) {
        return std::make_shared<InspectResult>(internal::atelier().inspector().event(ev, name, surface, cursor));
    });
}

std::shared_ptr<Presented> inspect_object(const std::shared_ptr<const void>& of, const std::function<AccessorTree()>& describe,
    std::string_view title, PresentOptions options, uint32_t width)
{
    if (!can_inspect(of != nullptr))
        return nullptr;

    auto* opened = find_open(on(of));
    if (opened) {
        if (auto view = opened->view.lock(); view && !view->closed())
            return view;
    }
    auto tree = describe();
    if (!opened)
        opened = &open_window(of, !title.empty() ? std::string(title) : (tree.name.empty() ? "Inspect" : tree.name), width);
    auto view = present(std::move(tree), *opened->surface, std::move(options));
    opened->view = view;
    return view;
}

std::shared_ptr<Presented> inspect_node_graph()
{
    const auto& graph = internal::atelier().node_graph_manager();
    return inspect_object(graph, [&graph] { return graph_tree(graph); }, {}, node_inspect_options(), k_inspect_node_w);
}

std::shared_ptr<Presented> inspect(const std::shared_ptr<Nodes::Node>& node)
{
    return inspect_object(node, [&node] { return node_tree(node); }, {}, node_inspect_options(), k_inspect_node_w);
}

std::shared_ptr<Presented> inspect(const std::shared_ptr<Nodes::Network::NodeNetwork>& net)
{
    return inspect_object(net, [&net] { return network_tree(net); }, {}, node_inspect_options(), k_inspect_node_w);
}

PresentOptions inspect_options()
{
    PresentOptions options;
    options.area = { .min = { -0.98F, -1.F }, .max = { 0.98F, 0.98F } };
    options.scrolls = true;
    options.scrollbar = true;
    options.notes = true;
    options.open = [](const AccessorTree&, uint32_t depth) { return depth < 2; };
    options.drawings = [shape = shape_grip(), signal = shape_grip(3.F, 10.F), diagram = diagram_grip()](const Accessor& value) {
        return std::vector { value.as<Diagram>() ? diagram : value.facets.get<Live>() ? signal : shape };
    };
    options.table = [](const AccessorTree& of) {
        return of.trees.size() > 4 && std::ranges::all_of(of.trees, [&of](const AccessorTree& record) {
            return record.trees.empty() && record.actions.empty()
                && std::ranges::equal(record.values, of.trees.front().values, {}, &Accessor::name, &Accessor::name);
        });
    };
    return options;
}

std::shared_ptr<Presented> inspect(AccessorTree tree, std::string_view title, PresentOptions options)
{
    if (!can_inspect(true))
        return nullptr;

    auto* opened = title.empty()
        ? nullptr
        : find_open([title](const Opened& one) { return one.tree && one.title == title; });
    if (!opened) {
        opened = &open_window({}, !title.empty() ? std::string(title) : (tree.name.empty() ? "Inspect" : tree.name), k_inspect_w);
        opened->tree = !title.empty();
    } else if (const auto before = opened->view.lock()) {
        before->close();
    }
    auto view = present(std::move(tree), *opened->surface, std::move(options));
    opened->view = view;
    return view;
}

} // namespace MayaFlux::Portal::Forma
