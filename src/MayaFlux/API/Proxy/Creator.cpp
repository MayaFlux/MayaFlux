#include "Creator.hpp"
#include "Generated/CreatorClasses.hpp"

#include "MayaFlux/API/Depot.hpp"
#include "MayaFlux/API/Graph.hpp"
#include "MayaFlux/API/Input.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Buffers/Container/VideoContainerBuffer.hpp"
#include "MayaFlux/Buffers/Geometry/MeshBuffer.hpp"
#include "MayaFlux/Buffers/VKBuffer.hpp"
#include "MayaFlux/IO/Camera/FFmpegCameraReader.hpp"
#include "MayaFlux/IO/IOManager.hpp"
#include "MayaFlux/Kakshya/Source/CameraContainer.hpp"
#include "MayaFlux/Kakshya/Source/SoundFileContainer.hpp"
#include "MayaFlux/Kakshya/Source/VideoFileContainer.hpp"
#include "MayaFlux/Nodes/Network/NodeNetwork.hpp"

#include "MayaFlux/Nodes/Input/HIDNode.hpp"
#include "MayaFlux/Nodes/Input/MIDINode.hpp"
#include "MayaFlux/Nodes/Input/OSCNode.hpp"
#include "MayaFlux/Nodes/Input/SerialNode.hpp"
#include "MayaFlux/Nodes/Input/TabletNode.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux {

Creator vega {};

#include "Generated/CreatorDefinitions.inc"

void register_node(const std::shared_ptr<Nodes::Node>& node, const CreationContext& ctx)
{
    auto token = get_node_token(ctx.domain.value());

    if (ctx.channel.has_value()) {
        register_node(node, token, ctx.channel.value());
    } else if (ctx.channels.has_value()) {
        for (uint32_t ch : ctx.channels.value()) {
            register_node(node, token, ch);
        }
    } else if (node->get_channel_mask() != 0) {
        for (uint32_t ch = 0; ch < 32; ++ch) {
            if (node->get_channel_mask() & (1 << ch)) {
                register_node(node, token, ch);
            }
        }
    } else {
        register_node(node, token, 0);
    }
}

void register_network(const std::shared_ptr<Nodes::Network::NodeNetwork>& network, const CreationContext& ctx)
{
    auto token = get_node_token(ctx.domain.value());

    if (token == Nodes::ProcessingToken::AUDIO_RATE) {
        if (
            network->get_output_mode() != Nodes::Network::OutputMode::AUDIO_SINK
            && network->get_output_mode() != Nodes::Network::OutputMode::AUDIO_COMPUTE) {
            MF_WARN(Journal::Component::API,
                Journal::Context::Init,
                "Registering audio network in AUDIO_RATE domain without AUDIO_SINK  or AUDIO_COMPUTE mode. Forcing AUDIO_SINK mode.");
            network->set_output_mode(Nodes::Network::OutputMode::AUDIO_SINK);
        }
        if (ctx.channel.has_value()) {
            network->add_channel_usage(ctx.channel.value());
        } else if (ctx.channels.has_value()) {
            for (uint32_t ch : ctx.channels.value()) {
                network->add_channel_usage(ch);
            }
        }
    } else if (token == Nodes::ProcessingToken::VISUAL_RATE && network->get_output_mode() != Nodes::Network::OutputMode::GRAPHICS_BIND) {
        MF_WARN(Journal::Component::API,
            Journal::Context::Init,
            "Registering visual network in VISUAL_RATE domain without GRAPHICS_BIND output mode. Forcing GRAPHICS_BIND mode.");
        network->set_output_mode(Nodes::Network::OutputMode::GRAPHICS_BIND);
    }

    register_node_network(network, token);
}

void register_buffer(const std::shared_ptr<Buffers::Buffer>& buffer, const CreationContext& ctx)
{
    auto token = get_buffer_token(ctx.domain.value());

    if (auto audio_buffer = std::dynamic_pointer_cast<Buffers::AudioBuffer>(buffer)) {
        const auto audio_token = token == Buffers::ProcessingToken::AUDIO_PARALLEL
            ? token
            : Buffers::ProcessingToken::AUDIO_BACKEND;

        if (ctx.channel.has_value()) {
            register_audio_buffer(audio_buffer, ctx.channel.value(), audio_token);
        } else if (ctx.channels.has_value()) {
            const auto& channels = ctx.channels.value();
            if (channels.empty()) {
                return;
            }
            register_audio_buffer(audio_buffer, channels[0], audio_token);
            for (size_t i = 1; i < channels.size(); ++i) {
                get_buffer_manager()->ensure_channels(audio_token, channels[i] + 1);
                clone_buffer_to_channels(audio_buffer, { channels[i] }, audio_token);
            }
        } else {
            register_audio_buffer(audio_buffer, audio_buffer->get_channel_id(), audio_token);
        }
        return;
    }

    if (auto vk_buffer = std::dynamic_pointer_cast<Buffers::VKBuffer>(buffer)) {
        register_graphics_buffer(vk_buffer, token);
        return;
    }
}

void register_container(const std::shared_ptr<Kakshya::SoundFileContainer>& container, const Domain& domain)
{
    if (auto sound_container = std::dynamic_pointer_cast<Kakshya::SoundFileContainer>(container)) {
        if (domain == Domain::AUDIO && get_io_manager()->get_audio_buffers(sound_container).empty()) {
            (void)get_io_manager()->hook_audio_container_to_buffers(sound_container);
        }
    }
}

void register_container(const std::shared_ptr<Kakshya::VideoStreamContainer>& container, const Domain& domain)
{
    if (!container || domain != Domain::GRAPHICS) {
        return;
    }

    const auto io = get_io_manager();

    if (const auto camera = std::dynamic_pointer_cast<Kakshya::CameraContainer>(container)) {
        if (!io->get_camera_buffer(camera)) {
            (void)io->hook_camera_to_buffer(camera);
        }
        return;
    }

    if (!io->get_video_buffer(container)) {
        (void)io->hook_video_container_to_buffer(container);
    }

    if (const auto file = std::dynamic_pointer_cast<Kakshya::VideoFileContainer>(container)) {
        if (const auto audio = io->get_extracted_audio(file); audio && io->get_audio_buffers(audio).empty()) {
            (void)io->hook_audio_container_to_buffers(audio);
        }
    }
}

std::shared_ptr<Kakshya::SoundFileContainer> Creator::load_sound_container(const std::string& filepath)
{
    return get_io_manager()->load_audio(filepath);
}

std::shared_ptr<Kakshya::CompositeContainer>
Creator::load_composite_container(
    const std::string& filepath,
    std::optional<Kakshya::CompositeLayout> layout)
{
    return get_io_manager()->load_composite(filepath, std::move(layout));
}

MeshGroupHandle::MeshGroupHandle(
    std::vector<std::shared_ptr<Buffers::MeshBuffer>> buffers)
    : m_buffers(std::move(buffers))
{
}

MeshGroupHandle::~MeshGroupHandle() = default;

MeshGroupHandle& MeshGroupHandle::operator|(Domain d)
{
    CreationContext ctx(d);
    for (const auto& buf : m_buffers) {
        register_buffer(
            std::static_pointer_cast<Buffers::Buffer>(buf), ctx);
    }
    return *this;
}

std::shared_ptr<Buffers::TextureBuffer> Creator::load_image_buffer(
    const std::string& filepath, IO::ImageDecodeOptions options,
    std::optional<Kakshya::Region> region)
{
    return get_io_manager()->load_image(filepath, options, std::move(region));
}

std::shared_ptr<Buffers::VolumeGridBuffer> Creator::load_volume_buffer(const std::string& filepath)
{
    return get_io_manager()->load_volume(filepath);
}

std::vector<std::shared_ptr<Buffers::MeshBuffer>> Creator::load_mesh_buffers(const std::string& filepath)
{
    return get_io_manager()->load_mesh(filepath);
}

std::shared_ptr<Nodes::Network::MeshNetwork>
Creator::load_mesh_network(const std::string& filepath, IO::TextureResolver resolver)
{
    return get_io_manager()->load_mesh_network(filepath, std::move(resolver));
}

std::shared_ptr<Kakshya::CameraContainer> Creator::read_camera(const IO::CameraConfig& config)
{
    auto container = get_io_manager()->open_camera(config);
    if (!container) {
        MF_ERROR(Journal::Component::API, Journal::Context::Runtime,
            "read_camera: open_camera failed for device '{}'", config.device_name);
        return nullptr;
    }

    MF_LIVE_EXPOSE_AUTO(container);
    return container;
}

std::shared_ptr<Kakshya::CameraContainer> Creator::read_camera()
{
    auto container = choose_camera();
    if (container)
        MF_LIVE_EXPOSE_AUTO(container);
    return container;
}

std::shared_ptr<Nodes::Input::HIDNode> Creator::read_hid(
    const Nodes::Input::HIDConfig& config,
    const Core::InputBinding& binding)
{
    auto node = std::make_shared<Nodes::Input::HIDNode>(config);
    register_input_node(node, binding);
    return node;
}

std::shared_ptr<Nodes::Input::HIDNode> Creator::read_hid(const Nodes::Input::HIDConfig& config)
{
    const auto device = choose_input_device(Core::InputType::HID);
    if (!device) {
        return nullptr;
    }
    return read_hid(config, device->to_binding());
}

std::shared_ptr<Nodes::Input::MIDINode> Creator::read_midi(const Nodes::Input::MIDIConfig& config)
{
    const auto device = choose_input_device(Core::InputType::MIDI);
    if (!device) {
        return nullptr;
    }
    return read_midi(config, device->to_binding());
}

std::shared_ptr<Nodes::Input::MIDINode> Creator::read_midi(
    const Nodes::Input::MIDIConfig& config,
    const Core::InputBinding& binding)
{
    auto node = std::make_shared<Nodes::Input::MIDINode>(config);
    register_input_node(node, binding);
    return node;
}

std::shared_ptr<Nodes::Input::OSCNode> Creator::read_osc(
    const Nodes::Input::OSCConfig& config,
    const Core::InputBinding& binding)
{
    auto node = std::make_shared<Nodes::Input::OSCNode>(config);
    register_input_node(node, binding);
    return node;
}

std::shared_ptr<Nodes::Input::SerialNode> Creator::read_serial(
    const Nodes::Input::SerialConfig& config,
    const Core::InputBinding& binding)
{
    auto node = std::make_shared<Nodes::Input::SerialNode>(config);
    register_input_node(node, binding);
    return node;
}

std::shared_ptr<Nodes::Input::SerialNode> Creator::read_serial(const Nodes::Input::SerialConfig& config)
{
    const auto port = choose_serial_port();
    if (!port) {
        return nullptr;
    }
    const auto device = open_serial_port(*port);
    if (!device) {
        return nullptr;
    }
    return read_serial(config, device->to_binding());
}

std::shared_ptr<Nodes::Input::TabletNode> Creator::read_tablet(const Nodes::Input::TabletConfig& config)
{
    const auto device = choose_input_device(Core::InputType::TABLET);
    if (!device) {
        return nullptr;
    }
    return read_tablet(config, device->to_binding());
}

std::shared_ptr<Nodes::Input::TabletNode> Creator::read_tablet(
    const Nodes::Input::TabletConfig& config,
    const Core::InputBinding& binding)
{
    auto node = std::make_shared<Nodes::Input::TabletNode>(config);
    register_input_node(node, binding);
    return node;
}

std::shared_ptr<Nodes::Input::InputNode> Creator::read_input(
    const Nodes::Input::InputConfig& config,
    const Core::InputBinding& binding)
{
    const auto with_common = [&config]<typename Config>(Config typed) {
        static_cast<Nodes::Input::InputConfig&>(typed) = config;
        return typed;
    };

    switch (binding.backend) {
    case Core::InputType::HID:
        return read_hid(with_common(Nodes::Input::HIDConfig {}), binding);
    case Core::InputType::MIDI:
        return read_midi(with_common(Nodes::Input::MIDIConfig {}), binding);
    case Core::InputType::OSC:
        return read_osc(with_common(Nodes::Input::OSCConfig {}), binding);
    case Core::InputType::TABLET:
        return read_tablet(with_common(Nodes::Input::TabletConfig {}), binding);
    case Core::InputType::SERIAL:
        return read_serial(with_common(Nodes::Input::SerialConfig {}), binding);
    default:
        MF_ERROR(Journal::Component::API, Journal::Context::Init,
            "Input type {} not yet implemented",
            static_cast<int>(binding.backend));
        return nullptr;
    }
}

} // namespace MayaFlux
