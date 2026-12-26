#include "BufferSupplyMixing.hpp"

#include "BufferAccessControl.hpp"
#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/BufferSpec.hpp"
#include "MayaFlux/Buffers/BufferProcessingChain.hpp"
#include "MayaFlux/Buffers/Root/MixProcessor.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Nodes/NodeUtils.hpp"
#include "TokenUnitManager.hpp"

namespace MayaFlux::Buffers {

BufferSupplyMixing::BufferSupplyMixing(
    TokenUnitManager& unit_manager,
    BufferAccessControl& access_control)
    : m_unit_manager(unit_manager)
    , m_access_control(access_control)
{
}

// ============================================================================
// Buffer Supply and Mixing
// ============================================================================

bool BufferSupplyMixing::supply_audio_buffer_to(
    const std::shared_ptr<AudioBuffer>& buffer,
    ProcessingToken token,
    uint32_t channel,
    double mix, bool force)
{
    if (!buffer) {
        MF_ERROR(Journal::Component::Core, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Invalid buffer for supplying");
        return false;
    }

    if (buffer->get_channel_id() == channel && !force) {
        MF_WARN(Journal::Component::Core, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Buffer already has the correct channel ID {}", channel);
        return false;
    }

    if (!m_unit_manager.has_audio_unit(token) || channel >= m_unit_manager.get_audio_channel_count(token)) {
        MF_ERROR(Journal::Component::Core, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Token/channel combination out of range for supplying (token: {}, channel: {})",
            static_cast<int>(token), channel);
        return false;
    }

    auto& unit = m_unit_manager.get_audio_unit_mutable(token);
    auto root_buffer = unit.get_buffer(channel);
    auto processing_chain = unit.get_chain(channel);

    std::shared_ptr<MixProcessor> mix_processor = processing_chain->get_processor<MixProcessor>(root_buffer);

    if (!mix_processor) {
        mix_processor = std::make_shared<MixProcessor>();
        processing_chain->add_processor(mix_processor, root_buffer);
    }

    return mix_processor->register_source(buffer, mix, false);
}

bool BufferSupplyMixing::remove_supplied_audio_buffer(
    const std::shared_ptr<AudioBuffer>& buffer,
    ProcessingToken token,
    uint32_t channel)
{
    if (!buffer) {
        MF_ERROR(Journal::Component::Core, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Invalid buffer for removal");
        return false;
    }

    if (!m_unit_manager.has_audio_unit(token) || channel >= m_unit_manager.get_audio_channel_count(token)) {
        MF_ERROR(Journal::Component::Core, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Token/channel combination out of range for removal (token: {}, channel: {})",
            static_cast<int>(token), channel);
        return false;
    }

    auto& unit = m_unit_manager.get_audio_unit_mutable(token);
    auto root_buffer = unit.get_buffer(channel);
    auto processing_chain = unit.get_chain(channel);

    if (std::shared_ptr<MixProcessor> mix_processor = processing_chain->get_processor<MixProcessor>(root_buffer)) {
        return mix_processor->remove_source(buffer);
    }
    return false;
}

// ============================================================================
// Interleaved Data I/O
// ============================================================================

void BufferSupplyMixing::fill_audio_from_interleaved(
    const double* interleaved_data,
    uint32_t num_frames,
    ProcessingToken token,
    uint32_t num_channels)
{
    if (!m_unit_manager.has_audio_unit(token)) {
        return;
    }

    auto& unit = m_unit_manager.get_audio_unit_mutable(token);
    uint32_t channels_to_process = std::min(num_channels, unit.channel_count);

    for (uint32_t channel = 0; channel < channels_to_process; ++channel) {
        auto& buffer_data = unit.get_buffer(channel)->get_data();
        uint32_t frames_to_copy = std::min(num_frames, static_cast<uint32_t>(buffer_data.size()));

        for (uint32_t frame = 0; frame < frames_to_copy; ++frame) {
            buffer_data[frame] = interleaved_data[frame * num_channels + channel];
        }
    }
}

void BufferSupplyMixing::fill_audio_interleaved(
    double* interleaved_data,
    uint32_t num_frames,
    ProcessingToken token,
    uint32_t num_channels) const
{
    if (!m_unit_manager.has_audio_unit(token)) {
        return;
    }

    const auto& unit = m_unit_manager.get_audio_unit(token);
    uint32_t channels_to_process = std::min(num_channels, unit.channel_count);

    for (uint32_t channel = 0; channel < channels_to_process; ++channel) {
        const auto& buffer_data = unit.get_buffer(channel)->get_data();
        uint32_t frames_to_copy = std::min(num_frames, static_cast<uint32_t>(buffer_data.size()));

        for (uint32_t frame = 0; frame < frames_to_copy; ++frame) {
            interleaved_data[frame * num_channels + channel] = buffer_data[frame];
        }
    }
}

// ============================================================================
// Buffer Cloning
// ============================================================================

std::vector<std::shared_ptr<AudioBuffer>> BufferSupplyMixing::clone_audio_buffer_for_channels(
    const std::shared_ptr<AudioBuffer>& buffer,
    const std::vector<uint32_t>& channels,
    ProcessingToken token)
{
    if (channels.empty()) {
        MF_ERROR(Journal::Component::Core, Journal::Context::BufferManagement,
            "BufferSupplyMixing: No channels specified for cloning");
        return {};
    }
    if (!buffer) {
        MF_ERROR(Journal::Component::Core, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Invalid buffer for cloning");
        return {};
    }

    if (!m_unit_manager.has_audio_unit(token)) {
        MF_ERROR(Journal::Component::Core, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Token not found for cloning");
        return {};
    }

    auto& unit = m_unit_manager.get_audio_unit_mutable(token);

    std::vector<std::shared_ptr<AudioBuffer>> cloned_buffers {};

    for (const auto channel : channels) {
        if (channel >= unit.channel_count) {
            MF_ERROR(Journal::Component::Core, Journal::Context::BufferManagement,
                "BufferSupplyMixing: Channel {} out of range for cloning", channel);
            return cloned_buffers;
        }

        auto cloned_buffer = buffer->clone_to(channel);
        m_access_control.add_audio_buffer(cloned_buffer, token, channel);
        cloned_buffers.push_back(cloned_buffer);
    }

    return cloned_buffers;
}

uint32_t BufferSupplyMixing::channels_of(const std::shared_ptr<AudioBuffer>& buffer, ProcessingToken token) const
{
    if (!buffer || !m_unit_manager.has_audio_unit(token)) {
        return 0;
    }
    const auto& unit = m_unit_manager.get_audio_unit(token);
    uint32_t channels = 0;
    for (uint32_t ch = 0; ch < std::min(unit.channel_count, Nodes::MAX_CHANNEL_COUNT); ++ch) {
        const auto root = unit.get_buffer(ch);
        if (!root) {
            continue;
        }
        const auto children = root->pin_children();
        if (std::ranges::find(*children, buffer) != children->end()) {
            channels |= 1U << ch;
            continue;
        }
        if (const auto chain = unit.get_chain(ch)) {
            if (const auto mixer = chain->get_processor<MixProcessor>(root); mixer && mixer->has_source(buffer)) {
                channels |= 1U << ch;
            }
        }
    }
    return channels;
}

template <typename Visit>
void BufferSupplyMixing::each_routed(ProcessingToken token, Visit&& visit)
{
    auto& unit = m_unit_manager.get_audio_unit_mutable(token);
    for (uint32_t channel = 0; channel < unit.channel_count; ++channel) {
        auto root = unit.get_buffer(channel);
        if (!root) {
            continue;
        }
        const auto children = root->pin_children();
        for (const auto& child : *children) {
            if (child->needs_routing()) {
                visit(child);
            }
        }
        if (auto chain = unit.get_chain(channel)) {
            if (auto mixer = chain->get_processor<MixProcessor>(root)) {
                mixer->each_source([&visit](const std::shared_ptr<AudioBuffer>& source) {
                    if (source->needs_routing()) {
                        visit(source);
                    }
                });
            }
        }
    }
}

void BufferSupplyMixing::route_buffer_to_channels(
    const std::shared_ptr<AudioBuffer>& buffer,
    Nodes::ChannelWeights weights,
    double seconds,
    bool every_sample,
    ProcessingToken token)
{
    if (!buffer) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Invalid buffer for routing");
        return;
    }
    if (!m_unit_manager.has_audio_unit(token)) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Invalid token for routing");
        return;
    }

    const uint32_t count = std::min(m_unit_manager.get_audio_unit(token).channel_count, Nodes::MAX_CHANNEL_COUNT);
    std::erase_if(weights, [count](const auto& weight) {
        if (weight.first >= count) {
            MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferManagement,
                "BufferSupplyMixing: Channel {} out of range for routing", weight.first);
            return true;
        }
        return false;
    });

    const uint32_t present = channels_of(buffer, token);
    std::vector<uint32_t> joining;
    for (const auto& [channel, map] : weights) {
        if (((present >> channel) & 1U) == 0) {
            joining.push_back(channel);
        }
    }

    buffer->get_routing_state().give(std::move(weights), seconds, every_sample, present);

    for (const auto channel : joining) {
        supply_audio_buffer_to(buffer, token, channel, 1.0, true);
    }
}

void BufferSupplyMixing::route_buffer_to_channel(
    const std::shared_ptr<AudioBuffer>& buffer,
    uint32_t target_channel,
    uint32_t fade_cycles,
    ProcessingToken token)
{
    if (!buffer) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Invalid buffer for routing");
        return;
    }

    const uint32_t current_channel = buffer->get_channel_id();
    if (current_channel == target_channel) {
        MF_WARN(Journal::Component::Buffers, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Buffer already on target channel {}", target_channel);
        return;
    }
    if (!m_unit_manager.has_audio_unit(token)) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Invalid token for routing");
        return;
    }
    const auto& unit = m_unit_manager.get_audio_unit(token);
    if (target_channel >= unit.channel_count || target_channel >= Nodes::MAX_CHANNEL_COUNT) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferManagement,
            "BufferSupplyMixing: Target channel {} out of range", target_channel);
        return;
    }

    const uint32_t blocks = std::max(1U, fade_cycles);
    const double seconds = static_cast<double>(blocks) * unit.buffer_size / static_cast<double>(std::max<uint64_t>(1, s_registered_sample_rate));
    const auto& state = buffer->get_routing_state();
    route_buffer_to_channels(buffer, state.moving(1U << current_channel, 1U << target_channel, seconds), seconds, false, token);
}

void BufferSupplyMixing::update_routing_states_for_cycle(ProcessingToken token)
{
    if (!m_unit_manager.has_audio_unit(token)) {
        return;
    }
    const uint32_t frames = m_unit_manager.get_audio_unit(token).buffer_size;
    const auto rate = static_cast<double>(s_registered_sample_rate);
    const uint64_t cycle = ++m_routing_cycle;

    each_routed(token, [&](const std::shared_ptr<AudioBuffer>& buffer) {
        auto& state = buffer->get_routing_state();
        if (state.cycle == cycle) {
            return;
        }
        state.cycle = cycle;
        const uint32_t present = state.incoming.due() ? channels_of(buffer, token) : 0U;
        Nodes::update_routing_state(state, present, frames, rate);
    });
}

void BufferSupplyMixing::cleanup_completed_routing(ProcessingToken token)
{
    if (!m_unit_manager.has_audio_unit(token)) {
        return;
    }

    std::vector<std::pair<std::shared_ptr<AudioBuffer>, uint32_t>> settled;
    each_routed(token, [&](const std::shared_ptr<AudioBuffer>& buffer) {
        auto& state = buffer->get_routing_state();
        if (state.phase != Nodes::RoutingState::COMPLETED) {
            return;
        }
        const uint32_t present = channels_of(buffer, token);
        settled.emplace_back(buffer, present & Nodes::settle_routing_state(state, present));
    });

    auto& unit = m_unit_manager.get_audio_unit_mutable(token);
    for (auto& [buffer, left] : settled) {
        const uint32_t owner = buffer->get_channel_id();
        auto owner_root = owner < unit.channel_count ? unit.get_buffer(owner) : nullptr;
        bool owned = false;
        if (owner_root) {
            const auto held = owner_root->pin_children();
            owned = std::ranges::find(*held, buffer) != held->end();
        }
        const uint32_t present = channels_of(buffer, token);

        for (uint32_t ch = 0; ch < Nodes::MAX_CHANNEL_COUNT; ++ch) {
            if (((left >> ch) & 1U) != 0 && !(owned && ch == owner)) {
                remove_supplied_audio_buffer(buffer, token, ch);
            }
        }

        if (owned && ((left >> owner) & 1U) != 0) {
            const uint32_t keeping = present & ~left & ~(1U << owner);
            if (std::has_single_bit(keeping)) {
                const auto heir = static_cast<uint32_t>(std::countr_zero(keeping));
                owner_root->remove_child_buffer(buffer);
                buffer->set_channel_id(heir);
                unit.get_buffer(heir)->add_child_buffer(buffer);
                remove_supplied_audio_buffer(buffer, token, heir);
            }
        }
    }
}

} // namespace MayaFlux::Buffers
