#pragma once

#include "MayaFlux/Kinesis/Tendency/Tendency.hpp"
#include "MayaFlux/Transitive/Facet/ControlSnapshot.hpp"

namespace MayaFlux::Nodes {

inline constexpr uint32_t MAX_CHANNEL_COUNT = 32; ///< Hard limit imposed by uint32_t channel mask width

/**
 * @brief Global default sample rate, which a node starts at. Updated by node graph manager upon engine instantiation.
 */
extern MAYAFLUX_API uint32_t s_registered_sample_rate;

/**
 * @brief Global default frame rate, which a node starts at. Updated by node graph manager upon engine instantiation.
 */
extern MAYAFLUX_API uint32_t s_registered_frame_rate;

/**
 * @enum NodeChainSemantics
 * @brief Defines how to handle existing nodes when creating a new chain
 */
enum NodeChainSemantics : uint8_t {
    REPLACE_TARGET, ///< Unregister the target and register with the new chain node
    PRESERVE_BOTH, ///< Preserve both nodes in the chain, add new chain node to root, i.e doubling the target signal
    ONLY_CHAIN ///< Only keep the new chain node, unregistering the source and target
};

/**
 * @enum NodeMixSemantics
 * @brief Defines how to handle existing nodes when creating a new mix
 */
enum NodeBinaryOpSemantics : uint8_t {
    REPLACE, ///< Unregister both nodes and register with the new binary op node
    KEEP ///< Preserve both nodes in the binary op, add new binary op node to root, i.e doubling the signal
};

/**
 * @brief Configuration settings for individual audio nodes
 */
struct NodeConfig {
    size_t channel_cache_size { 256 }; ///< Number of cached channels for oprations
    uint32_t max_channels { MAX_CHANNEL_COUNT }; ///< Cannot exceed MAX_CHANNEL_COUNT
    size_t callback_cache_size { 64 };
    size_t timer_cleanup_threshold { 20 };

    NodeChainSemantics chain_semantics { NodeChainSemantics::REPLACE_TARGET };
    NodeBinaryOpSemantics binary_op_semantics { NodeBinaryOpSemantics::REPLACE };
};

/**
 * @enum NodeState
 * @brief Represents the processing state of a node in the audio graph
 */
enum NodeState : uint32_t {
    INACTIVE = 0x00, ///< Engine is not processing this node
    ACTIVE = 0x01, ///< Engine is processing this node
    PENDING_REMOVAL = 0x02, ///< Node is marked for removal

    OUTPUT_EXCLUDED = 0x04, ///< Node is processed but its output is left out of the graph
    PROCESSED = 0x08, ///< Node has been processed this cycle

    ENGINE_PROCESSED = ACTIVE | PROCESSED, ///< Engine has processed this node
    EXTERMAL_PROCESSED = INACTIVE | PROCESSED, ///< External source has processed this node
    ENGINE_OUTPUT_EXCLUDED_PROCESSED = ACTIVE | OUTPUT_EXCLUDED | PROCESSED, ///< Engine has processed this node with its output excluded
};

/** @brief The channels a route names, each with its weight over seconds since the route was given. */
using ChannelWeights = std::vector<std::pair<uint32_t, Kinesis::TimeMap>>;

/**
 * @struct RoutingState
 * @brief How much of a node, network or buffer reaches each output channel, and how that changes.
 *
 * A route names output channels and the weight each follows over seconds since
 * the route was given. At each block's start its maps are read at the block's
 * end and every sample ramps there; a route given every_sample reads its maps
 * at every sample instead, one call each. Channels a route does not name keep
 * the weights they have. After its seconds each named channel holds the weight it
 * reached and one held at 0 is left; with infinite seconds the maps are read
 * until the channel is routed again. A route is given from any thread through
 * incoming and taken on the audio thread at the next block's start, so the
 * weights in use never change mid block.
 */
struct RoutingState {
    /** @brief A route as given: its maps by channel, seconds they are read for, and whether they are read every sample. */
    using Route = std::tuple<std::vector<std::pair<uint32_t, std::shared_ptr<const Kinesis::TimeMap>>>, double, bool>;

    /** Weight the next sample of each channel takes. */
    std::array<double, MAX_CHANNEL_COUNT> amount {};
    /** Added to a channel's amount after each of its samples, so the block ramps to held. */
    std::array<double, MAX_CHANNEL_COUNT> step {};
    /** Weight each channel reaches at the end of the current block. */
    std::array<double, MAX_CHANNEL_COUNT> held {};
    /** The map each named channel follows, owned by route. */
    std::array<const Kinesis::TimeMap*, MAX_CHANNEL_COUNT> maps {};
    /** every_sample: samples of the current block each channel has taken. */
    std::array<uint32_t, MAX_CHANNEL_COUNT> cursor {};
    /** The route being followed. */
    std::shared_ptr<const Route> route;
    /** A route given and not yet taken. */
    ControlSnapshot<Route> incoming;
    /** Frames since the route was taken, at the current block's start. */
    uint64_t elapsed {};
    /** Frames in the current block. */
    uint32_t block {};
    /** The cycle this state was last updated in, for a source reached through several roots. */
    uint64_t cycle {};
    /** Samples per second the maps are read at. */
    double rate { 48000.0 };
    /** Seconds the maps are read for. */
    double seconds {};
    /** Channels the route names, one bit each. */
    uint32_t named {};
    /** Read the maps at every sample. */
    bool every_sample {};

    /**
     * @enum Phase
     * @brief Where a route is.
     */
    enum Phase : uint8_t {
        NONE = 0x00, ///< No route: every channel the source is on takes it whole
        ACTIVE = 0x01, ///< Maps being read
        COMPLETED = 0x02, ///< Maps read to their end; the channels held at 0 are left next
        HELD = 0x04 ///< Weights held where a route left them
    } phase { Phase::NONE };

    /** @brief Weight of a channel's next sample, then advanced. Called by the one root of that channel. */
    [[nodiscard]] double next_weight(uint32_t channel) noexcept
    {
        if (channel >= MAX_CHANNEL_COUNT) {
            return 0.0;
        }
        if (every_sample && phase == ACTIVE && maps[channel]) {
            const auto frame = static_cast<double>(elapsed + cursor[channel]++);
            const double value = (*maps[channel])(std::min(frame / rate, seconds));
            return std::isfinite(value) ? value : held[channel];
        }
        const double weight = amount[channel];
        amount[channel] += step[channel];
        return weight;
    }

    /** @brief Weight of sample i of the current block of a channel, changing nothing. */
    [[nodiscard]] double weight_at(uint32_t channel, size_t i) const noexcept
    {
        if (channel >= MAX_CHANNEL_COUNT) {
            return 0.0;
        }
        if (every_sample && phase == ACTIVE && maps[channel]) {
            const auto frame = static_cast<double>(elapsed + i);
            const double value = (*maps[channel])(std::min(frame / rate, seconds));
            return std::isfinite(value) ? value : held[channel];
        }
        return amount[channel] + step[channel] * static_cast<double>(i);
    }

    /** @brief True while a route is followed, held, or waiting to be taken. */
    [[nodiscard]] bool engaged() const noexcept { return phase != NONE || incoming.due(); }

    /**
     * @brief Give a route, to be taken at the next block's start.
     *
     * A source with no route is first set whole on the channels it is on and
     * silent on the rest, so a channel the route adds stays silent until the
     * route is taken.
     *
     * @param weights The channels the route names and the weight each follows over seconds.
     * @param route_seconds Seconds the maps are read for; infinite to read them until routed again.
     * @param read_every_sample Read the maps at every sample, one call each, instead of ramping between block ends.
     * @param channels Channels the source is on now, one bit each.
     */
    void give(ChannelWeights weights, double route_seconds, bool read_every_sample, uint32_t channels)
    {
        Route given;
        auto& [maps, length, every] = given;
        maps.reserve(weights.size());
        for (auto& [channel, map] : weights) {
            if (channel < MAX_CHANNEL_COUNT && map.fn) {
                maps.emplace_back(channel, std::make_shared<const Kinesis::TimeMap>(std::move(map)));
            }
        }
        length = route_seconds;
        every = read_every_sample;
        if (phase == NONE) {
            for (uint32_t ch = 0; ch < MAX_CHANNEL_COUNT; ++ch) {
                amount[ch] = ((channels >> ch) & 1U) != 0 ? 1.0 : 0.0;
            }
            held = amount;
            step.fill(0.0);
        }
        incoming.set(std::move(given));
    }

    /**
     * @brief Weights that move a source from the channels it is on to others over seconds, from where each is now.
     *
     * What a fade by channels gives: each channel it is on or moves to follows a
     * straight line from its present weight to 1 for a target channel and to 0 for
     * one it leaves.
     */
    [[nodiscard]] ChannelWeights moving(uint32_t channels, uint32_t targets, double route_seconds) const
    {
        ChannelWeights out;
        for (uint32_t ch = 0; ch < MAX_CHANNEL_COUNT; ++ch) {
            const bool now = ((channels >> ch) & 1U) != 0;
            const bool next = ((targets >> ch) & 1U) != 0;
            if (!now && !next) {
                continue;
            }
            const double from = phase == NONE ? (now ? 1.0 : 0.0) : held[ch];
            const double to = next ? 1.0 : 0.0;
            out.emplace_back(ch, Kinesis::TimeMap { .fn = [from, to, route_seconds](const double& t) {
                if (!(route_seconds > 0.0) || t >= route_seconds) {
                    return to;
                }
                return from + (to - from) * std::max(t, 0.0) / route_seconds;
            } });
        }
        return out;
    }
};

/**
 * @enum NodeCapability
 * @brief Bitmask flags declaring what data shapes a node's context can produce.
 *
 * SCALAR is guaranteed by the Node interface itself (process_sample always returns double).
 * All other flags are opt-in: a node sets them when its NodeContext also derives from
 * the corresponding GpuContext mixin (GpuVectorData, GpuMatrixData, GpuStructuredData).
 *
 * Flags are combinable; a node may expose multiple shapes simultaneously.
 *
 * Example:
 * @code
 * // Node whose context derives from GpuVectorData:
 * uint32_t node_capabilities() const override {
 *     return NodeCapability::SCALAR | NodeCapability::VECTOR;
 * }
 * @endcode
 */
enum NodeCapability : uint8_t {
    SCALAR = 1U << 0, ///< Single double from process_sample — always present
    VECTOR = 1U << 1, ///< Context also implements GpuVectorData
    MATRIX = 1U << 2, ///< Context also implements GpuMatrixData
    STRUCTURED = 1U << 3, ///< Context also implements GpuStructuredData
};

}
