#include "NodeGraphManager.hpp"

#include "Network/NodeNetwork.hpp"

#include "Conduit/NodeChain.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Nodes {

uint32_t s_registered_sample_rate { 48000 };
uint32_t s_registered_frame_rate { 60 };

namespace {
    const std::vector<std::shared_ptr<Node>> empty {};

    using NetworkListsCell = Memory::SnapshotCell<std::unordered_map<ProcessingToken, std::vector<std::shared_ptr<Network::NodeNetwork>>>>;

    void add_once(NetworkListsCell& cell, ProcessingToken token, const std::shared_ptr<Network::NodeNetwork>& network)
    {
        cell.update([&](auto& lists) {
            auto& list = lists[token];
            if (std::ranges::find(list, network) != list.end()) {
                return false;
            }
            list.push_back(network);
            return true;
        });
    }

    void drop(NetworkListsCell& cell, ProcessingToken token, const std::shared_ptr<Network::NodeNetwork>& network)
    {
        cell.update([&](auto& lists) {
            const auto it = lists.find(token);
            return it != lists.end()
                && std::erase_if(it->second, [&](const auto& n) { return n == network; }) > 0;
        });
    }
}

NodeGraphManager::NodeGraphManager(uint32_t sample_rate, uint32_t block_size, uint32_t frame_rate)
    : m_registered_sample_rate(sample_rate)
    , m_registered_block_size(block_size)
    , m_registered_frame_rate(frame_rate)
{
    s_registered_sample_rate = sample_rate;
    s_registered_frame_rate = frame_rate;
    ensure_root_exists(ProcessingToken::AUDIO_RATE, 0);
}

void NodeGraphManager::add_to_root(const std::shared_ptr<Node>& node,
    ProcessingToken token,
    unsigned int channel)
{
    if (!node) {
        return;
    }

    set_channel_mask(node, channel);
    node->set_sample_rate(m_registered_sample_rate);
    node->set_frame_rate(m_registered_frame_rate);

    if (token == ProcessingToken::VISUAL_RATE) {
        node->set_gpu_compatible(true);
        node->refresh_timing();
    }

    auto& root = get_root_node(token, channel);
    root.register_node(node);
    mark_changed();
}

void NodeGraphManager::remove_from_root(const std::shared_ptr<Node>& node,
    ProcessingToken token,
    unsigned int channel)
{
    if (!node) {
        return;
    }

    unset_channel_mask(node, channel);

    auto& root = get_root_node(token, channel);
    root.unregister_node(node);
    mark_changed();
}

const std::vector<std::shared_ptr<Node>>&
NodeGraphManager::get_nodes(ProcessingToken token, uint32_t channel) const
{

    auto token_it = m_token_roots.find(token);
    if (token_it == m_token_roots.end()) {
        MF_ERROR(Journal::Component::Nodes,
            Journal::Context::NodeProcessing,
            "Attempted to get nodes for non-existent token {}. Returning empty vector.",
            Reflect::enum_to_string(token));
        return empty;
    }
    auto channel_it = token_it->second.find(channel);

    if (channel_it == token_it->second.end()) {
        MF_ERROR(Journal::Component::Nodes,
            Journal::Context::NodeProcessing,
            "Attempted to get nodes for token {} channel {} which does not exist. Returning empty vector.",
            Reflect::enum_to_string(token), channel);
        return empty;
    }

    return channel_it->second->nodes();
}

void NodeGraphManager::register_token_processor(ProcessingToken token,
    std::function<void(std::span<RootNode*>)> processor)
{
    m_token_processors[token] = std::move(processor);
}

std::unordered_map<unsigned int, std::shared_ptr<RootNode>> NodeGraphManager::get_all_channel_root_nodes(ProcessingToken token) const
{
    auto it = m_token_roots.find(token);
    if (it == m_token_roots.end()) {
        return {};
    }
    return it->second;
}

bool NodeGraphManager::preprocess_networks(ProcessingToken token)
{
    auto& processing_ptr = m_token_network_processing[token];

    if (!processing_ptr) {
        processing_ptr = std::make_unique<std::atomic<bool>>(false);
    }

    bool expected = false;
    return processing_ptr->compare_exchange_strong(
        expected, true,
        std::memory_order_acquire,
        std::memory_order_relaxed);
}

void NodeGraphManager::process_token(ProcessingToken token, unsigned int num_samples)
{
    if (m_terminate_requested.load())
        return;

    auto roots = get_all_root_nodes(token);

    if (auto it = m_token_processors.find(token); it != m_token_processors.end()) {
        it->second(std::span<RootNode*>(roots.data(), roots.size()));
        return;
    }

    if (!preprocess_networks(token)) {
        return;
    }

    if (const auto lists = m_token_networks.read()) {
        if (const auto it = lists->find(token); it != lists->end()) {
            for (const auto& network : it->second) {
                if (!network || !network->is_enabled()) {
                    continue;
                }

                if (!network->is_processed_this_cycle()) {
                    network->mark_processing(true);
                    network->process_batch(num_samples);
                    network->mark_processing(false);
                    network->mark_processed(true);
                }
            }
        }
    }

    postprocess_networks(token, std::nullopt);

    if (token == ProcessingToken::AUDIO_RATE) {
        for (auto* root : roots) {
            root->process_batch(num_samples);
        }
    } else if (token == ProcessingToken::VISUAL_RATE) {
        for (auto* root : roots) {
            root->process_batch_frame(num_samples);
        }
    }
}

std::vector<std::vector<double>> NodeGraphManager::process_audio_networks(ProcessingToken token, uint32_t num_samples, uint32_t channel)
{
    if (!preprocess_networks(token)) {
        return {};
    }

    std::vector<std::vector<double>> all_network_outputs;

    if (const auto lists = m_audio_networks.read()) {
        if (const auto audio_it = lists->find(token); audio_it != lists->end()) {
            for (const auto& network : audio_it->second) {
                if (!network || !network->is_enabled()) {
                    continue;
                }

                if (!network->is_registered_on_channel(channel)) {
                    continue;
                }

                if (!network->is_processed_this_cycle()) {
                    network->mark_processing(true);
                    network->process_batch(num_samples);
                    network->mark_processing(false);
                    network->mark_processed(true);
                }

                const auto& net_buffer = network->get_audio_buffer();
                if (net_buffer && network->get_output_mode() == Network::OutputMode::AUDIO_SINK) {
                    if (network->needs_channel_routing()) {
                        const auto& routing = network->get_routing_state();
                        const bool steady = !routing.every_sample && (channel >= MAX_CHANNEL_COUNT || routing.step[channel] == 0.0);
                        const double first = routing.weight_at(channel, 0);
                        if (steady && first == 0.0)
                            continue;

                        if (steady && first == 1.0) {
                            all_network_outputs.push_back(*net_buffer);
                        } else {
                            std::vector<double> scaled_buffer = *net_buffer;
                            for (size_t i = 0; i < scaled_buffer.size(); ++i)
                                scaled_buffer[i] *= routing.weight_at(channel, i);

                            all_network_outputs.push_back(std::move(scaled_buffer));
                        }
                    } else {
                        all_network_outputs.push_back(*net_buffer);
                    }
                }
            }
        }
    }

    postprocess_networks(token, channel);
    return all_network_outputs;
}

void NodeGraphManager::postprocess_networks(ProcessingToken token, std::optional<uint32_t> channel)
{
    if (token == ProcessingToken::AUDIO_RATE && channel.has_value()) {
        auto ch = channel.value_or(0U);
        reset_audio_network_state(token, ch);
    } else if (const auto lists = m_token_networks.read()) {
        if (const auto it = lists->find(token); it != lists->end()) {
            for (const auto& network : it->second) {
                if (network && network->is_enabled()) {
                    network->mark_processed(false);
                }
            }
        }
    }

    if (auto it = m_token_network_processing.find(token); it != m_token_network_processing.end()) {
        it->second->store(false, std::memory_order_release);
    }
}

void NodeGraphManager::reset_audio_network_state(ProcessingToken token, uint32_t channel)
{
    if (const auto lists = m_audio_networks.read()) {
        if (const auto audio_it = lists->find(token); audio_it != lists->end()) {
            for (const auto& network : audio_it->second) {
                if (network && network->is_registered_on_channel(channel)) {
                    network->request_reset_from_channel(channel);
                }
            }
        }
    }
}

void NodeGraphManager::register_token_channel_processor(ProcessingToken token,
    TokenChannelProcessor processor)
{
    m_token_channel_processors[token] = std::move(processor);
}

void NodeGraphManager::register_token_sample_processor(ProcessingToken token,
    TokenSampleProcessor processor)
{
    m_token_sample_processors[token] = std::move(processor);
}

std::vector<double> NodeGraphManager::process_channel(ProcessingToken token,
    unsigned int channel, unsigned int num_samples)
{
    if (channel == 0) {
        reset_audio_network_state(token);
    }

    auto& root = get_root_node(token, channel);

    if (auto it = m_token_channel_processors.find(token); it != m_token_channel_processors.end()) {
        return it->second(&root, num_samples);
    }

    std::vector<double> samples = root.process_batch(num_samples);

    uint32_t normalize_coef = root.get_node_size();
    for (double& sample : samples) {
        normalize_sample(sample, normalize_coef);
    }
    return samples;
}

double NodeGraphManager::process_sample(ProcessingToken token, uint32_t channel)
{
    if (m_terminate_requested.load())
        return 0.0;

    auto& root = get_root_node(token, channel);

    if (auto it = m_token_sample_processors.find(token); it != m_token_sample_processors.end()) {
        return it->second(&root, channel);
    }

    double sample = root.process_sample();
    normalize_sample(sample, root.get_node_size());
    return sample;
}

void NodeGraphManager::normalize_sample(double& sample, uint32_t num_nodes)
{
    if (num_nodes == 0)
        return;

    sample /= std::sqrt(static_cast<double>(num_nodes));

    const double threshold = 0.95;
    const double knee = 0.1;
    const double abs_sample = std::abs(sample);

    if (abs_sample > threshold) {
        const double excess = abs_sample - threshold;
        const double compressed_excess = std::tanh(excess / knee) * knee;
        const double limited_abs = threshold + compressed_excess;
        sample = std::copysign(limited_abs, sample);
    }
}

std::unordered_map<unsigned int, std::vector<double>> NodeGraphManager::process_token_with_channel_data(
    ProcessingToken token, unsigned int num_samples)
{
    std::unordered_map<unsigned int, std::vector<double>> channel_data;

    auto channels = get_all_channels(token);

    for (unsigned int channel : channels) {
        channel_data[channel] = process_channel(token, channel, num_samples);
    }

    return channel_data;
}

unsigned int NodeGraphManager::get_channel_count(ProcessingToken token) const
{
    auto channels = get_all_channels(token);
    return static_cast<unsigned int>(channels.size());
}

std::vector<RootNode*> NodeGraphManager::get_all_root_nodes(ProcessingToken token)
{
    std::vector<RootNode*> roots;

    auto it = m_token_roots.find(token);
    if (it != m_token_roots.end()) {
        for (auto& [channel, root] : it->second) {
            roots.push_back(root.get());
        }
    }

    return roots;
}

void NodeGraphManager::process_all_tokens(unsigned int num_samples)
{
    for (auto token : get_active_tokens()) {
        process_token(token, num_samples);
    }
}

RootNode& NodeGraphManager::get_root_node(ProcessingToken token, unsigned int channel)
{
    ensure_root_exists(token, channel);
    return *m_token_roots[token][channel];
}

void NodeGraphManager::ensure_root_exists(ProcessingToken token, unsigned int channel)
{
    if (m_token_roots[token].find(channel) == m_token_roots[token].end()) {
        m_token_roots[token][channel] = std::make_shared<RootNode>(token, channel);
    }
}

void NodeGraphManager::ensure_token_exists(ProcessingToken token, uint32_t num_channels)
{
    for (uint32_t ch = 0; ch < num_channels; ++ch) {
        ensure_root_exists(token, ch);
    }
}

void NodeGraphManager::register_global(const std::shared_ptr<Node>& node)
{
    m_node_registry.update([&node](auto& nodes) {
        if (std::ranges::contains(nodes, node)) {
            return false;
        }
        nodes.push_back(node);
        return true;
    });
}

void NodeGraphManager::set_channel_mask(const std::shared_ptr<Node>& node, uint32_t channel_id)
{
    register_global(node);
    node->register_channel_usage(channel_id);
}

void NodeGraphManager::unregister_global(const std::shared_ptr<Node>& node)
{
    m_node_registry.update([&node](auto& nodes) { return std::erase(nodes, node) > 0; });
}

void NodeGraphManager::unset_channel_mask(const std::shared_ptr<Node>& node, uint32_t channel_id)
{
    node->unregister_channel_usage(channel_id);
    if (node->get_channel_mask().load() == 0) {
        unregister_global(node);
    }
}

std::vector<ProcessingToken> NodeGraphManager::get_active_tokens() const
{
    std::vector<ProcessingToken> tokens;
    for (const auto& [token, channels] : m_token_roots) {
        if (!channels.empty()) {
            tokens.push_back(token);
        }
    }
    return tokens;
}

std::vector<unsigned int> NodeGraphManager::get_all_channels(ProcessingToken token) const
{
    std::vector<unsigned int> channels;
    auto it = m_token_roots.find(token);
    if (it != m_token_roots.end()) {
        for (const auto& [channel, root] : it->second) {
            channels.push_back(channel);
        }
    }
    return channels;
}

size_t NodeGraphManager::get_node_count(ProcessingToken token) const
{
    size_t count = 0;
    auto it = m_token_roots.find(token);
    if (it != m_token_roots.end()) {
        for (const auto& [channel, root] : it->second) {
            count += root->get_node_size();
        }
    }
    return count;
}

std::vector<std::shared_ptr<Node>> NodeGraphManager::get_registered_nodes() const
{
    const auto nodes = m_node_registry.read();
    return nodes ? *nodes : std::vector<std::shared_ptr<Node>> {};
}

bool NodeGraphManager::is_node_registered(const std::shared_ptr<Node>& node)
{
    const auto nodes = m_node_registry.read();
    return nodes && std::ranges::contains(*nodes, node);
}

//-----------------------------------------------------------------------------
// NodeNetwork Management
//-----------------------------------------------------------------------------

void NodeGraphManager::add_network(const std::shared_ptr<Network::NodeNetwork>& network,
    ProcessingToken token)
{
    if (!network) {
        return;
    }

    register_network_global(network);

    network->set_enabled(true);

    if (network->get_output_mode() == Network::OutputMode::AUDIO_SINK
        || network->get_output_mode() == Network::OutputMode::AUDIO_COMPUTE) {
        uint32_t channel_mask = network->get_channel_mask();

        if (channel_mask == 0) {
            channel_mask = 1;
            network->add_channel_usage(0);
        }

        for (auto ch : network->get_registered_channels()) {
            ensure_root_exists(token, ch);
            MF_INFO(Journal::Component::Nodes,
                Journal::Context::NodeProcessing,
                "Added audio network to token {} channel {}: {} nodes",
                static_cast<int>(token), ch, network->get_node_count());
        }

        add_once(m_audio_networks, token, network);

    } else {
        add_once(m_token_networks, token, network);

        MF_INFO(Journal::Component::Nodes,
            Journal::Context::NodeProcessing,
            "Added network to token {}: {} nodes, mode={}",
            static_cast<int>(token),
            network->get_node_count(),
            static_cast<int>(network->get_output_mode()));
    }
    mark_changed();
}

void NodeGraphManager::remove_network(const std::shared_ptr<Network::NodeNetwork>& network,
    ProcessingToken token)
{
    if (!network) {
        return;
    }

    drop(m_audio_networks, token, network);
    drop(m_token_networks, token, network);

    unregister_network_global(network);
    mark_changed();
}

std::vector<std::shared_ptr<Network::NodeNetwork>>
NodeGraphManager::get_networks(ProcessingToken token, uint32_t channel) const
{
    const bool audio = token == ProcessingToken::AUDIO_RATE;
    const auto lists = (audio ? m_audio_networks : m_token_networks).read();
    if (!lists)
        return {};

    const auto it = lists->find(token);
    if (it == lists->end())
        return {};

    if (!audio)
        return it->second;

    std::vector<std::shared_ptr<Network::NodeNetwork>> result;

    for (const auto& n : it->second) {
        if (n && n->is_registered_on_channel(channel))
            result.push_back(n);
    }
    return result;
}

std::vector<std::shared_ptr<Network::NodeNetwork>>
NodeGraphManager::get_all_networks(ProcessingToken token) const
{
    std::vector<std::shared_ptr<Network::NodeNetwork>> all_networks;

    for (const auto* cell : { &m_audio_networks, &m_token_networks }) {
        if (const auto lists = cell->read()) {
            if (const auto it = lists->find(token); it != lists->end()) {
                all_networks.insert(all_networks.end(), it->second.begin(), it->second.end());
            }
        }
    }

    return all_networks;
}

bool NodeGraphManager::is_network_registered(
    const std::shared_ptr<Network::NodeNetwork>& network,
    ProcessingToken token) const
{
    const auto networks = get_all_networks(token);
    return std::ranges::any_of(networks,
        [&network](const auto& registered) { return registered == network; });
}

bool NodeGraphManager::is_network_registered(const std::shared_ptr<Network::NodeNetwork>& network)
{
    return m_network_registry.contains(network);
}

size_t NodeGraphManager::get_network_count(ProcessingToken token) const
{
    return get_all_networks(token).size();
}

void NodeGraphManager::clear_networks(ProcessingToken token)
{
    for (auto* cell : { &m_audio_networks, &m_token_networks }) {
        cell->update([token](auto& lists) { return lists.erase(token) > 0; });
    }
    mark_changed();
}

void NodeGraphManager::register_network_global(const std::shared_ptr<Network::NodeNetwork>& network)
{
    if (m_network_registry.insert(network).second) {
        network->set_sample_rate(m_registered_sample_rate);
        network->set_block_size(m_registered_block_size);
        network->set_frame_rate(m_registered_frame_rate);
    }
}

void NodeGraphManager::unregister_network_global(const std::shared_ptr<Network::NodeNetwork>& network)
{
    m_network_registry.erase(network);
}

void NodeGraphManager::terminate_active_processing()
{
    if (m_terminate_requested.load())
        return;

    for (const auto* cell : { &m_audio_networks, &m_token_networks }) {
        if (const auto lists = cell->read()) {
            for (const auto& [token, networks] : *lists) {
                for (const auto& network : networks) {
                    if (network) {
                        unregister_network_global(network);
                    }
                }
            }
        }
    }

    m_terminate_requested.store(true);

    for (auto token : get_active_tokens()) {
        auto roots = get_all_root_nodes(token);
        for (auto* root : roots) {
            root->terminate_all_nodes();
        }
    }
}

NodeGraphManager::~NodeGraphManager()
{
    terminate_active_processing();
    m_token_roots.clear();
    m_audio_networks.reset();
    m_token_networks.reset();

    m_node_registry.reset();
    m_network_registry.clear();
    mark_changed();
}

void NodeGraphManager::update_routing_states_for_cycle(ProcessingToken token)
{
    const auto rate = static_cast<double>(m_registered_sample_rate);
    if (const auto nodes = m_node_registry.read()) {
        for (const auto& node : *nodes) {
            if (!node->needs_channel_routing()) {
                continue;
            }
            update_routing_state(node->get_routing_state(), node->get_channel_mask(), m_registered_block_size, rate);
        }
    }

    for (const auto& network : get_all_networks(token)) {
        if (!network || !network->needs_channel_routing()) {
            continue;
        }
        update_routing_state(network->get_routing_state(), network->get_channel_mask(), m_registered_block_size, rate);
    }
}

double NodeGraphManager::seconds_of_fade(uint32_t fade_samples) const
{
    const uint32_t block = std::max(1U, m_registered_block_size);
    const uint32_t blocks = std::max(1U, (fade_samples + block - 1) / block);
    return static_cast<double>(blocks) * block / static_cast<double>(std::max(1U, m_registered_sample_rate));
}

void NodeGraphManager::route_node_to_channels(
    const std::shared_ptr<Node>& node,
    ChannelWeights weights,
    double seconds,
    bool every_sample,
    ProcessingToken token)
{
    if (!node) {
        return;
    }
    const uint32_t current = node->get_channel_mask();
    std::vector<uint32_t> joining;
    for (const auto& [channel, map] : weights) {
        if (channel >= MAX_CHANNEL_COUNT) {
            MF_WARN(Journal::Component::Nodes, Journal::Context::NodeProcessing,
                "Route names channel {}, beyond the {} a route can reach; it is left out", channel, MAX_CHANNEL_COUNT);
            continue;
        }
        if (((current >> channel) & 1U) == 0) {
            joining.push_back(channel);
        }
    }

    node->get_routing_state().give(std::move(weights), seconds, every_sample, current);

    for (const auto channel : joining) {
        add_to_root(node, token, channel);
    }
}

void NodeGraphManager::route_node_to_channels(
    const std::shared_ptr<Node>& node,
    const std::vector<uint32_t>& target_channels,
    uint32_t fade_cycles,
    ProcessingToken token)
{
    if (!node) {
        return;
    }
    uint32_t targets = 0;
    for (auto ch : target_channels) {
        if (ch < MAX_CHANNEL_COUNT) {
            targets |= 1U << ch;
        }
    }
    const double seconds = seconds_of_fade(fade_cycles);
    route_node_to_channels(node, node->get_routing_state().moving(node->get_channel_mask(), targets, seconds), seconds, false, token);
}

void NodeGraphManager::route_network_to_channels(
    const std::shared_ptr<Network::NodeNetwork>& network,
    ChannelWeights weights,
    double seconds,
    bool every_sample,
    ProcessingToken token)
{
    if (!network) {
        return;
    }
    if (network->get_output_mode() != Network::OutputMode::AUDIO_SINK) {
        MF_WARN(Journal::Component::Nodes,
            Journal::Context::NodeProcessing,
            "Attempted to route network that is not an audio sink. Operation ignored.");
        return;
    }

    register_network_global(network);
    network->set_enabled(true);

    const uint32_t current = network->get_channel_mask();
    uint32_t named = 0;
    for (const auto& [channel, map] : weights) {
        if (channel < MAX_CHANNEL_COUNT) {
            named |= 1U << channel;
        }
    }

    network->get_routing_state().give(std::move(weights), seconds, every_sample, current);

    network->set_channel_mask(current | named);
    for (uint32_t ch = 0; ch < MAX_CHANNEL_COUNT; ++ch) {
        if (((named >> ch) & 1U) != 0) {
            network->add_channel_usage(ch);
            ensure_root_exists(token, ch);
        }
    }

    add_once(m_audio_networks, token, network);
    mark_changed();
}

void NodeGraphManager::route_network_to_channels(
    const std::shared_ptr<Network::NodeNetwork>& network,
    const std::vector<uint32_t>& target_channels,
    uint32_t fade_cycles,
    ProcessingToken token)
{
    if (!network) {
        return;
    }
    uint32_t targets = 0;
    for (auto ch : target_channels) {
        if (ch < MAX_CHANNEL_COUNT) {
            targets |= 1U << ch;
        }
    }
    const double seconds = seconds_of_fade(fade_cycles);
    route_network_to_channels(network, network->get_routing_state().moving(network->get_channel_mask(), targets, seconds),
        seconds, false, token);
}

void NodeGraphManager::cleanup_completed_routing(ProcessingToken token)
{
    std::vector<std::pair<std::shared_ptr<Node>, uint32_t>> nodes_to_remove;

    if (const auto nodes = m_node_registry.read()) {
        for (const auto& node : *nodes) {
            auto& state = node->get_routing_state();
            if (state.phase != RoutingState::COMPLETED) {
                continue;
            }
            const uint32_t channels = node->get_channel_mask();
            const uint32_t left = settle_routing_state(state, channels);
            for (uint32_t ch = 0; ch < MAX_CHANNEL_COUNT; ch++) {
                if (((left & channels) >> ch) & 1U) {
                    nodes_to_remove.emplace_back(node, ch);
                }
            }
        }
    }

    for (auto& [node, channel] : nodes_to_remove) {
        remove_from_root(node, token, channel);
    }

    std::vector<std::pair<std::shared_ptr<Network::NodeNetwork>, uint32_t>> networks_to_cleanup;

    for (const auto& network : get_all_networks(token)) {
        if (!network) {
            continue;
        }
        auto& state = network->get_routing_state();
        if (state.phase != RoutingState::COMPLETED) {
            continue;
        }
        const uint32_t channels = network->get_channel_mask();
        const uint32_t left = settle_routing_state(state, channels);
        network->set_channel_mask(channels & ~left);
        for (uint32_t ch = 0; ch < MAX_CHANNEL_COUNT; ch++) {
            if (((left & channels) >> ch) & 1U) {
                networks_to_cleanup.emplace_back(network, ch);
            }
        }
    }

    for (auto& [network, channel] : networks_to_cleanup) {
        network->remove_channel_usage(channel);

        if (network->get_channel_mask() == 0) {
            drop(m_audio_networks, token, network);
            unregister_network_global(network);
            mark_changed();
        }
    }
}

}
