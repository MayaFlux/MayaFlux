#include "Stagecraft.hpp"

#include "MayaFlux/API/Chronie.hpp"
#include "MayaFlux/API/Config.hpp"
#include "MayaFlux/API/Core.hpp"
#include "MayaFlux/API/Depot.hpp"
#include "MayaFlux/API/Graph.hpp"

#include "MayaFlux/Core/Engine.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Nexus/Gallery.hpp"
#include "MayaFlux/Nexus/State/Encoder.hpp"
#include "MayaFlux/Nexus/Tapestry.hpp"

namespace MayaFlux {

std::shared_ptr<Nexus::Gallery> get_gallery()
{
    if (is_engine_configured()) {
        return get_context().get_gallery();
    }
    MF_ERROR(Journal::Component::API, Journal::Context::Runtime,
        "Attempted to access the Nexus Gallery before engine initialization");
    return nullptr;
}

std::shared_ptr<Nexus::Fabric> create_fabric(const std::string& name, float cell_size)
{
    const auto gallery = get_gallery();
    return gallery ? gallery->create_fabric(name, cell_size) : nullptr;
}

std::shared_ptr<Nexus::Tapestry> create_tapestry()
{
    const auto gallery = get_gallery();
    return gallery ? gallery->create_tapestry() : nullptr;
}

std::shared_ptr<Nexus::StateOrchestrator> create_orchestrator(const std::shared_ptr<Nexus::Tapestry>& tapestry)
{
    return std::make_shared<Nexus::StateOrchestrator>(get_scheduler(), tapestry);
}

std::tuple<
    std::shared_ptr<Kakshya::MeshAssemblyContainer>,
    std::shared_ptr<Kriya::MeshAssemblyRealization>,
    Nexus::StateOrchestrator::Rows>
orchestrate_chosen_model(const std::shared_ptr<Nexus::StateOrchestrator>& orchestrator)
{
    if (!orchestrator) {
        return {};
    }
    const std::string path = choose_model_path();
    if (path.empty()) {
        return {};
    }
    return orchestrator->orchestrate(path);
}

bool save_state(const std::shared_ptr<Nexus::Tapestry>& tapestry, const std::string& directory,
    const std::shared_ptr<const Nexus::State::Bindings>& bindings)
{
    if (!tapestry) {
        return false;
    }
    Nexus::StateEncoder encoder(bindings);
    return encoder.encode(*tapestry, directory);
}

Nexus::StateDecoder::ReconstructionResult load_state(const std::shared_ptr<Nexus::Tapestry>& tapestry,
    const std::string& directory, const std::shared_ptr<const Nexus::State::Bindings>& bindings)
{
    if (!tapestry) {
        return {};
    }
    Nexus::StateDecoder decoder(bindings);
    return decoder.reconstruct(*tapestry, directory);
}

} // namespace MayaFlux
