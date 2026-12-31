#pragma once

#include "MayaFlux/Nodes/Network/Control.hpp"
#include "MayaFlux/Nodes/Network/Operators/OperatorChain.hpp"
#include "MayaFlux/Nodes/Node.hpp"

namespace MayaFlux::Nodes::Network {

/**
 * @enum Topology
 * @brief Defines the structural relationships between nodes in the network
 */
enum class Topology : uint8_t {
    INDEPENDENT, ///< No connections, nodes process independently
    CHAIN, ///< Linear sequence: node[i] → node[i+1]
    RING, ///< Circular: last node connects to first
    GRID_2D, ///< 2D lattice with 4-connectivity
    GRID_3D, ///< 3D lattice with 6-connectivity
    SPATIAL, ///< Dynamic proximity-based (nodes within radius interact)
    CUSTOM ///< User-defined arbitrary topology
};

/**
 * @enum OutputMode
 * @brief Defines how the network's computational results are exposed
 */
enum class OutputMode : uint8_t {
    NONE, ///< Pure internal state, no external output
    AUDIO_SINK, ///< Aggregated audio samples sent to output
    AUDIO_COMPUTE, ///< processed each cycle but not sent to output
    GRAPHICS_BIND, ///< State available for visualization (read-only)
    CUSTOM ///< User-defined output handling via callbacks
};

/**
 * @class NodeNetwork
 * @brief Abstract base class for structured collections of nodes with defined
 * relationships
 *
 * DESIGN PRINCIPLES:
 * =================
 *
 * 1. OWNERSHIP: Networks own their nodes exclusively. Nodes within a network
 *    cannot be independently attached to NodeGraphManager channels.
 *
 * 2. PROCESSING: Networks are processed directly by NodeGraphManager, parallel
 *    to RootNodes. They are NOT summed through RootNode but manage their own
 *    internal processing pipeline.
 *
 * 3. OUTPUT ROUTING: Networks explicitly declare their output mode:
 *    - NONE: Pure internal computation (e.g., particle physics state)
 *    - AUDIO_SINK: Contributes to audio output (aggregated samples)
 *    - GRAPHICS_BIND: Data available for visualization (read-only)
 *    - CUSTOM: User-defined handling via callbacks
 *
 * 4. TOPOLOGY: Networks define relationships between nodes:
 *    - INDEPENDENT: No inter-node connections
 *    - CHAIN: Linear sequence (node[i] → node[i+1])
 *    - RING: Circular (last connects to first)
 *    - GRID_2D/3D: Spatial lattice with neighbor connections
 *    - SPATIAL: Dynamic proximity-based relationships
 *    - CUSTOM: Arbitrary user-defined topology
 *
 * 5. EXTENSIBILITY: Subclasses define:
 *    - Internal node data structure (spatial, physical, abstract)
 *    - Interaction behavior (forces, coupling, feedback)
 *    - Aggregation logic (how to combine node outputs)
 *    - Initialization patterns (how to populate the network)
 *
 * PHILOSOPHY:
 * ===========
 *
 * NodeNetworks embody "structure IS content" - the relationships between
 * nodes define emergent behavior. They bridge individual node computation
 * with collective, coordinated behavior patterns (swarms, resonances,
 * waveguides, recursive growth).
 *
 * Networks are NOT:
 * - Buffers (no sequential data storage)
 * - Processors (no transformation pipelines)
 * - Simple node containers (relationships matter)
 *
 * Networks ARE:
 * - Relational structures for coordinated node behavior
 * - Generators of emergent complexity from simple rules
 * - Cross-domain abstractions (audio, visual, control unified)
 *
 * USAGE PATTERN:
 * ==============
 *
 * ```cpp
 * // Create network via builder or subclass constructor
 * auto particles = std::make_shared<ParticleNetwork>(1000);
 * particles->set_output_mode(OutputMode::GRAPHICS_BIND);
 * particles->initialize_random_positions();
 *
 * // Register with NodeGraphManager (NOT RootNode)
 * node_graph_manager->add_network(particles, ProcessingToken::VISUAL_RATE);
 *
 * // NodeGraphManager calls process_batch() each frame
 * // Graphics nodes can read network state for visualization
 * auto geom = std::make_shared<NetworkGeometryNode>(particles);
 * ```
 */
class MAYAFLUX_API NodeNetwork : public std::enable_shared_from_this<NodeNetwork> {
public:
    virtual ~NodeNetwork() = default;

    //-------------------------------------------------------------------------
    // Core Abstract Interface (MUST be implemented by subclasses)
    //-------------------------------------------------------------------------

    /**
     * @brief Process the network for the given number of samples
     * @param num_samples Number of samples/frames to process
     *
     * Subclasses implement their specific processing logic:
     * 1. Update internal state (physics, relationships, etc.)
     * 2. Process individual nodes
     * 3. Apply inter-node interactions
     * 4. Aggregate outputs if needed
     *
     * Called by NodeGraphManager during token processing.
     */
    virtual void process_batch(unsigned int num_samples) = 0;

    /**
     * @brief Get the number of nodes in the network
     * @return Total node count
     *
     * Used for introspection, visualization, and validation.
     */
    [[nodiscard]] virtual size_t get_node_count() const = 0;

    //-------------------------------------------------------------------------
    // Output Interface (Default implementations provided)
    //-------------------------------------------------------------------------

    /**
     * @brief Get cached audio buffer from last process_batch()
     * @return Optional vector of samples
     *
     * Returns the buffer generated by the most recent process_batch() call.
     * All channels requesting this network's output get the same buffer.
     */
    [[nodiscard]] virtual std::optional<std::vector<double>> get_audio_buffer() const;

    /**
     * @brief Get output of specific internal node as audio buffer (for ONE_TO_ONE mapping)
     * @param index Index of node in network
     * @return Optional span of samples for this node, or nullopt if not applicable
     *
     * For networks with multiple nodes, this allows external entities to access
     * individual node outputs as separate audio buffers. Useful for granular
     * synthesis, multi-voice processing, etc.
     */
    [[nodiscard]] virtual std::optional<std::span<const double>>
    get_node_audio_buffer(size_t /*index*/) const { return std::nullopt; }

    //-------------------------------------------------------------------------
    // Configuration (Non-virtual, base class managed)
    //-------------------------------------------------------------------------

    /**
     * @brief Set the network's output routing mode
     */
    void set_output_mode(OutputMode mode) { m_output_mode = mode; }

    /**
     * @brief Get the current output routing mode
     */
    [[nodiscard]] OutputMode get_output_mode() const { return m_output_mode; }

    /**
     * @brief Set the network's topology
     */
    virtual void set_topology(Topology topology) { m_topology = topology; }

    /**
     * @brief Get the current topology
     */
    [[nodiscard]] Topology get_topology() const { return m_topology; }

    /**
     * @brief Enable/disable the network
     *
     * Disabled networks skip processing but maintain state.
     */
    void set_enabled(bool enabled) { m_enabled = enabled; }

    /**
     * @brief Check if network is enabled
     */
    [[nodiscard]] bool is_enabled() const { return m_enabled; }

    //-------------------------------------------------------------------------
    // Introspection (Optional overrides for subclass-specific data)
    //-------------------------------------------------------------------------

    /**
     * @brief Get network metadata for debugging/visualization
     * @return Map of property names to string representations
     *
     * Subclasses can override to expose internal state:
     * - Particle count, average velocity
     * - Modal frequencies, decay times
     * - Waveguide delay lengths
     * etc.
     */
    [[nodiscard]] virtual std::unordered_map<std::string, std::string>
    get_metadata() const;

    /**
     * @brief The nodes and networks that drive this one: through its controls, its mapped parameters and its exciters.
     *
     * Those that drive an operator are given by NetworkOperator::get_feeds().
     */
    [[nodiscard]] virtual std::vector<NetworkFeed> get_feeds() const;

    /**
     * @brief How the elements of this network act on each other, for a network that has such relations.
     *
     * A parent on its child, a mode on the one it is coupled to, a slot on the one derived from it.
     */
    [[nodiscard]] virtual std::vector<NetworkLink> get_links() const { return {}; }

    /**
     * @brief Get output of specific internal node (for ONE_TO_ONE mapping)
     * @param index Index of node in network
     * @return Output value, or nullopt if not applicable
     */
    [[nodiscard]] virtual std::optional<double> get_node_output(size_t index) const
    {
        return std::nullopt; // Default: not supported
    }

    //-------------------------------------------------------------------------
    // Lifecycle Hooks (Optional overrides)
    //-------------------------------------------------------------------------

    /**
     * @brief Called once before first process_batch()
     *
     * Use for expensive one-time initialization:
     * - Building neighbor maps
     * - Allocating buffers
     * - Computing lookup tables
     */
    virtual void initialize() { }

    /**
     * @brief Reset network to initial state
     *
     * Override to implement network-specific reset logic:
     * - Clear particle velocities
     * - Reset modal phases
     * - Rebuild topology
     */
    virtual void reset() { }

    //-------------------------------------------------------------------------
    // Mapping Hooks
    //-------------------------------------------------------------------------

    /**
     * @brief Map external node output to network parameter
     * @param param_name Parameter name (network-specific, e.g., "brightness",
     * "frequency")
     * @param source Single node for BROADCAST
     * @param mode Mapping mode
     * @note Default implementation stores mapping; subclasses handle in
     * process_batch(). This methoud SHOULD BE OVERRIDDEN by child classes that
     * need to handle parameter mappings.
     */
    virtual void map_parameter(const std::string& param_name,
        const std::shared_ptr<Node>& source,
        MappingMode mode = MappingMode::BROADCAST);
    /**
     * @brief Map external node network to network parameters (ONE_TO_ONE)
     * @param param_name Parameter name
     * @param source_network NodeNetwork with matching node count
     * @note Default implementation stores mapping; subclasses handle in
     * process_batch(). This methoud SHOULD BE OVERRIDDEN by child classes that
     * need to handle parameter mappings.
     */
    virtual void
    map_parameter(const std::string& param_name,
        const std::shared_ptr<NodeNetwork>& source_network);
    /**
     * @brief Remove parameter mapping
     */
    virtual void unmap_parameter(const std::string& param_name);

    //-------------------------------------------------------------------------
    // Typed Controls
    //-------------------------------------------------------------------------

    /**
     * @brief Apply the members of this network's Controls struct that hold a value.
     *
     * A network opts in with `using Controls = ...`, a struct of Control members
     * declared with MF_DESCRIBE, and holds the reference declare_controls()
     * returns. A member named `scale` is applied to the output scale by the
     * base, so an audio network lists it first. Members left empty are
     * untouched, so `net->set({ .decay = lfo })` changes only decay.
     * Designators follow the struct's declaration order. A node source maps in
     * BROADCAST and a network source in ONE_TO_ONE. The string based
     * map_parameter stays for names a user invents. A number may be set from
     * any thread while a block renders. Attaching or removing a node or network
     * source belongs outside process_batch, as with the operator chain.
     */
    template <typename Self>
    void set(this Self& self, const typename Self::Controls& incoming)
    {
        static_cast<NodeNetwork&>(self).m_controls_store.merge(incoming);
    }

    /**
     * @brief The controls with the values the network holds now.
     *
     * A mapped member still reports its source. A network may offer
     * read_controls(Controls&) to fill members whose value lives elsewhere.
     */
    template <typename Self>
    [[nodiscard]] typename Self::Controls get(this const Self& self)
    {
        const NodeNetwork& base = self;
        auto current = base.m_controls_store.snapshot<typename Self::Controls>(&base.m_output_scale);
        if constexpr (requires { self.read_controls(current); }) {
            self.read_controls(current);
        }
        return current;
    }

    /**
     * @brief The struct given to declare_controls() as a tree of its members, with the values get() gives.
     *
     * For what does not know the type, such as an inspector. The key of each accessor is its
     * FacetMember, as NetworkFeed::member is. Nothing can be written through it.
     *
     * @param find Finds this again each time the tree is read, or returns null once it is gone.
     */
    [[nodiscard]] AccessorTree control_members(const DescribedControls<NodeNetwork>::Find& find) const { return m_described.tree(find); }

    /**
     * @brief Set the scalar multiplier applied to the network's output buffer after processing
     * @param scale Linear scale factor (1.0 = unity relative to the network's own output normalization, 0.0 = silence, >1.0 = amplify)
     *
     * The meaning of unity depends on the network type. ResonatorNetwork sums all
     * resonator outputs and divides by sqrt(resonator_count) (RMS normalization)
     * before this scale is applied, keeping perceived loudness roughly stable as
     * resonators are added or removed. This is a statistical approximation: it
     * assumes resonators are not strongly phase-correlated. When resonators share
     * a single exciter and are tuned closely (the common formant-synthesis case),
     * their peaks can align more than RMS assumes, so true worst-case output can
     * exceed what RMS normalization implies. FinalLimiterProcessor at the root
     * audio buffer remains the actual safety backstop regardless of this scale.
     *
     * If a specific relationship to raw resonator count is needed (e.g.
     * compensating toward the sum a single resonator alone would produce), scale
     * relative to get_node_count(): scale ~= sqrt(get_node_count()) approaches
     * raw uncompensated sum, scale ~= 1.0 / sqrt(get_node_count()) approaches
     * per-resonator average.
     */
    void set_output_scale(double scale) { m_output_scale = scale; }

    /**
     * @brief Get the current output scale factor
     */
    [[nodiscard]] double get_output_scale() const { return m_output_scale; }

    //-------------------------------------------------------------------------
    // Channel Registration (Mirrors Node interface)
    //-------------------------------------------------------------------------

    /**
     * @brief Register network usage on a specific channel
     * @param channel_id Channel index
     *
     * Networks can be registered to multiple channels like regular nodes.
     * Channel registration determines where network output is routed.
     */
    void add_channel_usage(uint32_t channel_id);

    /**
     * @brief Unregister network from a specific channel
     * @param channel_id Channel index
     */
    void remove_channel_usage(uint32_t channel_id);

    /**
     * @brief Check if network is registered on a channel
     * @param channel_id Channel index
     * @return true if registered on this channel
     */
    [[nodiscard]] bool is_registered_on_channel(uint32_t channel_id) const;

    /**
     * @brief Get all channels this network is registered on
     * @return Vector of channel indices
     */
    [[nodiscard]] std::vector<uint32_t> get_registered_channels() const;

    /**
     * @brief Get channel mask (bitfield of registered channels)
     */
    [[nodiscard]] uint32_t get_channel_mask() const { return m_channel_mask; }

    /**
     * @brief Set channel mask directly
     */
    void set_channel_mask(uint32_t mask) { m_channel_mask = mask; }

    /**
     * @brief Check if network has been processed this cycle (lock-free)
     * @return true if processed this cycle
     */
    [[nodiscard]] bool is_processed_this_cycle() const;

    /**
     * @brief Mark network as processing or not (lock-free)
     */
    void mark_processing(bool processing);

    /**
     * @brief Mark network as processed this cycle (lock-free)
     */
    void mark_processed(bool processed);

    /**
     * @brief Check if network is currently processing (lock-free)
     * @return true if currently processing
     */
    [[nodiscard]] bool is_processing() const;

    /**
     * @brief Request a reset from a specific channel
     * @param channel_id Channel index
     */
    void request_reset_from_channel(uint32_t channel_id);

    virtual NetworkOperator* get_operator() { return nullptr; }
    virtual const NetworkOperator* get_operator() const { return nullptr; }

    virtual bool has_operator() const { return false; }

    /**
     * @brief Access this network's operator chain.
     * @note Each subclass determines when to process the chain.
     */
    [[nodiscard]] std::shared_ptr<OperatorChain> get_operator_chain() const
    {
        return m_operator_chain;
    }

    /**
     * @brief Construct an operator, append it to this network's chain and return it.
     *
     * An operator that is constructible from a shared_ptr to this concrete
     * network followed by the arguments receives the network as its first
     * argument; any other operator is built from the arguments alone.
     * `gong->add<ModalDampingOperator>()` therefore needs no network argument,
     * and a host of the wrong type does not compile. The network must be owned
     * by a shared_ptr. Call outside process_batch.
     */
    template <typename Op, typename Self, typename... Args>
    std::shared_ptr<Op> add(this Self& self, Args&&... args)
    {
        std::shared_ptr<Op> op;
        if constexpr (std::constructible_from<Op, std::shared_ptr<Self>, Args...>) {
            op = std::make_shared<Op>(
                std::static_pointer_cast<Self>(self.shared_from_this()),
                std::forward<Args>(args)...);
        } else {
            op = std::make_shared<Op>(std::forward<Args>(args)...);
        }
        self.m_operator_chain->add(op);
        return op;
    }

    /**
     * @brief Retrieves the current routing state of the network
     * @return Reference to the current RoutingState structure
     *
     * This method provides access to the network's current routing state, which
     * includes information about fade-in/out (Active) phases, channel counts, and elapsed cycles.
     * The routing state is used to manage smooth transitions when routing changes occur,
     * ensuring seamless audio output during dynamic reconfigurations of the processing graph.
     */
    [[nodiscard]] const RoutingState& get_routing_state() const { return m_routing_state; }

    /**
     * @brief Retrieves the current routing state of the network (non-const)
     * @return Reference to the current RoutingState structure
     */
    RoutingState& get_routing_state() { return m_routing_state; }

    /**
     * @brief Checks if the network is currently in a routing transition phase
     * @return true if the network is in a fade-in or fade-out (Active) phase
     *
     * This method checks the network's routing state to determine if it is currently
     * undergoing a routing transition, such as fading in or out. This information
     * can be used by processing algorithms to adjust their behavior during transitions,
     * ensuring smooth audio output without artifacts.
     */
    [[nodiscard]] bool needs_channel_routing() const
    {
        return m_routing_state.engaged();
    }

    void set_sample_rate(uint32_t sample_rate) { m_sample_rate = sample_rate; }
    [[nodiscard]] uint32_t get_sample_rate() const { return m_sample_rate; }
    void set_block_size(uint32_t block_size) { m_block_size = block_size; }
    [[nodiscard]] uint32_t get_block_size() const { return m_block_size; }

    /**
     * @brief Frame rate the owning manager runs visual processing at.
     */
    void set_frame_rate(uint32_t frame_rate) { m_frame_rate = frame_rate; }
    [[nodiscard]] uint32_t get_frame_rate() const { return m_frame_rate; }

    /**
     * @brief Seconds one visual frame advances this network.
     * @return The override if one was set, otherwise the frame period.
     */
    [[nodiscard]] float get_timestep() const
    {
        if (m_timestep) {
            return *m_timestep;
        }
        return m_frame_rate > 0 ? 1.0F / static_cast<float>(m_frame_rate) : 0.0F;
    }

    /**
     * @brief Advance this network by a fixed number of seconds per frame
     *        instead of the frame period.
     */
    void set_timestep(float dt) { m_timestep = dt; }

    /**
     * @brief Return to the frame period.
     */
    void clear_timestep() { m_timestep.reset(); }

protected:
    //-------------------------------------------------------------------------
    // Protected State (Accessible to subclasses)
    //-------------------------------------------------------------------------

    Topology m_topology = Topology::INDEPENDENT;
    OutputMode m_output_mode = OutputMode::NONE;
    bool m_enabled = true;
    bool m_initialized = false;
    uint32_t m_sample_rate { s_registered_sample_rate };
    uint32_t m_block_size { 512 };
    uint32_t m_frame_rate { s_registered_frame_rate };
    std::optional<float> m_timestep;

    std::shared_ptr<OperatorChain> m_operator_chain = std::make_shared<OperatorChain>();

    /**
     * @brief Ensure initialize() is called exactly once
     */
    void ensure_initialized();

    /**
     * @brief Create the network's controls struct and keep it alive.
     * @return The struct, owned by this network, for the child to read.
     *
     * Call once from the constructor's initializer list and hold the result in
     * a reference member. The struct must be described and every member a
     * Control.
     */
    template <typename C, typename Self>
    [[nodiscard]] C& declare_controls(this Self& self)
    {
        auto& owner = static_cast<NodeNetwork&>(self);
        owner.m_described = DescribedControls<NodeNetwork>::template of<C, &NodeNetwork::template take_controls<C, Self>>();
        return owner.m_controls_store.template declare<C>();
    }

    /** @brief The control a parameter mapped by name reaches, or null when no control is called that. */
    [[nodiscard]] const void* control_called(std::string_view name) const { return m_described.called(name); }

    /**
     * @brief Read node sources and apply the shared `scale`.
     *
     * Call once per block before reading the controls struct.
     */
    void refresh_controls();

    //-------------------------------------------------------------------------
    // Utility Functions (Helper methods for subclasses)
    //-------------------------------------------------------------------------

    /**
     * @brief Build neighbor map for GRID_2D topology
     * @param width Grid width
     * @param height Grid height
     * @return Map of node index to neighbor indices (4-connectivity)
     */
    static std::unordered_map<size_t, std::vector<size_t>>
    build_grid_2d_neighbors(size_t width, size_t height);

    /**
     * @brief Build neighbor map for GRID_3D topology
     * @param width Grid width
     * @param height Grid height
     * @param depth Grid depth
     * @return Map of node index to neighbor indices (6-connectivity)
     */
    static std::unordered_map<size_t, std::vector<size_t>>
    build_grid_3d_neighbors(size_t width, size_t height, size_t depth);

    /**
     * @brief Build neighbor map for RING topology
     * @param count Total node count
     * @return Map of node index to [prev, next] indices
     */
    static std::unordered_map<size_t, std::vector<size_t>>
    build_ring_neighbors(size_t count);

    /**
     * @brief Build neighbor map for CHAIN topology
     * @param count Total node count
     * @return Map of node index to [next] or [prev] index
     */
    static std::unordered_map<size_t, std::vector<size_t>>
    build_chain_neighbors(size_t count);

    /**
     * @brief Apply m_output_scale to m_last_audio_buffer
     *
     * Call at the end of each concrete process_batch() after all samples are written.
     */
    void apply_output_scale();

    struct ParameterMapping {
        std::string param_name;
        MappingMode mode;
        uint64_t param_hash {};

        // Storage for mapped sources
        std::shared_ptr<Node> broadcast_source; // For BROADCAST
        std::shared_ptr<NodeNetwork> network_source; // For ONE_TO_ONE
    };

    std::vector<ParameterMapping> m_parameter_mappings;

    //-------------------------------------------------------------------------
    // Channel State (Same as Node)
    //-------------------------------------------------------------------------

    /// Bitfield of channels this network is registered on
    std::atomic<uint32_t> m_channel_mask { 0 };
    std::atomic<uint32_t> m_pending_reset_mask { 0 };

    /// Per-channel processing state (lock-free atomic flags)
    std::atomic<bool> m_processing_state { false };
    std::atomic<bool> m_processed_this_cycle { false };

    // Cached buffer from last process_batch() call
    mutable std::vector<double> m_last_audio_buffer;
    mutable std::atomic_flag m_audio_buffer_lock = ATOMIC_FLAG_INIT; ///< Spinlock guarding m_last_audio_buffer
    double m_output_scale { 1.0 }; ///< Post-processing scalar applied to m_last_audio_buffer each batch

private:
    ControlStore m_controls_store;
    DescribedControls<NodeNetwork> m_described; ///< Of the struct declare_controls() was given

    template <typename C, typename Self>
    [[nodiscard]] static C take_controls(const NodeNetwork& base)
    {
        const auto& self = static_cast<const Self&>(base);
        C now = base.m_controls_store.template snapshot<C>(&base.m_output_scale);
        if constexpr (requires { self.read_controls(now); }) {
            self.read_controls(now);
        }
        return now;
    }

    //-------------------------------------------------------------------------
    // String Conversion (For metadata/debugging)
    //-------------------------------------------------------------------------

    static std::string topology_to_string(Topology topo);

    static std::string output_mode_to_string(OutputMode mode);

    RoutingState m_routing_state;
};

/**
 * @brief Extract num_samples from node into buffer using snapshot guard
 * @param node        Source node to extract from
 * @param buffer      Output buffer, resized to num_samples and filled
 * @param buffer_pos  Position counter, reset to 0 before extraction
 * @param num_samples Frames to produce
 * @note The node's state is saved and restored, so extraction does not
 *       disturb its regular processing.
 */
MAYAFLUX_API void extract_node_samples(
    const std::shared_ptr<Nodes::Node>& node,
    std::vector<double>& buffer,
    size_t& buffer_pos,
    size_t num_samples);

inline size_t Control::element_count() const
{
    return m_network ? m_network->get_node_count() : 0;
}

inline std::optional<double> Control::at(size_t index) const
{
    if (m_network) {
        return m_network->get_node_output(index);
    }
    return has_value() ? std::optional<double> { value() } : std::nullopt;
}

} // namespace MayaFlux::Nodes::Network
