#include "Forma.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Core/Windowing/WindowManager.hpp"
#include "MayaFlux/Nodes/NodeGraphManager.hpp"
#include "MayaFlux/Transitive/Memory/Persist.hpp"
#include "MayaFlux/Vruta/EventManager.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

#include "MayaFlux/Nodes/Network/NodeNetwork.hpp"

#include "Inspect/Inspector.hpp"
#include "Inspect/NodeInspect.hpp"
#include "Primitives/Grips.hpp"

#include "MayaFlux/Kakshya/Source/PlotContainer.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    std::optional<Surface> g_inspect_nodes_surface;
    std::optional<Surface> g_inspect_buffers_surface;
    std::optional<Surface> g_inspect_scheduler_surface;
    std::optional<Surface> g_inspect_events_surface;
    std::vector<std::unique_ptr<Surface>> g_inspect_surfaces;

    constexpr uint32_t k_inspect_w = 480;
    constexpr uint32_t k_inspect_h = 900;
    constexpr uint32_t k_inspect_node_w = 900;

    void discard_inspect_surface(std::optional<Surface>& surface)
    {
        if (!surface)
            return;

        surface->layer().clear();
        surface.reset();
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
    g_inspect_nodes_surface.reset();
    g_inspect_buffers_surface.reset();
    g_inspect_scheduler_surface.reset();
    g_inspect_events_surface.reset();
    g_inspect_surfaces.clear();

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

void inspect_node_graph()
{
    auto& atelier = internal::atelier();

    if (g_inspect_nodes_surface && g_inspect_nodes_surface->window()
        && !g_inspect_nodes_surface->window()->should_close()) {
        g_inspect_nodes_surface->window()->show();
        return;
    }

    if (g_inspect_nodes_surface) {
        LayoutCursor cursor;
        atelier.inspector().destroy(
            atelier.inspector().node_graph_manager(*g_inspect_nodes_surface, cursor));
        discard_inspect_surface(g_inspect_nodes_surface);
    }

    auto window = atelier.create_window(
        Core::WindowCreateInfo { .title = "NodeGraphManager", .width = k_inspect_w, .height = k_inspect_h });

    auto [layer, ctx] = atelier.create_layer(window, "NodeGraphManager");
    g_inspect_nodes_surface.emplace(SurfaceConfig {
        .window = std::move(window),
        .layer = std::move(layer),
        .ctx = std::move(ctx),
    });
    LayoutCursor cursor;
    auto& result = atelier.inspector().node_graph_manager(*g_inspect_nodes_surface, cursor);
    atelier.bridge().spawn_sync(g_inspect_nodes_surface->layer(),
        result.group.header.header_id, [&result] { result.tap_all(); });
}

void inspect_buffers()
{
    auto& atelier = internal::atelier();

    if (g_inspect_buffers_surface && g_inspect_buffers_surface->window()
        && !g_inspect_buffers_surface->window()->should_close()) {
        g_inspect_buffers_surface->window()->show();
        return;
    }

    if (g_inspect_buffers_surface) {
        LayoutCursor cursor;
        atelier.inspector().destroy(
            atelier.inspector().buffer_manager(*g_inspect_buffers_surface, cursor));
        discard_inspect_surface(g_inspect_buffers_surface);
    }

    auto window = atelier.create_window(
        Core::WindowCreateInfo { .title = "BufferManager", .width = k_inspect_w, .height = k_inspect_h });

    auto [layer, ctx] = atelier.create_layer(window, "BufferManager");
    g_inspect_buffers_surface.emplace(SurfaceConfig {
        .window = std::move(window),
        .layer = std::move(layer),
        .ctx = std::move(ctx),
    });
    LayoutCursor cursor;
    auto& result = atelier.inspector().buffer_manager(*g_inspect_buffers_surface, cursor);
    atelier.bridge().spawn_sync(g_inspect_buffers_surface->layer(),
        result.group.header.header_id, [&result] { result.tap_all(); });
}

void inspect_scheduler()
{
    auto& atelier = internal::atelier();

    if (g_inspect_scheduler_surface && g_inspect_scheduler_surface->window()
        && !g_inspect_scheduler_surface->window()->should_close()) {
        g_inspect_scheduler_surface->window()->show();
        return;
    }

    if (g_inspect_scheduler_surface) {
        LayoutCursor cursor;
        atelier.inspector().destroy(
            atelier.inspector().scheduler(*g_inspect_scheduler_surface, cursor));
        discard_inspect_surface(g_inspect_scheduler_surface);
    }

    auto window = atelier.create_window(
        Core::WindowCreateInfo { .title = "TaskScheduler", .width = k_inspect_w, .height = k_inspect_h });

    auto [layer, ctx] = atelier.create_layer(window, "TaskScheduler");
    g_inspect_scheduler_surface.emplace(SurfaceConfig {
        .window = std::move(window),
        .layer = std::move(layer),
        .ctx = std::move(ctx),
    });
    LayoutCursor cursor;
    auto& result = atelier.inspector().scheduler(*g_inspect_scheduler_surface, cursor);
    atelier.bridge().spawn_sync(g_inspect_scheduler_surface->layer(),
        result.group.header.header_id, [&result] { result.tap_all(); });
}

void inspect_events()
{
    auto& atelier = internal::atelier();

    if (g_inspect_events_surface && g_inspect_events_surface->window()
        && !g_inspect_events_surface->window()->should_close()) {
        g_inspect_events_surface->window()->show();
        return;
    }

    if (g_inspect_events_surface) {
        LayoutCursor cursor;
        atelier.inspector().destroy(
            atelier.inspector().event_manager(*g_inspect_events_surface, cursor));
        discard_inspect_surface(g_inspect_events_surface);
    }

    auto window = atelier.create_window(
        Core::WindowCreateInfo { .title = "EventManager", .width = k_inspect_w, .height = k_inspect_h });

    auto [layer, ctx] = atelier.create_layer(window, "EventManager");
    g_inspect_events_surface.emplace(SurfaceConfig {
        .window = std::move(window),
        .layer = std::move(layer),
        .ctx = std::move(ctx),
    });
    LayoutCursor cursor;
    auto& result = atelier.inspector().event_manager(*g_inspect_events_surface, cursor);
    atelier.bridge().spawn_sync(g_inspect_events_surface->layer(),
        result.group.header.header_id, [&result] { result.tap_all(); });
}

std::shared_ptr<Presented> inspect(const std::shared_ptr<Nodes::Node>& node)
{
    auto& atelier = internal::atelier();
    if (!node || !atelier.is_initialized()) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Forma::inspect: {}", node ? "Portal::Forma is not running" : "there is no node");
        return nullptr;
    }

    const std::string title = atelier.free_title(Reflect::short_dynamic_type_name(*node));
    g_inspect_surfaces.push_back(std::make_unique<Surface>(atelier.create_surface(
        Core::WindowCreateInfo { .title = title, .width = k_inspect_node_w, .height = k_inspect_h }, title)));
    return present(node_tree(node), *g_inspect_surfaces.back(), node_inspect_options());
}

void inspect(const std::shared_ptr<Buffers::Buffer>& buf)
{
    auto& atelier = internal::atelier();
    const std::string title = Reflect::short_dynamic_type_name(buf);

    auto window = atelier.create_window(
        Core::WindowCreateInfo { .title = title, .width = k_inspect_w, .height = k_inspect_h });

    auto [layer, ctx] = atelier.create_layer(window, title);
    g_inspect_surfaces.push_back(std::make_unique<Surface>(SurfaceConfig {
        .window = std::move(window),
        .layer = std::move(layer),
        .ctx = std::move(ctx),
    }));
    auto& surface = *g_inspect_surfaces.back();
    LayoutCursor cursor;
    auto result = std::make_shared<InspectResult>(atelier.inspector().buffer(buf, surface, cursor));
    atelier.bridge().spawn_sync(surface.layer(),
        result->group.header.header_id, [result] { result->tap_all(); });
}

void inspect(const std::shared_ptr<Nodes::Network::NodeNetwork>& net)
{
    auto& atelier = internal::atelier();

    auto window = atelier.create_window(
        Core::WindowCreateInfo { .title = "NodeNetwork", .width = k_inspect_w, .height = k_inspect_h });

    auto [layer, ctx] = atelier.create_layer(window, "NodeNetwork");
    g_inspect_surfaces.push_back(std::make_unique<Surface>(SurfaceConfig {
        .window = std::move(window),
        .layer = std::move(layer),
        .ctx = std::move(ctx),
    }));
    auto& surface = *g_inspect_surfaces.back();
    LayoutCursor cursor;
    auto result = std::make_shared<InspectResult>(atelier.inspector().node_network(net, surface, cursor));
    atelier.bridge().spawn_sync(surface.layer(),
        result->group.header.header_id, [result] { result->tap_all(); });
}

PresentOptions inspect_options()
{
    PresentOptions options;
    options.area = { .min = { -0.98F, -1.F }, .max = { 0.98F, 0.98F } };
    options.scrolls = true;
    options.scrollbar = true;
    options.notes = true;
    options.open = [](const AccessorTree&, uint32_t depth) { return depth < 2; };
    options.drawings = [shape = shape_grip(), signal = shape_grip(3.F, 10.F), diagram = modulator_grip()](const Accessor& value) {
        return std::vector { value.as<Nodes::ModulatorTree>() ? diagram : value.facets.get<Live>() ? signal : shape };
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
    if (!internal::atelier().is_initialized()) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Forma::inspect: Portal::Forma is not running");
        return nullptr;
    }

    const std::string name = !title.empty() ? std::string(title) : (tree.name.empty() ? "Inspect" : tree.name);
    auto surface = internal::atelier().create_surface(
        Core::WindowCreateInfo { .title = name, .width = k_inspect_w, .height = k_inspect_h }, name);
    g_inspect_surfaces.push_back(std::make_unique<Surface>(std::move(surface)));
    return present(std::move(tree), *g_inspect_surfaces.back(), std::move(options));
}

void inspect(const std::shared_ptr<Vruta::Event>& ev, std::string_view name)
{
    auto& atelier = internal::atelier();
    const std::string title = name.empty() ? "Event" : "Event: " + std::string(name);

    auto window = atelier.create_window(
        Core::WindowCreateInfo { .title = title, .width = k_inspect_w, .height = k_inspect_h });

    auto [layer, ctx] = atelier.create_layer(window, title);
    g_inspect_surfaces.push_back(std::make_unique<Surface>(SurfaceConfig {
        .window = std::move(window),
        .layer = std::move(layer),
        .ctx = std::move(ctx),
    }));
    auto& surface = *g_inspect_surfaces.back();
    LayoutCursor cursor;
    auto result = std::make_shared<InspectResult>(atelier.inspector().event(ev, name, surface, cursor));
    atelier.bridge().spawn_sync(surface.layer(),
        result->group.header.header_id, [result] { result->tap_all(); });
}

} // namespace MayaFlux::Portal::Forma
