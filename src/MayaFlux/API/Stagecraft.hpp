#pragma once

#include "MayaFlux/API/Graph.hpp"
#include "MayaFlux/Nexus/State/Decoder.hpp"
#include "MayaFlux/Nexus/State/Orchestrator.hpp"

/**
 * @file API/Stagecraft.hpp
 * @brief Nexus objects that need the engine's managers, built with them already supplied.
 *
 * Fabric and Tapestry take the scheduler, event manager and buffer manager as
 * explicit arguments. These functions pass the default engine's. Everything
 * else in Nexus takes no manager and is constructed directly.
 *
 * A Fabric or Tapestry created here lives as long as the caller keeps it, by
 * hand or with store(). MayaFlux::End() shuts down the ones still alive. One
 * constructed directly has to be released before End().
 */

namespace MayaFlux {

namespace Core {
    class Window;
}

namespace Nexus {
    class Fabric;
    class Gallery;
    class Tapestry;
}

namespace Portal::Graphics {
    struct RenderConfig;
    class ImageTarget;
}

/**
 * @brief Gets the Gallery from the default engine.
 * @return The Gallery that lists and removes what create_tapestry() and create_fabric()
 *         made, or nullptr with a logged error before the engine is initialized.
 */
MAYAFLUX_API std::shared_ptr<Nexus::Gallery> get_gallery();

/**
 * @brief Construct a named Fabric over the default engine's managers.
 *
 * It runs until get_gallery()->remove_fabric() or End().
 *
 * @param name      Name used when the Fabric is encoded.
 * @param cell_size Grid cell edge length for the spatial index.
 * @return The Fabric, or nullptr with a logged error before the engine is initialized.
 *
 * @code
 * auto fabric = MayaFlux::create_fabric("main");
 * fabric->wire(emitter).every(0.1).finalise();
 * @endcode
 */
MAYAFLUX_API std::shared_ptr<Nexus::Fabric> create_fabric(const std::string& name, float cell_size = 1.0F);

/**
 * @brief Construct a Tapestry over the default engine's managers.
 *
 * Every Fabric the Tapestry creates is built over the same managers. The Tapestry
 * runs until get_gallery()->remove_tapestry() or End().
 *
 * @return The Tapestry, or nullptr with a logged error before the engine is initialized.
 *
 * @code
 * auto tapestry = MayaFlux::create_tapestry();
 * auto fabric = tapestry->create_fabric("main");
 * @endcode
 */
MAYAFLUX_API std::shared_ptr<Nexus::Tapestry> create_tapestry();

/**
 * @brief Construct a StateOrchestrator over the default engine's scheduler.
 * @param tapestry Where its principals are wired. Null returns them unwired.
 *
 * @code
 * auto orchestrator = MayaFlux::create_orchestrator(MayaFlux::create_tapestry());
 * auto [realization, rows] = orchestrator->orchestrate(assembly);
 * @endcode
 */
MAYAFLUX_API std::shared_ptr<Nexus::StateOrchestrator> create_orchestrator(
    const std::shared_ptr<Nexus::Tapestry>& tapestry = nullptr);

/**
 * @brief Save a Tapestry and what the bindings name into a directory.
 *
 * Writes as Nexus::StateEncoder does: every Fabric, the playback of bound courses
 * and every bound buffer as a file reference or a snapshot.
 *
 * @param tapestry  What to save.
 * @param directory Where to save it.
 * @param bindings  Names for the live objects the state refers to, if any.
 * @return False with a logged error on failure or a null Tapestry.
 *
 * @code
 * auto bindings = std::make_shared<Nexus::State::Bindings>();
 * auto orchestrator = MayaFlux::create_orchestrator(tapestry);
 * orchestrator->set_bindings(bindings);
 * auto [assembly, realization, rows] = orchestrator->orchestrate("res/wolf.glb");
 *
 * MayaFlux::save_state(tapestry, "scene", bindings);
 * @endcode
 */
MAYAFLUX_API bool save_state(
    const std::shared_ptr<Nexus::Tapestry>& tapestry,
    const std::string& directory,
    const std::shared_ptr<const Nexus::State::Bindings>& bindings = nullptr);

/**
 * @brief Load what save_state() wrote into a Tapestry.
 *
 * Reads as Nexus::StateDecoder does. Buffers loaded for names the bindings do
 * not hold come back in the result, neither registered nor drawn.
 *
 * @return What was constructed, patched and skipped, with the warnings.
 */
MAYAFLUX_API Nexus::StateDecoder::ReconstructionResult load_state(
    const std::shared_ptr<Nexus::Tapestry>& tapestry,
    const std::string& directory,
    const std::shared_ptr<const Nexus::State::Bindings>& bindings = nullptr);

/**
 * @brief Let the user pick a 3D model or Alembic file and orchestrate it.
 *
 * Blocks until the user confirms or cancels, as choose_model_path() does.
 *
 * @param orchestrator Orchestrates the chosen file.
 * @return The assembly, its realization and the principals, all empty on
 *         cancellation, a null orchestrator or an unreadable file.
 */
MAYAFLUX_API std::tuple<
    std::shared_ptr<Kakshya::MeshAssemblyContainer>,
    std::shared_ptr<Kriya::MeshAssemblyRealization>,
    Nexus::StateOrchestrator::Rows>
orchestrate_chosen_model(const std::shared_ptr<Nexus::StateOrchestrator>& orchestrator);

/**
 * @brief Register an audio output for an Agent or Emitter on @p channel.
 *
 * Forwards to the entity's sink_audio with the engine's buffer manager.
 * @p args are the optional producer function and name.
 */
template <typename Entity, typename... Args>
    requires requires(Entity& entity, Buffers::BufferManager& manager, uint32_t channel, Args&&... args) {
        entity.sink_audio(manager, channel, std::forward<Args>(args)...);
    }
void sink_audio(const std::shared_ptr<Entity>& entity, uint32_t channel, Args&&... args)
{
    entity->sink_audio(*get_buffer_manager(), channel, std::forward<Args>(args)...);
}

/**
 * @brief Register a render output for an Agent or Emitter.
 *
 * Forwards to the entity's render with the engine's buffer manager.
 * @p args are the optional name and producer function.
 */
template <typename Entity, typename... Args>
    requires requires(Entity& entity, Buffers::BufferManager& manager, const Portal::Graphics::RenderConfig& config, Args&&... args) {
        entity.render(manager, config, std::forward<Args>(args)...);
    }
void sink_render(const std::shared_ptr<Entity>& entity, const Portal::Graphics::RenderConfig& config, Args&&... args)
{
    entity->render(*get_buffer_manager(), config, std::forward<Args>(args)...);
}

/**
 * @brief Unregister the audio output of an Agent or Emitter on @p channel.
 *
 * Needed only for an entity outside a Fabric; a Fabric releases the sinks of
 * the entities it removes.
 */
template <typename Entity>
    requires requires(Entity& entity, Buffers::BufferManager& manager, uint32_t channel) {
        entity.remove_audio_sink(manager, channel);
    }
void remove_audio_sink(const std::shared_ptr<Entity>& entity, uint32_t channel)
{
    entity->remove_audio_sink(*get_buffer_manager(), channel);
}

/**
 * @brief Unregister the render output of an Agent or Emitter targeting @p window.
 *
 * Needed only for an entity outside a Fabric.
 */
template <typename Entity>
    requires requires(Entity& entity, Buffers::BufferManager& manager, const std::shared_ptr<Core::Window>& window) {
        entity.remove_render(manager, window);
    }
void remove_render_sink(const std::shared_ptr<Entity>& entity, const std::shared_ptr<Core::Window>& window)
{
    entity->remove_render(*get_buffer_manager(), window);
}

/**
 * @brief Unregister the render output of an Agent or Emitter drawing into @p image.
 *
 * Needed only for an entity outside a Fabric.
 */
template <typename Entity>
    requires requires(Entity& entity, Buffers::BufferManager& manager, const std::shared_ptr<Portal::Graphics::ImageTarget>& image) {
        entity.remove_render(manager, image);
    }
void remove_render_sink(const std::shared_ptr<Entity>& entity, const std::shared_ptr<Portal::Graphics::ImageTarget>& image)
{
    entity->remove_render(*get_buffer_manager(), image);
}

} // namespace MayaFlux
