#include "Atelier.hpp"
#include "TextSlice.hpp"

#include "MayaFlux/Portal/Forma/Inspect/Inspector.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"
#include "MayaFlux/Core/Windowing/WindowManager.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Nodes/NodeGraphManager.hpp"
#include "MayaFlux/Portal/Graphics/ImageTarget.hpp"
#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"
#include "MayaFlux/Portal/Text/TypeFaceFoundry.hpp"
#include "MayaFlux/Transitive/Memory/Persist.hpp"
#include "MayaFlux/Vruta/EventManager.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

namespace MayaFlux::Portal::Forma::internal {

// =============================================================================
// Lifecycle
// =============================================================================

Atelier& Atelier::instance()
{
    static Atelier a;
    return a;
}

Atelier::Atelier() = default;
Atelier::~Atelier() = default;

bool Atelier::initialize(
    std::shared_ptr<Nodes::NodeGraphManager> node_graph_manager,
    std::shared_ptr<Buffers::BufferManager> buffer_manager,
    std::shared_ptr<Vruta::TaskScheduler> scheduler,
    std::shared_ptr<Vruta::EventManager> event_manager,
    std::shared_ptr<Core::WindowManager> window_manager)
{
    if (m_initialized) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Portal::Forma already initialized");
        return true;
    }

    m_node_graph_manager = std::move(node_graph_manager);
    m_buffer_manager = std::move(buffer_manager);
    m_scheduler = std::move(scheduler);
    m_event_manager = std::move(event_manager);
    m_window_manager = std::move(window_manager);

    m_bridge = std::make_unique<Bridge>(m_scheduler, m_buffer_manager);
    m_inspect = std::make_unique<Inspector>(
        m_node_graph_manager, m_buffer_manager, m_scheduler, m_event_manager);

    m_initialized = true;

    MF_INFO(Journal::Component::Portal, Journal::Context::API,
        "Portal::Forma initialized");
    return true;
}

void Atelier::shutdown()
{
    if (!m_initialized)
        return;

    m_bridge.reset();
    m_inspect.reset();
    m_atlas_images.clear();
    m_atlas_slots.clear();
    Graphics::get_texture_manager().release_image(m_text_fallback);
    m_text_fallback.reset();
    Graphics::get_texture_manager().release_image(m_transparent);
    m_transparent.reset();

    m_node_graph_manager = nullptr;
    m_buffer_manager = nullptr;
    m_scheduler = nullptr;
    m_event_manager = nullptr;
    m_window_manager = nullptr;

    m_initialized = false;

    MF_INFO(Journal::Component::Portal, Journal::Context::API,
        "Portal::Forma shutdown");
}

Bridge& Atelier::bridge()
{
    if (!m_initialized) {
        error<std::runtime_error>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(),
            "Portal::Forma not initialized - cannot get bridge");
    }
    return *m_bridge;
}

Inspector& Atelier::inspector()
{
    if (!m_initialized) {
        error<std::runtime_error>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(),
            "Portal::Forma not initialized - cannot get inspector");
    }
    return *m_inspect;
}

// =============================================================================
// Construction
// =============================================================================

std::string Atelier::free_title(const std::string& title) const
{
    const auto taken = [this](const std::string& wanted) {
        const auto window = m_window_manager ? m_window_manager->find_window(wanted) : nullptr;
        return window && !window->should_close();
    };
    std::string free = title;
    for (size_t number = 2; taken(free); ++number)
        free = std::format("{} ({})", title, number);
    return free;
}

bool Atelier::is_open(const std::shared_ptr<Core::Window>& window) const
{
    return window && m_window_manager && !window->should_close()
        && m_window_manager->find_window(window->get_create_info().title) == window;
}

std::shared_ptr<Core::Window> Atelier::create_window(const Core::WindowCreateInfo& info)
{
    if (!m_initialized) {
        error<std::runtime_error>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(),
            "Portal::Forma not initialized - cannot create window");
    }

    auto window = m_window_manager->create_window(info);
    if (!window) {
        error<std::runtime_error>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(),
            "Portal::Forma: no window titled '{}' could be made. A title in use is refused", info.title);
    }
    window->show();
    return window;
}

std::shared_ptr<Buffers::FormaBuffer> Atelier::create_buffer(Graphics::RenderConfig render)
{
    if (!m_initialized) {
        error<std::runtime_error>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(),
            "Portal::Forma not initialized - cannot create buffer");
    }

    if (!render.target_window && render.target_images.empty()) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(),
            "Portal::Forma create_buffer requires a target window or image target");
    }

    render.topology = Graphics::PrimitiveTopology::TRIANGLE_LIST;
    render.triangulate = true;

    auto buf = std::make_shared<Buffers::FormaBuffer>(k_capacity_bytes, render.topology);
    m_buffer_manager->add_buffer(buf, Buffers::ProcessingToken::GRAPHICS_BACKEND);

    const auto height = std::max(render.target_window
            ? render.target_window->get_create_info().height
            : render.target_images.front()->height(),
        1U);
    buf->setup_rendering(render);

    if (auto processor = buf->get_render_processor()) {
        Graphics::MillSpec spec = processor->get_mill_spec();
        spec.ribbon = Graphics::MillSpec::Ribbon::WorldPlane;
        spec.width_scale = 2.0F / static_cast<float>(height);
        processor->set_mill_spec(spec);
    }
    return buf;
}

uint32_t Atelier::atlas_slot(const Text::GlyphAtlas& atlas)
{
    if (&atlas == Text::TypeFaceFoundry::instance().get_default_glyph_atlas()) {
        return 0;
    }

    const auto found = std::ranges::find(m_atlas_slots, &atlas);
    if (found != m_atlas_slots.end()) {
        return static_cast<uint32_t>(std::distance(m_atlas_slots.begin(), found)) + 1;
    }

    if (m_atlas_slots.size() + 1 >= k_text_slots) {
        for (size_t i = 0; i < m_atlas_slots.size(); ++i) {
            if (!TextSlice::drawn_from(m_atlas_slots[i])) {
                m_atlas_slots[i] = &atlas;
                return static_cast<uint32_t>(i) + 1;
            }
        }
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Portal::Forma: every text slot is in use, this atlas shares slot 0");
        return 0;
    }

    m_atlas_slots.push_back(&atlas);
    return static_cast<uint32_t>(m_atlas_slots.size());
}

std::shared_ptr<Core::VKImage> Atelier::text_image()
{
    if (auto* atlas = Text::TypeFaceFoundry::instance().get_default_glyph_atlas()) {
        if (auto image = atlas_image(*atlas).sync(*atlas)) {
            return image;
        }
    }

    if (!m_text_fallback || !m_text_fallback->is_initialized()) {
        auto& loom = Graphics::get_texture_manager();
        if (loom.is_initialized()) {
            constexpr uint8_t k_empty = 0;
            m_text_fallback = loom.create_2d(1, 1, Graphics::ImageFormat::R8, &k_empty, 1);
        }
    }
    return m_text_fallback;
}

std::shared_ptr<Core::VKImage> Atelier::transparent_image()
{
    if (!m_transparent || !m_transparent->is_initialized()) {
        auto& loom = Graphics::get_texture_manager();
        if (loom.is_initialized()) {
            constexpr std::array<uint8_t, 4> k_clear {};
            m_transparent = loom.create_2d(1, 1, Graphics::ImageFormat::RGBA8, k_clear.data(), 1);
        }
    }
    return m_transparent;
}

namespace {

    /**
     * A batch follows the view of the layer it belongs to, and draws into, and
     * measures its line widths against, the part of the image its surface names.
     */
    void follow_surface(const std::shared_ptr<Buffers::FormaBuffer>& batch, const Surface& surface,
        std::optional<uint32_t> element = std::nullopt)
    {
        const auto processor = batch ? batch->get_render_processor() : nullptr;
        if (!processor) {
            return;
        }

        processor->set_view_transform_source(
            [layer = std::weak_ptr<Layer>(surface.layer_ptr()), element]() {
                const auto held = layer.lock();
                if (!held) {
                    return Kinesis::ViewTransform {};
                }
                return element ? held->drawn_view(*element) : held->drawn_view();
            },
            false, Graphics::CullMode::NONE);

        if (surface.image()) {
            processor->set_target_area(surface.image(), surface.area());

            Graphics::MillSpec spec = processor->get_mill_spec();
            spec.width_scale = 2.0F / static_cast<float>(std::max(surface.extent().y, 1U));
            processor->set_mill_spec(spec);
        }
    }

}

std::shared_ptr<Buffers::FormaBuffer> Atelier::create_batch(const Surface& surface, int64_t priority)
{
    auto batch = create_batch(surface.render_config(), priority);
    follow_surface(batch, surface);
    surface.layer_ptr()->follow(batch);
    return batch;
}

std::shared_ptr<Buffers::FormaBuffer> Atelier::create_batch(Graphics::RenderConfig render, int64_t priority)
{
    render.fragment_shader = "forma_plot.frag.spv";
    const auto image = text_image();
    for (uint32_t slot = 0; slot < k_text_slots; ++slot) {
        render.additional_textures.push_back(
            { .name = slot == 0 ? std::string("text") : "text_" + std::to_string(slot), .image = image });
    }
    const auto transparent = transparent_image();
    for (uint32_t slot = 0; slot < k_picture_slots; ++slot) {
        render.additional_textures.push_back({ .name = "picture_" + std::to_string(slot), .image = transparent });
    }
    render.draw_priority = priority;
    return create_buffer(std::move(render));
}

std::shared_ptr<Buffers::FormaBuffer> Atelier::surface_batch(Surface& surface)
{
    auto& layer = surface.layer();
    if (!layer.m_batch || layer.m_batch->needs_removal()) {
        layer.m_batch = create_batch(surface);
    }
    return layer.m_batch;
}

FormaTarget Atelier::batch_slice(Surface& surface, Graphics::PrimitiveTopology topology)
{
    return FormaTarget::slice_of(surface_batch(surface), topology);
}

std::shared_ptr<Buffers::FormaBuffer> Atelier::surface_batch(
    Surface& surface, const std::shared_ptr<Graphics::ImageTarget>& target)
{
    if (!target) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(),
            "Portal::Forma surface_batch requires an image target");
    }

    auto& layer = surface.layer();
    for (auto& [image, buffer] : layer.m_image_batches) {
        if (image != target)
            continue;
        if (!buffer || buffer->needs_removal()) {
            buffer = create_batch(surface.image_config(target));
            follow_surface(buffer, surface);
            surface.layer_ptr()->follow(buffer);
        }
        return buffer;
    }

    auto buffer = create_batch(surface.image_config(target));
    follow_surface(buffer, surface);
    surface.layer_ptr()->follow(buffer);
    layer.m_image_batches.emplace_back(target, buffer);
    return buffer;
}

FormaTarget Atelier::batch_slice(
    Surface& surface,
    const std::shared_ptr<Graphics::ImageTarget>& target,
    Graphics::PrimitiveTopology topology)
{
    return FormaTarget::slice_of(surface_batch(surface, target), topology);
}

std::shared_ptr<Buffers::FormaBuffer> Atelier::create_scroll_batch(Surface& surface)
{
    return create_batch(surface, surface.layer().claim_front_priority());
}

void Atelier::place(Surface& surface, uint32_t id, const std::function<glm::mat4()>& placement)
{
    auto& layer = surface.layer();
    if (!layer.get(id)) {
        return;
    }

    using Placed = Layer::Placed;
    using Origin = std::weak_ptr<Buffers::FormaBuffer>;

    const auto target_of = [&layer](const std::shared_ptr<Buffers::FormaBuffer>& buffer) -> std::shared_ptr<Graphics::ImageTarget> {
        for (const auto& [target, held] : layer.m_image_batches) {
            if (held == buffer) {
                return target;
            }
        }
        for (const auto& entry : layer.m_placed) {
            for (const auto& [target, held] : entry.batches) {
                if (held == buffer) {
                    return target;
                }
            }
        }
        return nullptr;
    };

    const auto take_out = [&layer](uint32_t member) -> std::optional<std::pair<uint32_t, Origin>> {
        for (auto& entry : layer.m_placed) {
            const auto found = std::ranges::find(entry.origins, member, &std::pair<uint32_t, Origin>::first);
            if (found != entry.origins.end()) {
                auto taken = std::pair { entry.root, found->second };
                entry.origins.erase(found);
                return taken;
            }
        }
        return std::nullopt;
    };

    const std::vector<uint32_t> members = layer.lifetime(id);

    if (!placement) {
        for (const uint32_t member : members) {
            const auto taken = take_out(member);
            Element* element = layer.get(member);
            if (!taken || !element) {
                continue;
            }
            element->placement = nullptr;
            if (!element->buffer || element->buffer.slice() == 0) {
                continue;
            }
            auto home = taken->second.lock();
            if (!home || home->needs_removal()) {
                const auto target = target_of(element->buffer.buffer());
                home = target ? surface_batch(surface, target) : surface_batch(surface);
            }
            static_cast<void>(element->buffer.move_to(home));
        }
        std::erase_if(layer.m_placed, [](const Placed& entry) { return entry.origins.empty(); });
        return;
    }

    auto found = std::ranges::find(layer.m_placed, id, &Placed::root);
    if (found == layer.m_placed.end()) {
        layer.m_placed.push_back({ .root = id });
        found = layer.m_placed.end() - 1;
    }
    const size_t at = static_cast<size_t>(found - layer.m_placed.begin());
    layer.m_placed[at].placement = placement;

    for (const uint32_t member : members) {
        Element* element = layer.get(member);
        if (!element) {
            continue;
        }
        element->placement = placement;

        const bool here = std::ranges::contains(layer.m_placed[at].origins, member, &std::pair<uint32_t, Origin>::first);
        if (here) {
            continue;
        }

        Origin origin;
        if (const auto taken = take_out(member)) {
            origin = taken->second;
        } else if (element->buffer && element->buffer.slice() != 0) {
            origin = element->buffer.buffer();
        }

        if (element->buffer && element->buffer.slice() != 0) {
            const auto target = target_of(element->buffer.buffer());
            auto& batches = layer.m_placed[at].batches;
            auto batch = std::ranges::find(batches, target, &std::pair<std::shared_ptr<Graphics::ImageTarget>, std::shared_ptr<Buffers::FormaBuffer>>::first);
            if (batch == batches.end() || !batch->second || batch->second->needs_removal()) {
                auto made = create_batch(target ? surface.image_config(target) : surface.render_config());
                follow_surface(made, surface, id);
                surface.layer_ptr()->follow(made, id);
                if (batch == batches.end()) {
                    batches.emplace_back(target, std::move(made));
                } else {
                    batch->second = std::move(made);
                }
                batch = std::ranges::find(batches, target, &std::pair<std::shared_ptr<Graphics::ImageTarget>, std::shared_ptr<Buffers::FormaBuffer>>::first);
            }
            static_cast<void>(element->buffer.move_to(batch->second));
        }

        layer.m_placed[at].origins.emplace_back(member, std::move(origin));
    }

    std::erase_if(layer.m_placed, [id](const Placed& entry) { return entry.root != id && entry.origins.empty(); });
}

std::pair<std::shared_ptr<Layer>, std::shared_ptr<Context>>
Atelier::create_layer(const std::shared_ptr<Core::Window>& window, std::string name)
{
    auto layer = std::make_shared<Layer>();
    auto ctx = std::make_shared<Context>(layer, window, m_event_manager, std::move(name));

    MayaFlux::store(ctx);

    return { std::move(layer), std::move(ctx) };
}

Surface Atelier::create_surface(SurfaceConfig config)
{
    const bool windowless = !config.window && config.image;

    if (!config.layer && config.ctx) {
        config.layer = config.ctx->layer();
    } else if (config.layer && !config.ctx) {
        config.ctx = windowless
            ? std::make_shared<Context>(config.layer, config.image, config.area)
            : std::make_shared<Context>(config.layer, config.window, m_event_manager, config.name);
        MayaFlux::store(config.ctx);
    } else if (!config.layer && windowless) {
        config.layer = std::make_shared<Layer>();
        config.ctx = std::make_shared<Context>(config.layer, config.image, config.area);
        MayaFlux::store(config.ctx);
    } else if (!config.layer) {
        auto [layer, ctx] = create_layer(config.window, config.name);
        config.layer = std::move(layer);
        config.ctx = std::move(ctx);
    }
    return Surface(std::move(config));
}

Surface Atelier::create_surface(const Core::WindowCreateInfo& window_info, std::string name)
{
    return create_surface(SurfaceConfig {
        .window = create_window(window_info),
        .name = std::move(name),
    });
}

void Atelier::place_adornments(
    Surface& surface,
    const Plot::SeriesSpec& spec,
    uint32_t relate_to,
    const std::shared_ptr<Buffers::FormaBuffer>& batch)
{
    const auto target_of = [&](Graphics::PrimitiveTopology topology) -> FormaTarget {
        return FormaTarget::slice_of(batch ? batch : surface_batch(surface), topology);
    };

    const auto legend = spec.legend
        ? std::optional<Plot::LegendLayout>(Plot::layout_legend(*spec.legend))
        : std::nullopt;
    if (legend) {
        for (const auto& swatch : legend->swatches) {
            (void)Plot::place_rect(surface,
                target_of(Graphics::PrimitiveTopology::TRIANGLE_STRIP), swatch, relate_to);
        }
    }

    for (const auto& label : spec.labels) {
        (void)Plot::place_label(surface,
            target_of(Graphics::PrimitiveTopology::TRIANGLE_LIST), label, relate_to);
    }

    for (const auto& ticks : spec.tick_labels) {
        for (const auto& label : Plot::plot_tick_labels(ticks)) {
            (void)Plot::place_label(surface,
                target_of(Graphics::PrimitiveTopology::TRIANGLE_LIST), label, relate_to);
        }
    }

    if (legend) {
        for (const auto& label : legend->labels) {
            (void)Plot::place_label(surface,
                target_of(Graphics::PrimitiveTopology::TRIANGLE_LIST), label, relate_to);
        }
    }
}

void Atelier::place_frame(
    Surface& surface,
    const Plot::SeriesSpec& spec,
    uint32_t data_id,
    const std::shared_ptr<Buffers::FormaBuffer>& batch)
{
    const auto target = batch ? batch : surface_batch(surface);

    if (spec.background_fn) {
        auto background = create_element<float>(
            surface,
            FormaTarget::slice_of(target, Graphics::PrimitiveTopology::TRIANGLE_STRIP),
            *spec.background_fn, 0.F);
        surface.layer().relate(data_id, background.element.id);
        surface.layer().send_to_back(background.element.id);
    }

    place_adornments(surface, spec, data_id, target);
}

} // namespace MayaFlux::Portal::Forma::internal
