#pragma once

#include "NodeSpec.hpp"
#include "RootNode.hpp"

#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"

namespace MayaFlux::Nodes {

using TokenChannelProcessor = std::function<std::vector<double>(RootNode*, uint32_t)>;
using TokenSampleProcessor = std::function<double(RootNode*, uint32_t)>;

namespace Network {
    class NodeNetwork;
} // namespace Network

/**
 * @class NodeGraphManager
 * @brief Central manager for the computational processing node graph
 *
 * The NodeGraphManager is the primary interface for creating, connecting, and managing
 * processing nodes in the MayaFlux engine. It serves as a registry for all nodes
 * and maintains the root nodes for each processing channel and processing domain (token).
 *
 * Features:
 * - Multi-modal (token-based) processing: Supports multiple independent processing domains
 *   (e.g., AUDIO_RATE, VISUAL_RATE, CUSTOM_RATE), each with its own set of channels and root nodes.
 * - Per-channel root nodes: Each processing domain can have multiple channels, each with its own RootNode.
 * - Node registry: Tracks all registered nodes for lifecycle management and deduplication.
 * - Flexible connection: Nodes are connected by shared_ptr reference via the >> and + operators.
 * - Subsystem token processors: Allows registration of custom processing functions for each token, enabling efficient backend-specific processing.
 *
 * This class provides methods to:
 * - Create nodes of any type with automatic registration
 * - Connect nodes to form processing chains
 * - Add nodes to channel root nodes for output
 * - Look up nodes by their string identifiers
 *
 * The NodeGraphManager maintains separate root nodes for each processing channel.
 * Channels are local to a specific processing domain.
 * This allows for independent transformation chains per channel while sharing nodes
 * between channels when needed.
 */
class MAYAFLUX_API NodeGraphManager {
public:
    /**
     * @brief Creates a new NodeGraphManager
     * @param sample_rate Sample rate for audio processing (default: 48000 Hz)
     * @param block_size Block size for audio processing (default: 512 samples)
     * @param frame_rate Frame rate for visual processing (default: 60 FPS)
     *
     * Initializes the manager with a root node for channel 0 (the default channel)
     * in the AUDIO_RATE domain. Additional root nodes for other tokens and channels
     * are created on demand when accessed.
     */
    NodeGraphManager(uint32_t sample_rate = 48000, uint32_t block_size = 512, uint32_t frame_rate = 60);

    /**
     * @brief Destroys the NodeGraphManager
     *
     * Cleans up all registered nodes and networks.
     */
    ~NodeGraphManager();

    // NodeGraphManager is non-copyable and non-moveable due to internal atomic state
    NodeGraphManager(const NodeGraphManager&) = delete;
    NodeGraphManager& operator=(const NodeGraphManager&) = delete;
    NodeGraphManager(NodeGraphManager&&) = delete;
    NodeGraphManager& operator=(NodeGraphManager&&) = delete;

    /**
     * @brief Add node to specific processing token and channel
     * @param node Node to add
     * @param token Processing domain (AUDIO_RATE, VISUAL_RATE, etc.)
     * @param channel Channel within that domain
     *
     * Registers the node with the specified processing domain and channel.
     * The node's output will contribute to that token/channel's output.
     * If the node is not already globally registered, it will be registered automatically.
     */
    void add_to_root(const std::shared_ptr<Node>& node, ProcessingToken token, unsigned int channel = 0);

    /**
     * @brief Remove node from a specific processing token and channel
     * @param node Node to remove
     * @param token Processing domain (AUDIO_RATE, VISUAL_RATE, etc.)
     * @param channel Channel within that domain
     *
     * Removes the specified node from the root node of the given processing domain and channel.
     * If the node is not found in that root, no action is taken.
     */
    void remove_from_root(const std::shared_ptr<Node>& node, ProcessingToken token, unsigned int channel = 0);

    /**
     * @brief Get all nodes from their respective root nodes for a specific token and/or channel
     * @param token Processing domain (AUDIO_RATE, VISUAL_RATE, etc.)
     * @param channel Channel within that domain
     * @return Vector of shared pointers to the nodes for that token and channel root
     */
    [[nodiscard]] const std::vector<std::shared_ptr<Node>>&
    get_nodes(ProcessingToken token, uint32_t channel = 0) const;

    /**
     * @brief Register subsystem processor for a specific token
     * @param token Processing domain to handle (e.g., AUDIO_RATE, VISUAL_RATE)
     * @param processor Function that receives a span of root nodes for that token
     *
     * Registers a custom processing function for a given processing domain (token).
     * When process_token() is called for that token, the registered processor will
     * be invoked with a span of all root nodes for that domain, enabling efficient
     * backend-specific or multi-channel processing.
     */
    void register_token_processor(ProcessingToken token,
        std::function<void(std::span<RootNode*>)> processor);

    /**
     * @brief Gets all channel root nodes for the AUDIO_RATE domain
     * @param token Processing domain to get the root nodes for (default is AUDIO_RATE)
     * @return Constant reference to the map of channel indices to root nodes
     *
     * This provides access to all channel root nodes of the specified domain that have been created.
     * Useful for processing all channels or inspecting the node graph structure.
     * For multi-modal access, use get_token_roots().
     */
    std::unordered_map<unsigned int, std::shared_ptr<RootNode>> get_all_channel_root_nodes(ProcessingToken token = ProcessingToken::AUDIO_RATE) const;

    /**
     * @brief Every node added to a root of this manager and not removed since, once each, in the order they were added
     *
     * Has a node from the moment it is added, where get_nodes() has it once its root has run.
     */
    [[nodiscard]] std::vector<std::shared_ptr<Node>> get_registered_nodes() const;

    /** @brief A number that is another one once a node or a network was added or removed. Read it from any thread. */
    [[nodiscard]] uint64_t get_revision() const noexcept { return m_revision.load(std::memory_order_acquire); }

    /**
     * @brief Checks if a node is registered with this manager
     * @param node Node to check
     * @return true if the node is registered, false otherwise
     *
     * A node is considered registered if it exists in the node registry
     * with any identifier.
     */
    bool is_node_registered(const std::shared_ptr<Node>& node);

    /**
     * @brief Process all nodes in a specific token domain
     * Calls registered processor if available, otherwise calls process() on each root
     * @param token Processing domain to process
     * @param num_samples Number of samples/frames to process
     *
     * Processes all root nodes for the specified processing domain (token).
     * If a custom processor is registered for the token, it is called with all root nodes.
     * Otherwise, process() is called on each root node individually.
     */
    void process_token(ProcessingToken token, unsigned int num_samples = 1);

    /**
     * @brief Register per-channel processor for a specific token
     * @param token Processing domain to handle (e.g., AUDIO_RATE, VISUAL_RATE)
     * @param processor Function that receives a single root node and returns processed data
     *
     * Registers a per-channel processing function that processes one root node at a time
     * and returns the processed data. This enables coordination with buffer management
     * on a per-channel basis.
     */
    void register_token_channel_processor(ProcessingToken token,
        TokenChannelProcessor processor);

    /**
     * @brief Register per-sample processor for a specific token
     * @param token Processing domain to handle (e.g., AUDIO_RATE, VISUAL_RATE)
     * @param processor Function that processes a single sample and returns the processed value
     *
     * Registers a per-sample processing function that processes one sample at a time
     * and returns the processed value. This is useful for low-level sample manipulation.
     */
    void register_token_sample_processor(ProcessingToken token,
        TokenSampleProcessor processor);

    /**
     * @brief Process a specific channel within a token domain
     * @param token Processing domain
     * @param channel Channel index within that domain
     * @param num_samples Number of samples/frames to process
     * @return Processed data from the channel's root node
     *
     * Processes a single channel's root node and returns the processed data.
     * If a custom per-channel processor is registered, it is used; otherwise,
     * the default root node processing is performed.
     */
    std::vector<double> process_channel(ProcessingToken token, unsigned int channel, unsigned int num_samples);

    /**
     * @brief Process a single sample for a specific channel
     * @param token Processing domain
     * @param channel Channel index within that domain
     * @return Processed sample value from the channel's root node
     *
     * Processes a single sample for the specified channel and returns the processed value.
     * If a custom per-sample processor is registered, it is used; otherwise, the default
     * root node processing is performed.
     * As node graph manager feeds into hardware audio output, the value returned is normalized
     */
    double process_sample(ProcessingToken token, uint32_t channel);

    /**
     * @brief Process all channels for a token and return channel-separated data
     * @param token Processing domain
     * @param num_samples Number of samples/frames to process
     * @return Map of channel index to processed data
     *
     * Processes all channels for a token and returns a map where each channel
     * index maps to its processed data. This enables bulk processing while
     * maintaining per-channel data separation.
     */
    std::unordered_map<unsigned int, std::vector<double>> process_token_with_channel_data(
        ProcessingToken token, unsigned int num_samples);

    /**
     * @brief Get the number of active channels for a specific token
     * @param token Processing domain
     * @return Number of channels that have active root nodes
     */
    unsigned int get_channel_count(ProcessingToken token) const;

    /**
     * @brief Get spans of root nodes for a token (for custom processing)
     * @param token Processing domain
     * @return Vector of RootNode pointers for that domain
     *
     * Returns a vector of pointers to all root nodes for the specified processing domain.
     * Useful for custom processing, introspection, or multi-channel operations.
     */
    std::vector<RootNode*> get_all_root_nodes(ProcessingToken token);

    /**
     * @brief Gets or creates the root node for a specific token and channel
     * @param token Processing domain
     * @param channel Channel index
     * @return Reference to the root node for the given token and channel
     *
     * If the root node does not exist, it is created and registered.
     */
    RootNode& get_root_node(ProcessingToken token, unsigned int channel);

    /**
     * @brief Process all active tokens sequentially
     * @param num_samples Number of samples/frames to process
     *
     * Iterates over all processing domains (tokens) that have active root nodes,
     * and processes each one in turn. This enables multi-modal, multi-channel
     * processing in a single call.
     */
    void process_all_tokens(unsigned int num_samples = 1);

    /**
     * @brief Gets all currently active processing tokens (domains)
     * @return Vector of active ProcessingToken values
     *
     * Returns a list of all processing domains that have at least one root node.
     * Useful for introspection and for iterating over all active domains.
     */
    std::vector<ProcessingToken> get_active_tokens() const;

    /**
     * @brief Gets all channel indices for a given processing token
     * @param token Processing domain
     * @return Vector of channel indices that have root nodes for this token
     */
    std::vector<unsigned int> get_all_channels(ProcessingToken token) const;

    /**
     * @brief Gets the total number of nodes registered under a given token
     * @param token Processing domain
     * @return Total number of nodes across all channels for this token
     */
    size_t get_node_count(ProcessingToken token) const;

    //-------------------------------------------------------------------------
    // NodeNetwork Management
    //-------------------------------------------------------------------------

    /**
     * @brief Add a network to a processing token
     * @param network Network to add
     * @param token Processing domain (AUDIO_RATE, VISUAL_RATE, etc.)
     *
     * Networks are processed parallel to RootNodes, managing their own
     * internal node coordination and processing.
     */
    void add_network(const std::shared_ptr<Network::NodeNetwork>& network, ProcessingToken token);

    /**
     * @brief Remove a network from a processing token
     * @param network Network to remove
     * @param token Processing domain
     * @param channel Channel index within that domain, optional
     */
    void remove_network(const std::shared_ptr<Network::NodeNetwork>& network, ProcessingToken token);

    /**
     * @brief Get all networks for a specific token
     * @param token Processing domain
     * @return Vector of networks registered to this token
     */
    [[nodiscard]] std::vector<std::shared_ptr<Network::NodeNetwork>> get_networks(ProcessingToken token, uint32_t channel = 0) const;

    /**
     * @brief Get all networks for a specific token across all channels
     * @param token Processing domain
     * @return Vector of networks registered to this token
     */
    [[nodiscard]] std::vector<std::shared_ptr<Network::NodeNetwork>> get_all_networks(ProcessingToken token) const;

    /**
     * @brief Get count of networks for a token
     */
    [[nodiscard]] size_t get_network_count(ProcessingToken token) const;

    /**
     * @brief Clear all networks from a token
     */
    void clear_networks(ProcessingToken token);

    /**
     * @brief Register network globally (like nodes)
     */
    void register_network_global(const std::shared_ptr<Network::NodeNetwork>& network);

    /**
     * @brief Unregister network globally
     */
    void unregister_network_global(const std::shared_ptr<Network::NodeNetwork>& network);

    /**
     * @brief Process audio networks for a specific channel
     * @param token Processing domain (should be AUDIO_RATE)
     * @param num_samples Number of samples/frames to process
     * @param channel Channel index within that domain
     * @return Vector of processed audio data from all networks for that channel
     *
     * Processes all audio-sink networks registered to the specified channel
     * and returns their combined output data.
     */
    std::vector<std::vector<double>> process_audio_networks(ProcessingToken token, uint32_t num_samples, uint32_t channel = 0);

    /**
     * @brief Terminates all active processing across all tokens and channels
     *
     * This method stops all active processing contexts in all root nodes
     * and networks, ensuring a clean shutdown of processing activities.
     */
    void terminate_active_processing();

    /**
     * @brief Routes a node's output to specific channels within a token domain
     * @param node Node to route
     * @param target_channels Vector of channel indices to route the node's output to
     * @param fade_cycles Samples to fade over, rounded up to whole blocks and at least one
     * @param token Processing domain to route within
     *
     * Each channel the node is on or moves to follows a straight line from its
     * present weight, to 1 on a target channel and to 0 on one it leaves, through
     * route_node_to_channels with weights.
     */
    void route_node_to_channels(
        const std::shared_ptr<Node>& node,
        const std::vector<uint32_t>& target_channels,
        uint32_t fade_cycles,
        ProcessingToken token);

    /**
     * @brief Routes a network's output to specific channels within a token domain
     * @param network Network to route (must be an audio sink)
     * @param target_channels Vector of channel indices to route the network's output to
     * @param fade_cycles Samples to fade over, rounded up to whole blocks and at least one
     * @param token Processing domain to route within
     *
     * Each channel the network is on or moves to follows a straight line from
     * its present weight, as route_node_to_channels does for a node.
     */
    void route_network_to_channels(
        const std::shared_ptr<Network::NodeNetwork>& network,
        const std::vector<uint32_t>& target_channels,
        uint32_t fade_cycles,
        ProcessingToken token);

    /**
     * @brief Sets how much of a node reaches each named channel over time.
     * @param node Node to route
     * @param weights Each channel named and its weight over seconds since this call; channels not named keep what they have
     * @param seconds Seconds the maps are read for, after which each channel holds what it reached and one held at 0
     *        is left; infinite to read them until the channel is routed again
     * @param every_sample Read the maps at every sample, one call each, instead of at block ends with a ramp between
     * @param token Processing domain to route within
     *
     * The node joins every named channel it is not on. The route is taken at
     * the next block's start, so the weights in use never change mid block.
     */
    void route_node_to_channels(
        const std::shared_ptr<Node>& node,
        ChannelWeights weights,
        double seconds,
        bool every_sample,
        ProcessingToken token);

    /**
     * @brief Sets how much of a network reaches each named channel over time, as route_node_to_channels does for a node.
     *
     * The network must be an audio sink. It is registered for audio and uses
     * every channel it is named on.
     */
    void route_network_to_channels(
        const std::shared_ptr<Network::NodeNetwork>& network,
        ChannelWeights weights,
        double seconds,
        bool every_sample,
        ProcessingToken token);

    /**
     * @brief Updates routing states for all nodes and networks for a given token
     * @param token Processing domain to update routing states for
     *
     * This method should be called at the end of each processing cycle to update the
     * routing states of all nodes and networks that are currently undergoing routing changes.
     * It handles the fade-in/out logic and transitions routing states as needed.
     */
    void update_routing_states_for_cycle(ProcessingToken token);

    /**
     * @brief Cleans up completed routing transitions for a given token
     * @param token Processing domain to clean up routing for
     *
     * This method should be called after routing states have been updated to remove any nodes
     * or networks that have completed their fade-out transitions and are no longer contributing
     * to the output of their previous channels.
     */
    void cleanup_completed_routing(ProcessingToken token);

    /**
     * @brief Sets the node configuration for this manager
     * @param config The NodeConfig to set
     */
    void set_node_config(const NodeConfig& config) { m_node_config = config; }

    /**
     * @brief Gets the current node configuration
     * @return Reference to the current NodeConfig
     */
    NodeConfig& get_node_config() { return m_node_config; }
    const NodeConfig& get_node_config() const { return m_node_config; }

    [[nodiscard]] bool is_network_registered(
        const std::shared_ptr<Network::NodeNetwork>& network,
        ProcessingToken token) const;

    /**
     * @brief Check if network is registered globally
     */
    bool is_network_registered(const std::shared_ptr<Network::NodeNetwork>& network);

private:
    /** @brief Seconds of a fade given in samples, rounded up to whole blocks and at least one. */
    [[nodiscard]] double seconds_of_fade(uint32_t fade_samples) const;

    /**
     * @brief Every registered node once, in the order they were added
     *
     * The audio thread reads it each block while other threads add to it.
     */
    Memory::SnapshotCell<std::vector<std::shared_ptr<Node>>> m_node_registry;

    std::atomic<uint64_t> m_revision { 0 };

    void mark_changed() noexcept { m_revision.fetch_add(1, std::memory_order_release); }

    /**
     * @brief Multi-modal map of processing tokens to their channel root nodes
     *
     * Each processing domain (token) can have multiple channels, each with its own RootNode.
     * Enables support for audio, visual, and custom processing domains.
     */
    std::unordered_map<ProcessingToken,
        std::unordered_map<unsigned int, std::shared_ptr<RootNode>>>
        m_token_roots;

    /**
     * @brief Registered custom processors for each processing token
     *
     * Maps each processing domain (token) to a custom processing function that
     * receives a span of all root nodes for that domain. Enables efficient
     * backend-specific or multi-channel processing.
     */
    std::unordered_map<ProcessingToken,
        std::function<void(std::span<RootNode*>)>>
        m_token_processors;

    /**
     * @brief Per-channel processors for each processing token
     *
     * Maps each processing domain to a per-channel processing function that
     * processes a single root node and returns processed data. This enables
     * fine-grained processing with data extraction capabilities.
     */
    std::unordered_map<ProcessingToken, TokenChannelProcessor> m_token_channel_processors;

    /**
     * @brief Per-sample processors for each processing token
     *
     * Maps each processing domain to a per-sample processing function that
     * processes a single sample and returns the processed value. This is useful
     * for low-level sample manipulation and custom processing.
     */
    std::unordered_map<ProcessingToken, TokenSampleProcessor> m_token_sample_processors;

    /**
     * @brief Global network registry (like m_Node_registry)
     */
    std::unordered_set<std::shared_ptr<Network::NodeNetwork>> m_network_registry;

    /**
     * @brief Audio networks, for OutputMode::AUDIO_SINK and AUDIO_COMPUTE
     *
     * Walked by the audio thread while other threads add and remove, so every
     * change publishes a new snapshot and a walk finishes on the one it began with.
     */
    Memory::SnapshotCell<std::unordered_map<ProcessingToken, std::vector<std::shared_ptr<Network::NodeNetwork>>>>
        m_audio_networks;

    /**
     * @brief Non-audio networks (token-level processing)
     * For NONE, GRAPHICS_BIND, CUSTOM output modes. Held as m_audio_networks is.
     */
    Memory::SnapshotCell<std::unordered_map<ProcessingToken, std::vector<std::shared_ptr<Network::NodeNetwork>>>>
        m_token_networks;

    /**
     * @brief Processing flags for each token's networks
     *
     * Used to prevent re-entrant processing of networks within the same cycle.
     */
    std::unordered_map<ProcessingToken, std::unique_ptr<std::atomic<bool>>> m_token_network_processing;

    std::atomic<bool> m_terminate_requested { false }; ///< Global termination flag

    uint32_t m_registered_sample_rate { 48000 }; ///< Sample rate for audio processing, used for normalization

    uint32_t m_registered_frame_rate { 60 }; ///< Frame rate for visual processing, used for timing and normalization

    uint32_t m_registered_block_size { 512 }; ///< Block size for audio processing, used for normalizationbuffer

    NodeConfig m_node_config; ///< Configuration for node creation and management

    /**
     * @brief Ensures a root node exists for the given token and channel
     * @param token Processing domain
     * @param channel Channel index
     *
     * Creates and registers a new root node if one does not already exist.
     */
    void ensure_root_exists(ProcessingToken token, unsigned int channel);

    /**
     * @brief Ensures that a processing token entry exists
     * @param token Processing domain
     * @param num_channels Number of channels to initialize (default: 1)
     *
     * Creates the necessary data structures for the given processing token
     * if they do not already exist.
     */
    void ensure_token_exists(ProcessingToken token, uint32_t num_channels = 1);

    /**
     * @brief Registers a node globally if not already registered
     * @param node Node to register
     *
     * Assigns a generated identifier if needed and adds the node to the registry.
     */
    void register_global(const std::shared_ptr<Node>& node);

    /**
     * @brief Adds the specified channel mask to a node's global registration
     * @param node Node to modify
     * @param channel_id Channel mask to set
     */
    void set_channel_mask(const std::shared_ptr<Node>& node, uint32_t channel_id);

    /**
     * @brief Unsets the specified channel mask from a node's global registration
     * @param node Node to modify
     * @param channel_id Channel mask to unset
     *
     * Removes the specified channel mask from the node's global registration.
     */
    void unset_channel_mask(const std::shared_ptr<Node>& node, uint32_t channel_id);

    /**
     * @brief Unregisters a node globally
     * @param node Node to unregister
     *
     * Removes the node from the global registry and cleans up any references.
     */
    void unregister_global(const std::shared_ptr<Node>& node);

    /**
     * @brief Scales a sample by the root of the node count, then softens its magnitude
     * @param sample Reference to the sample value to normalize
     * @param num_nodes Number of nodes in the processing chain
     *
     * Magnitudes above 0.95 ease toward a ceiling of 1.05 along a knee of width 0.1,
     * so the result can exceed 1.0. Values at or below 0.95 are unchanged.
     */
    void normalize_sample(double& sample, uint32_t num_nodes);


    /**
     * @brief Resets the processing state of audio networks for a token and channel
     * @param token Processing domain
     * @param channel Channel index
     */
    void reset_audio_network_state(ProcessingToken token, uint32_t channel = 0);

    /**
     * @brief Preprocess networks for a specific token
     * @param token Processing domain
     * @return true if preprocessing succeeded, false otherwise
     */
    bool preprocess_networks(ProcessingToken token);

    /**
     * @brief Postprocess networks for a specific token and channel
     * @param token Processing domain
     * @param channel Channel index
     */
    void postprocess_networks(ProcessingToken token, std::optional<uint32_t> channel);
};

}
