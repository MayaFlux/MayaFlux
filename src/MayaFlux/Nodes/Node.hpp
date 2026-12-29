#pragma once

#include "GpuContext.hpp"
#include "MayaFlux/Core/ProcessingTokens.hpp"
#include "MayaFlux/Nodes/NodeUtils.hpp"

/**
 * @namespace MayaFlux::Nodes
 * @brief Contains the node-based computational processing system components
 *
 * The Nodes namespace provides a flexible, composable processing architecture
 * based on the concept of interconnected computational nodes. Each node represents a
 * discrete transformation unit that can be connected to other nodes to form
 * complex processing networks and computational graphs.
 */
namespace MayaFlux::Nodes {

/**
 * @enum ModulatorRole
 * @brief Describes the role a modulator node plays relative to its owner.
 */
enum class ModulatorRole : uint8_t {
    SignalMod,
    FrequencyMod,
    AmplitudeMod,
    Lhs,
    Rhs,
    ChainLink,
};

/**
 * @struct ModulatorTree
 * @brief Recursive tree node describing a modulator and all of its own modulators.
 */
struct ModulatorTree {
    ModulatorRole role {};
    std::shared_ptr<Node> node;
    std::vector<ModulatorTree> modulators;
};

/**
 * @class NodeContext
 * @brief Base context class for node callbacks
 *
 * Provides basic context information for callbacks and can be
 * extended by specific node types to include additional context.
 * The NodeContext serves as a container for node state information
 * that is passed to callback functions, allowing callbacks to
 * access relevant node data during execution.
 *
 * Node implementations can extend this class to provide type-specific
 * context information, which can be safely accessed using the as<T>() method.
 */
class MAYAFLUX_API NodeContext {
public:
    virtual ~NodeContext() = default;

    /**
     * @brief Current sample value
     *
     * The most recent output value produced by the node.
     * This is the primary data point that callbacks will typically use.
     */
    double value;

    /**
     * @brief Safely cast to a derived context type
     * @tparam T The derived context type to cast to
     * @return Pointer to the derived context or nullptr if types don't match
     *
     * Provides type-safe access to derived context classes. If the requested
     * type matches the actual type of this context, returns a properly cast
     * pointer. Otherwise, returns nullptr to prevent unsafe access.
     *
     * Example:
     * ```cpp
     * if (auto filter_ctx = ctx.as<FilterContext>()) {
     *     // Access filter-specific context members
     *     double gain = filter_ctx->gain;
     * }
     * ```
     */
    template <typename T>
    T* as()
    {
        return dynamic_cast<T*>(this);
    }

    template <typename T>
    const T* as() const
    {
        return dynamic_cast<const T*>(this);
    }

protected:
    /**
     * @brief Protected constructor for NodeContext
     * @param value The current sample value
     * @param type String identifier for the context type
     *
     * This constructor is protected to ensure that only derived classes
     * can create context objects, with proper type identification.
     */
    NodeContext(double value)
        : value(value)
    {
    }
};

/**
 * @class Node
 * @brief Base interface for all computational processing nodes
 *
 * The Node class defines the fundamental interface for all processing components
 * in the MayaFlux engine. Nodes are the basic building blocks of transformation chains
 * and can be connected together to create complex computational graphs.
 *
 * Each node processes data on a sample-by-sample basis, allowing for flexible
 * real-time processing. Nodes can be:
 * - Connected in series (output of one feeding into input of another)
 * - Combined in parallel (outputs mixed together)
 * - Multiplied (outputs multiplied together)
 *
 * The node system supports both single-sample processing for real-time applications
 * and batch processing for more efficient offline processing.
 */
class MAYAFLUX_API Node {

public:
    /**
     * @brief Virtual destructor for proper cleanup of derived classes
     */
    virtual ~Node() = default;

    /**
     * @brief Processes a single data sample
     * @param input The input sample value
     * @return The processed output sample value
     *
     * This is the core processing method that all nodes must implement.
     * It takes a single input value, applies the node's transformation algorithm,
     * and returns the resulting output value.
     *
     * For generator nodes that don't require input (like oscillators or stochastic generators),
     * the input parameter may be ignored.
     * Note: This method does NOT mark the node as processed. That responsibility
     * belongs to the caller, typically a chained parent node or the root node.
     */
    virtual double process_sample(double input = 0.) = 0;

    /**
     * @brief Processes multiple samples at once
     * @param num_samples Number of samples to process
     * @return Vector containing the processed samples
     *
     * This method provides batch processing capability for more efficient
     * processing of multiple samples. The default implementation typically
     * calls process_sample() for each sample, but specialized nodes can
     * override this with more optimized batch processing algorithms.
     */
    virtual std::vector<double> process_batch(unsigned int num_samples) = 0;

    /**
     * @brief Registers a callback to be called on each tick
     * @param callback Function to call with the current node context
     *
     * Registers a callback function that will be called each time the node
     * produces a new output value. The callback receives a NodeContext object
     * containing information about the node's current state.
     *
     * This mechanism enables external components to monitor and react to
     * the node's activity without interrupting the processing flow.
     *
     * Example:
     * ```cpp
     * node->on_tick([](NodeContext& ctx) {
     *     std::cout << "Node produced value: " << ctx.value << std::endl;
     * });
     * ```
     *
     * @return Id of the registration, usable with unhook(). A callback equivalent to one
     * already registered is not added again and the existing id is returned.
     */
    virtual HookId on_tick(const NodeHook& callback);

    /**
     * @brief Registers a conditional callback
     * @param condition Predicate that determines when callback should be triggered
     * @param callback Function to call when condition is met
     *
     * Registers a callback function that will be called only when the specified
     * condition is met. The condition is evaluated each time the node produces
     * a new output value, and the callback is triggered only if the condition
     * returns true.
     *
     * This mechanism enables selective monitoring and reaction to specific
     * node states or events, such as threshold crossings or pattern detection.
     *
     * Example:
     * ```cpp
     * node->on_tick_if(
     *     [](NodeContext& ctx) { return ctx.value > 0.8; },
     *     [](NodeContext& ctx) { std::cout << "Threshold exceeded!" << std::endl; }
     * );
     * ```
     */
    virtual HookId on_tick_if(const NodeCondition& condition, const NodeHook& callback);

    /**
     * @brief Removes a previously registered callback
     * @param callback The callback to remove
     * @return True if the callback was found and removed, false otherwise
     *
     * Unregisters a callback that was previously registered with on_tick().
     * After removal, the callback will no longer be triggered when the node
     * produces new output values.
     *
     * This method is useful for cleaning up callbacks when they are no longer
     * needed, preventing memory leaks and unnecessary processing.
     */
    virtual bool remove_hook(const NodeHook& callback);

    /**
     * @brief Removes a previously registered conditional callback
     * @param callback The callback part of the conditional callback to remove
     * @return True if the callback was found and removed, false otherwise
     *
     * Unregisters a conditional callback that was previously registered with
     * on_tick_if(). After removal, the callback will no longer be triggered
     * even when its condition is met.
     *
     * This method is useful for cleaning up conditional callbacks when they
     * are no longer needed, preventing memory leaks and unnecessary processing.
     */
    virtual bool remove_conditional_hook(const NodeCondition& callback);

    /**
     * @brief Removes all registered callbacks
     *
     * Unregisters all callbacks that were previously registered with on_tick()
     * and on_tick_if(). After calling this method, no callbacks will be triggered
     * when the node produces new output values.
     *
     * This method is useful for completely resetting the node's callback system,
     * such as when repurposing a node or preparing for cleanup.
     */
    virtual void remove_all_hooks();

    /**
     * @brief Removes the one registration with this id, whichever hook list holds it
     * @param id Id returned by an on_* registration of this node
     * @return True if the registration existed and was removed
     */
    virtual bool unhook(HookId id);

    /**
     * @brief Resets the processed state of the node and any attached input nodes
     *
     * This method is used by the processing system to reset the processed state
     * of the node at the end of each processing cycle. This ensures that
     * all nodes are marked as unprocessed before the cycle next begins, allowing
     * the system to correctly identify which nodes need to be processed.
     */
    virtual void reset_processed_state();

    /**
     * @brief Retrieves the most recent output value produced by the node
     * @return The last output sample value
     *
     * This method provides access to the node's most recent output without
     * triggering additional processing. It's useful for monitoring node state,
     * debugging, and for implementing feedback loops where a node needs to
     * access its previous output.
     *
     * The returned value represents the last sample that was produced by
     * the node's process_sample() method.
     */
    inline virtual double get_last_output() { return m_last_output; }

    /**
     * @brief Exclude this node's output from the graph it is registered in.
     * @param excluded True to process the node without adding its output to the graph, false to restore.
     *
     * The node is processed every cycle as usual: its state advances, its hooks fire and
     * get_last_output() stays valid for anything that reads it. Only its contribution to the
     * sum of the root it is registered on is left out. Calls to process_sample() or
     * process_batch() are not affected.
     */
    virtual void exclude_output_from_graph(bool excluded = true);

    /** @brief True if the node's output is excluded from the graph. */
    [[nodiscard]] virtual bool is_output_excluded_from_graph() const;

    /**
     * @brief Mark the specificed channel as a processor/user
     * @param channel_id The ID of the channel to register
     *
     * This method uses a bitmask to track which channels are currently using this node.
     * It allows the node to manage its state based on channel usage, which is important
     * for the audio engine's processing lifecycle. When a channel registers usage,
     * the node can adjust its processing state accordingly, such as preventing state resets
     * within the same cycle, or use the same output for multiple channels
     */
    void register_channel_usage(uint32_t channel_id);

    /**
     * @brief Removes the specified channel from the usage tracking
     * @param channel_id The ID of the channel to unregister
     */
    void unregister_channel_usage(uint32_t channel_id);

    /**
     * @brief Adds one inherited use of a channel to this node and its modulators
     * @param channel_id The channel the consuming node is used on
     *
     * register_channel_usage is a channel claiming the node directly through
     * routing. This is the counted form: a consuming node adds one use on each
     * modulator it holds. The channel stays in this node's mask until every
     * use added here has been removed, so several consumers can share one
     * modulator without one of them withdrawing the channel from the others.
     */
    void add_channel_usage(uint32_t channel_id);

    /**
     * @brief Removes one inherited use added by add_channel_usage
     * @param channel_id The channel the consuming node was used on
     */
    void remove_channel_usage(uint32_t channel_id);

    /**
     * @brief Gives a newly held modulator every channel this node is used on
     * @param modulator The node being attached, ignored when null
     *
     * Call from a setter after assigning the modulator.
     */
    void adopt_modulator(const std::shared_ptr<Node>& modulator);

    /**
     * @brief Withdraws every channel this node gave a modulator through adopt_modulator
     * @param modulator The node being detached, ignored when null
     *
     * Call from a setter before replacing or clearing the modulator.
     */
    void release_modulator(const std::shared_ptr<Node>& modulator);

    /**
     * @brief Clears the processed flag on every node in this node's modulator tree
     *
     * A snapshot sample of a node processes its modulators and marks them
     * processed. restore_state() rewinds their values but not that flag, so
     * snapshot consumers call this after restoring.
     */
    void clear_modulator_processed_state();

    /**
     * @brief Checks if the node is currently used by a specific channel
     * @param channel_id The ID of the channel to check
     */
    [[nodiscard]] bool is_used_by_channel(uint32_t channel_id) const;

    /**
     * @brief Requests a reset of the processed state from a specific channel
     * @param channel_id The ID of the channel requesting the reset
     *
     * This method is called by channels to signal that they have completed their
     * processing and that the node's processed state should be reset. It uses a bitmask
     * to track pending resets and ensures that all channels have completed before
     * actually resetting the node's state.
     */
    void request_reset_from_channel(uint32_t channel_id);

    /**
     * @brief Retrieves the current bitmask of active channels using this node
     * @return Bitmask where each bit represents an active channel
     *
     * This method returns the current bitmask that tracks which channels
     * are actively using this node. Each bit in the mask corresponds to a
     * specific channel ID, allowing the node to manage its state based on
     * channel usage.
     */
    [[nodiscard]] const inline std::atomic<uint32_t>& get_channel_mask() const { return m_active_channels_mask; }

    /**
     * @brief Updates the context object with the current node state
     * @param value The current sample value
     *
     * This method is responsible for updating the NodeContext object
     * with the latest state information from the node. It is called
     * internally whenever a new output value is produced, ensuring that
     * the context reflects the current state of the node for use in callbacks.
     */
    virtual void update_context(double value) = 0;

    /**
     * @brief Retrieves the last created context object
     * @return Reference to the last NodeContext object
     *
     * This method provides access to the most recent NodeContext object
     * created by the node. This context contains information about the
     * node's state at the time of the last output generation.
     */
    virtual NodeContext& get_last_context() = 0;

    /**
     * @brief Sets whether the node is compatible with GPU processing
     * @param compatible True if the node supports GPU processing, false otherwise
     */
    virtual void set_gpu_compatible(bool compatible)
    {
        m_gpu_compatible = compatible;
        if (compatible) {
            m_timing_rate = m_frame_rate; // Use frame rate for timing calculations if GPU compatible
        } else {
            m_timing_rate = m_sample_rate; // Use sample rate for timing calculations if not GPU compatible
        }
    }

    /**
     * @brief Checks if the node supports GPU processing
     * @return True if the node is GPU compatible, false otherwise
     */
    [[nodiscard]] bool is_gpu_compatible() const { return m_gpu_compatible; }

    /**
     * @brief Provides access to the GPU data buffer
     * @return Span of floats representing the GPU data buffer
     * This method returns a span of floats that represents the GPU data buffer
     * associated with this node. The buffer contains data that can be uploaded to the GPU
     * for processing, enabling efficient execution in GPU-accelerated pipelines.
     */
    [[nodiscard]] std::span<const float> get_gpu_data_buffer() const;

    /**
     * @brief Set the sample rate. A node timed by its sample rate works its step out again.
     *
     * A node starts at s_registered_sample_rate. The modulators it holds keep the timing they
     * have: put one on the clock of its carrier by registering it there, or set its rate by hand.
     *
     * @param sample_rate Samples per second
     */
    void set_sample_rate(uint32_t sample_rate)
    {
        const uint32_t previous = std::exchange(m_sample_rate, sample_rate);
        if (m_timing_rate == previous) {
            m_timing_rate = sample_rate;
            refresh_timing();
        }
    }
    [[nodiscard]] uint32_t get_sample_rate() const { return m_sample_rate; }

    void set_frame_rate(uint32_t frame_rate) { m_frame_rate = frame_rate; }
    [[nodiscard]] uint32_t get_frame_rate() const { return m_frame_rate; }

    /**
     * @brief Work out again whatever this node derives from the rate it runs at
     *
     * The graph calls it when it puts a node on the frame clock. Code that runs a node
     * itself calls it after changing the node's rates. Nothing by default.
     */
    virtual void refresh_timing() { }

protected:
    /**
     * @brief Notifies all registered callbacks with the current context
     * @param value The current sample value
     *
     * This method is called by the node implementation when a new output value
     * is produced. It creates a context object using create_context(), then
     * calls all registered callbacks with that context.
     *
     * For unconditional callbacks (registered with on_tick()), the callback
     * is always called. For conditional callbacks (registered with on_tick_if()),
     * the callback is called only if its condition returns true.
     *
     * Node implementations should call this method at appropriate points in their
     * processing flow to trigger callbacks.
     */
    virtual void notify_tick(double value) = 0;

    /**
     * @brief Resets the processed state of the node directly
     *
     * Unlike reset_processed_state(), this method is called internally
     * and does not perform any checks or state transitions.
     */
    virtual void reset_processed_state_internal();

    /**
     * @brief The most recent sample value generated by this oscillator
     *
     * This value is updated each time process_sample() is called and can be
     * accessed via get_last_output() without triggering additional processing.
     * It's useful for monitoring the oscillator's state and for implementing
     * feedback loops.
     */
    double m_last_output { 0 };

    /**
     * @brief Flag indicating if the node supports GPU processing
     * This flag is set by derived classes to indicate whether
     * the node can be processed on the GPU. Nodes that support GPU
     * processing can provide GPU-compatible context data for
     * efficient execution in GPU-accelerated pipelines.
     */
    bool m_gpu_compatible {};

    /**
     * @brief GPU data buffer for context objects
     *
     * This buffer is used to store float data that can be uploaded
     * to the GPU for nodes that support GPU processing. It provides
     * a contiguous array of floats that can be bound to GPU descriptors,
     * enabling efficient data transfer and processing on the GPU.
     */
    std::vector<float> m_gpu_data_buffer;

private:
    friend class HookList;

    void register_hook_list(HookList& list) { m_hook_lists.push_back(&list); }

    HookId next_hook_id() { return m_next_hook_id.fetch_add(1); }

    std::vector<HookList*> m_hook_lists;
    std::atomic<HookId> m_next_hook_id { 1 };

protected:
    /**
     * @brief Hooks fired on every tick
     *
     * Registered with this node, so remove_all_hooks clears it.
     */
    HookList m_callbacks { *this };

    /**
     * @brief Hooks fired on a tick only while their condition holds
     *
     * Registered with this node, so remove_all_hooks clears it.
     */
    HookList m_conditional_callbacks { *this };

    /**
     * @brief Flag indicating if the node is part of a NodeNetwork
     * This flag is used to disable event firing when the node is
     * managed within a NodeNetwork, preventing redundant or conflicting
     * event notifications.
     */
    bool m_networked_node {};

    /**
    @brief tracks if the node's state has been saved by a snapshot operation
    */
    bool m_state_saved {};

    uint32_t m_sample_rate { s_registered_sample_rate }; ///< Sample rate for audio processing, used for normalization

    uint32_t m_frame_rate { s_registered_frame_rate }; ///< Frame rate for time-based processing, used for normalization

    uint32_t m_timing_rate { m_sample_rate }; ///< Current timing rate for the node, used for timing calculations (can be sample rate or frame rate)

    uint8_t m_node_capability { NodeCapability::SCALAR }; ///< Bitmask of capabilities declared by this node

public:
    /**
     * @brief Saves the node's current state for later restoration
     * Recursively cascades through all connected modulator nodes
     * Protected - only NodeSourceProcessor and NodeBuffer can call
     */
    virtual void save_state() = 0;

    /**
     * @brief Restores the node's state from the last save
     * Recursively cascades through all connected modulator nodes
     * Protected - only NodeSourceProcessor and NodeBuffer can call
     */
    virtual void restore_state() = 0;

    /**
     * @brief Internal flag controlling whether notify_tick fires during state snapshots
     * Default: false (events don't fire during isolated buffer processing)
     * Can be exposed in future if needed via concrete implementation in parent
     */
    bool m_fire_events_during_snapshot = false;

    /**
     * @brief Atomic state flag tracking the node's processing status
     *
     * This atomic state variable tracks the node's current operational status using
     * bit flags defined in NodeState. It indicates whether the node is:
     * - ACTIVE: Currently part of the processing graph
     * - PROCESSED: Has been processed in the current cycle
     * - PENDING_REMOVAL: Marked for removal from the processing graph
     * - OUTPUT_EXCLUDED: Processed as usual but its output is left out of the graph
     *
     * The atomic nature ensures thread-safe state transitions, allowing the audio
     * engine to safely coordinate processing across multiple threads without data races.
     */
    std::atomic<NodeState> m_state { NodeState::INACTIVE };

    /** @brief The token of the root this node was last added to, or none. RootNode keeps it. */
    std::atomic<std::optional<ProcessingToken>> m_registered_token { std::nullopt };

    /**
     * @brief Counter tracking how many other nodes are using this node as a modulator
     *
     * This counter is incremented when another node begins using this node as a
     * modulation source, and decremented when that relationship ends. It's critical
     * for the node lifecycle management system, as it prevents premature state resets
     * when a node's output is still needed by downstream nodes.
     *
     * When this counter is non-zero, the node's processed state will not be reset
     * automatically after processing, ensuring that all dependent nodes can access
     * its output before it's cleared.
     */
    std::atomic<uint32_t> m_modulator_count { 0 };

    /**
     * @brief Attempt to claim snapshot context for this processing cycle
     * @param context_id Unique context identifier for this buffer processing
     * @return true if this caller claimed the context (should call save_state)
     *
     * This method enables multiple NodeBuffers referencing the same node to
     * coordinate save/restore state operations. Only the first caller per
     * processing context will claim the snapshot, preventing nested state saves.
     */
    bool try_claim_snapshot_context(uint64_t context_id);

    /**
     * @brief Check if currently in a snapshot context
     * @param context_id Context to check
     * @return true if this context is active
     *
     * Used by secondary callers to detect when the primary snapshot holder
     * has completed processing and released the context.
     */
    [[nodiscard]] bool is_in_snapshot_context(uint64_t context_id) const;

    /**
     * @brief Release snapshot context
     * @param context_id Context to release
     *
     * Called by the snapshot owner after restore_state() completes,
     * allowing other buffers to proceed with their own snapshots.
     */
    void release_snapshot_context(uint64_t context_id);

    /**
     * @brief Check if node is currently being snapshotted by any context
     * @return true if a snapshot is in progress
     */
    [[nodiscard]] bool has_active_snapshot() const;

    /**
     * @brief Get the active snapshot context ID
     * @return The current active snapshot context ID, or 0 if none
     */
    [[nodiscard]] inline uint64_t get_active_snapshot_context() const
    {
        return m_snapshot_context_id.load(std::memory_order_acquire);
    }

    /**
     * @brief Increments the buffer reference count
     * This method is called when a new buffer starts using this node
     * to ensure proper lifecycle management.
     */
    void add_buffer_reference();

    /**
     * @brief Decrements the buffer reference count
     * This method is called when a buffer stops using this node
     * to ensure proper lifecycle management.
     */
    void remove_buffer_reference();

    /**
     * @brief Marks the node as having been processed by a buffer
     * @return true if the buffer was successfully marked as processed
     *
     * This method checks if the node can be marked as processed based on
     * the current buffer count and node state. If conditions are met,
     * it updates the processed flag and increments the reset counter.
     */
    bool mark_buffer_processed();

    /**
     * @brief Requests a reset of the buffer state
     *
     * This method is called to signal that the buffer's processed state
     * should be reset. It increments the reset counter, which is used to
     * determine when it's safe to clear the processed state.
     */
    void request_buffer_reset();

    /**
     * @brief Checks if the buffer has been processed
     * @return true if the buffer is marked as processed
     */
    [[nodiscard]] inline bool is_buffer_processed() const
    {
        return m_buffer_processed.load(std::memory_order_acquire);
    }

    /**
     * @brief Sets whether the node is part of a NodeNetwork
     * @param networked True if the node is managed within a NodeNetwork
     *
     * This method sets a flag indicating whether the node is part of a
     * NodeNetwork. When set, certain behaviors such as event firing
     * may be disabled to prevent redundant or conflicting notifications.
     */
    [[nodiscard]] inline bool is_in_network() const { return m_networked_node; }

    /**
     * @brief Marks the node as being part of a NodeNetwork
     * @param networked True if the node is managed within a NodeNetwork
     *
     * This method sets a flag indicating whether the node is part of a
     * NodeNetwork. When set, certain behaviors such as event firing
     * may be disabled to prevent redundant or conflicting notifications.
     */
    void set_in_network(bool networked) { m_networked_node = networked; }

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

    /**
     * @brief Declare which data shapes this node's context can produce.
     *
     * Override to advertise capabilities beyond SCALAR. The default reflects
     * the Node interface guarantee: every node produces a scalar.
     * Combine flags with bitwise OR for nodes whose context implements
     * multiple GpuContext mixins.
     *
     * @return Bitmask of NodeCapability flags.
     */
    [[nodiscard]] virtual uint8_t node_capabilities() const { return m_node_capability; }

    /**
     * @brief Query a single capability.
     * @param cap Capability flag to test.
     * @return true if this node supports the requested data shape.
     */
    [[nodiscard]] bool has_capability(NodeCapability cap) const
    {
        return (m_node_capability & cap) != 0U;
    }

    /**
     * @brief Returns direct modulator nodes and their roles.
     *
     * Each entry pairs the role the modulator plays in this node's processing
     * with the modulator node itself. Default returns empty. Concrete nodes
     * override to expose their held modulator references.
     */
    [[nodiscard]] virtual std::vector<std::pair<ModulatorRole, std::shared_ptr<Node>>>
    get_modulators() const { return {}; }

    /**
     * @brief Returns the full modulator tree rooted at this node.
     *
     * Calls get_modulators() on this node, then recursively on each returned
     * node, building the complete tree. The caller receives the entire
     * hierarchy in one call.
     */
    [[nodiscard]] std::vector<ModulatorTree> get_modulator_tree() const
    {
        std::vector<ModulatorTree> result;
        for (auto& [role, node] : get_modulators()) {
            ModulatorTree entry;
            entry.role = role;
            entry.node = node;
            entry.modulators = node->get_modulator_tree();
            result.push_back(std::move(entry));
        }
        return result;
    }

private:
    /**
     * @brief Bitmask tracking which channels are currently using this node
     *
     * A channel is set while it is registered directly or at least one
     * consumer path on it is held through add_channel_usage.
     */
    std::atomic<uint32_t> m_active_channels_mask { 0 };

    /**
     * @brief Channels registered directly through register_channel_usage
     */
    std::atomic<uint32_t> m_direct_channels_mask { 0 };

    /**
     * @brief Per channel count of consumer paths held through add_channel_usage
     */
    std::array<std::atomic<uint32_t>, 32> m_channel_usage_counts {};

    /**
     * @brief Recomputes one channel's bit in the active mask from direct and counted usage
     */
    void refresh_channel_bit(uint32_t channel_id);

    /**
     * @brief Bitmask tracking which channels have requested a reset
     *
     * This mask is used to track which channels have requested the node's processed
     * state to be reset. When all channels that are currently using the node have
     * requested a reset, the node can safely clear its processed state.
     */
    std::atomic<uint32_t> m_pending_reset_mask { 0 };

    /**
     * @brief Unique identifier for the current snapshot context
     *
     * This atomic variable holds the unique identifier of the current
     * snapshot context that has claimed ownership of this node's state.
     * It ensures that only one processing context can perform save/restore
     * operations at a time, preventing nested snapshots and ensuring
     * consistent state management.
     */
    std::atomic<uint64_t> m_snapshot_context_id { 0 };

    /**
     * @brief Counter tracking how many buffers are using this node
     * This counter is incremented when a buffer starts using this node
     * and decremented when the buffer stops using it. It helps manage
     * the node's lifecycle in relation to buffer usage.
     */
    std::atomic<uint32_t> m_buffer_count { 0 };

    /**
     * @brief Flag indicating whether the buffer has been processed
     * This atomic flag is set when the buffer has been successfully
     * processed and is used to prevent redundant processing.
     */
    std::atomic<bool> m_buffer_processed { false };

    /**
     * @brief Counter tracking how many buffers have requested a reset
     *
     * When all buffers using this node have requested a reset, the node's
     * processed state can be safely cleared. This counter helps coordinate
     * that process.
     */
    std::atomic<uint32_t> m_buffer_reset_count { 0 };

    /**
     * @brief Internal state tracking for routing transitions
     *
     * This structure tracks the state of routing transitions,
     * such as fade-in and fade-out phases, channel counts, and elapsed cycles.
     * It's used to manage smooth transitions when routing changes occur, ensuring
     * that audio output remains seamless during dynamic reconfigurations of the processing graph.
     */
    RoutingState m_routing_state;
};
}
